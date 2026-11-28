#include "memory.h"
#include "trap.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

extern const ThesisHeapTypeInfo thesis_text_heap_type;
extern const ThesisHeapTypeInfo thesis_textbuf_heap_type;
extern const ThesisHeapTypeInfo thesis_bytes_heap_type;
extern const ThesisHeapTypeInfo thesis_bytes_view_heap_type;
extern const ThesisHeapTypeInfo thesis_collection_heap_type;
extern const ThesisHeapTypeInfo thesis_bigint_heap_type;
extern const ThesisHeapTypeInfo thesis_floatarray_heap_type;

namespace {
[[noreturn]] void fail(const char *message) noexcept {
  const bool exhausted = message != nullptr && std::strcmp(message, "out of memory") == 0;
  thesis_trap(exhausted ? "内存耗尽" : "运行时内部错误", nullptr, 0, nullptr);
}

// 共享对象的统计必须是进程级的：最后一个引用可能在任何线程上归零（§5.5）。
// 本地对象仍记在分配它的线程上；`thesis_share` 标记时把这一份从本地挪过来。
std::atomic<int64_t> sharedObjects{0};
std::atomic<uint64_t> sharedBytes{0};

// 三态计数的原子操作入口。MSVC 的 _Interlocked* 在 x86 上是全序屏障，比要求的
// 「加一宽松序、减一释放序」更强；这里不追求最弱指令，只要求正确。GCC/Clang
// 走 __atomic 内建，按设计 §5.5 的顺序：加一宽松，减一释放，归零补获取栅栏。
// 非共享对象永远走普通加减，不会碰这些函数。
int32_t atomicAdd(volatile int32_t *target, int32_t delta) noexcept {
#if defined(_MSC_VER)
  return static_cast<int32_t>(_InterlockedExchangeAdd(reinterpret_cast<volatile long *>(target), delta));
#else
  return __atomic_fetch_add(const_cast<int32_t *>(target), delta, __ATOMIC_RELAXED);
#endif
}

int32_t atomicAddRelease(volatile int32_t *target, int32_t delta) noexcept {
#if defined(_MSC_VER)
  return static_cast<int32_t>(_InterlockedExchangeAdd(reinterpret_cast<volatile long *>(target), delta));
#else
  return __atomic_fetch_add(const_cast<int32_t *>(target), delta, __ATOMIC_RELEASE);
#endif
}

void acquireFence() noexcept {
#if !defined(_MSC_VER)
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
  // MSVC/x86：上面的 _InterlockedExchangeAdd 已是全屏障，无需额外栅栏。
}

// refs == INT32_MIN 表示「共享且粘住」：共享计数溢出的对象，宁可泄漏。
// 它不能像本地对象那样写成 0（0 是永久，会跟共享对象的手写竞争）。
constexpr int32_t kSharedPinned = std::numeric_limits<int32_t>::min();

using thesis::memory::ReleaseEntry;
using thesis::memory::ReleaseQueue;

// 热计数器：**POD** 的 thread_local。MSVC 对这种类型直接发 __declspec(thread)
// 的 TEB 访问（每条 ~0.1ns）；只要结构里出现带非平凡构造/析构的成员
// （std::ofstream、std::vector），整个 thread_local 就变成动态 TLS，每次按名字
// 访问都要先过一遍初始化守卫（实测 ~2.5ns）。一次 `thesis_alloc`+释放要读写计数器
// 十几次，那点守卫就是几十纳秒 —— 比 malloc 本身还贵。所以：计数器单独放 POD，
// 带析构的成员全部下沉到下面的 `MemoryState`，按名字访问它们的地方都在冷路径上。
struct MemoryCounters {
  int64_t live_objects;
  uint64_t live_bytes;
  uint64_t total_allocations;
  // 本线程执行过的原子计数操作（共享对象加/减）。单线程程序必须保持 0。
  int64_t atomic_ops;
  // 本线程的小对象池是否已经拿到「退出时清空」的守卫。
  int64_t pool_flusher_ready;
};
thread_local MemoryCounters counters{};

struct MemoryState {
  ReleaseQueue standalone_queue;
  bool profile_checked = false;
  bool profiling = false;
  std::ofstream profile;
};
thread_local MemoryState state;
thread_local ReleaseQueue *activeQueue = nullptr;
// `state` 有析构函数，按名字访问要先过一遍线程局部的初始化检查。释放队列是每条
// 可能释放对象的语句都要看一眼的东西（`thesis_drain`），所以把它的地址另存在
// 一个不需要初始化的线程局部指针里，第一次用到时填上。
thread_local ReleaseQueue *standaloneQueue = nullptr;

ReleaseQueue &releaseQueue() noexcept {
  if (ReleaseQueue *queue = activeQueue) return *queue;
  if (ReleaseQueue *queue = standaloneQueue) return *queue;
  return *(standaloneQueue = &state.standalone_queue);
}

// ---- 小对象池 ----
//
// 实测：一次 `std::malloc`+`std::free` 在这台机器上 ~80ns/对（每次 40ns 上下），
// 而同样大小的块在空闲链表里进出只要 ~3ns。托管对象绝大多数是几十到几百字节、
// 反复出现同尺寸、且活得短（集合、闭包环境、短 Text、小 List），正好是池的
// 形状。回收时照旧先把 `live_bytes` 记完账（账目语义一点没变），所以
// `--leak-check`、`THESIS_MEMORY_LIMIT`、`thesis_live_bytes()` 看到的数字与
// 不池化时完全一致。
//
// 桶按**精确块字节数**直接索引（含 8 字节头）：每个桶里的块尺寸完全相同，所以
// 取块是 O(1) 的（旧实现按 16 字节分桶 + 桶内线性扫描；同一个桶里混着多种尺寸
// 时，一次未命中要扫完整个桶，树的构造成本会被扫描吃掉）。块的前 8 字节就是
// 空闲链表的 next：`thesis_alloc` 会重写头部，`release` 归还时头部已经没用。
//
// 缓存总量按**字节预算**封顶（不是按块数）：一棵 2^14 叶的递归树有 32766 个
// 48 字节盒，正好 1.5 MiB，预算取 2 MiB 就能整棵复用；同时任何线程最多多留
// 2 MiB 空闲块，不会把「分配器保留空闲页是允许的」变成泄漏。
constexpr uint64_t kPoolMaxBytes = 256;
constexpr uint64_t kPoolBuckets = kPoolMaxBytes + 1;
constexpr uint32_t kPoolPerBucket = 65536;
constexpr uint64_t kPoolBudgetBytes = 2 * 1024 * 1024;

struct PoolBucket {
  void *head;
  uint32_t count;
};
thread_local PoolBucket buckets[kPoolBuckets];
thread_local uint64_t pooledBytes;

inline int poolBucket(uint64_t bytes) noexcept {
  return bytes >= sizeof(void *) && bytes <= kPoolMaxBytes ? static_cast<int>(bytes) : -1;
}

// 线程退出时把本线程缓着的块还回 CRT。池是 POD、没有析构，所以另立一个有
// 析构的对象；它只在第一次往池里放块时被触一次（`pool_flusher_ready` 守卫）。
struct PoolFlusher {
  ~PoolFlusher() {
    for (uint64_t b = 0; b < kPoolBuckets; ++b) {
      while (buckets[b].head != nullptr) {
        void *block = buckets[b].head;
        buckets[b].head = *static_cast<void **>(block);
        std::free(block);
      }
      buckets[b].count = 0;
    }
    pooledBytes = 0;
  }
};
thread_local PoolFlusher poolFlusher;

inline void *takePooled(uint64_t bytes) noexcept {
  const int bucket = poolBucket(bytes);
  if (bucket < 0) return nullptr;
  void *block = buckets[bucket].head;
  if (block == nullptr) return nullptr;
  buckets[bucket].head = *static_cast<void **>(block);
  --buckets[bucket].count;
  pooledBytes -= bytes;
  return block;
}

inline void givePooled(void *block, uint64_t bytes) noexcept {
  const int bucket = poolBucket(bytes);
  if (bucket < 0 || pooledBytes + bytes > kPoolBudgetBytes ||
      buckets[bucket].count >= kPoolPerBucket) {
    std::free(block);
    return;
  }
  if (!counters.pool_flusher_ready) {
    counters.pool_flusher_ready = 1;
    (void)&poolFlusher;  // 触发构造，线程退出时才有得析构清理
  }
  *static_cast<void **>(block) = buckets[bucket].head;
  buckets[bucket].head = block;
  ++buckets[bucket].count;
  pooledBytes += bytes;
}

int64_t totalLiveObjects() noexcept {
  return counters.live_objects + sharedObjects.load(std::memory_order_relaxed);
}
uint64_t totalLiveBytes() noexcept {
  return counters.live_bytes + sharedBytes.load(std::memory_order_relaxed);
}

ThesisHeader *header(void *payload) noexcept {
  return reinterpret_cast<ThesisHeader *>(static_cast<char *>(payload) - sizeof(ThesisHeader));
}
const ThesisHeader *header(const void *payload) noexcept {
  return reinterpret_cast<const ThesisHeader *>(static_cast<const char *>(payload) - sizeof(ThesisHeader));
}

const ThesisHeapTypeInfo &type(uint32_t id) noexcept {
  const auto *info = thesis_type_info(id);
  if (!info || (!info->fixed_size && !info->size) || (info->fixed_size && info->size))
    fail("invalid heap type descriptor");
  return *info;
}

int64_t rssBytes() noexcept {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS memory{};
  if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) return -1;
  const auto bytes = static_cast<uint64_t>(memory.WorkingSetSize);
  return bytes <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ?
      static_cast<int64_t>(bytes) : -1;
#elif defined(__linux__)
  try {
    std::ifstream input("/proc/self/statm");
    uint64_t virtualPages = 0, residentPages = 0;
    const long page = sysconf(_SC_PAGESIZE);
    if (!(input >> virtualPages >> residentPages) || page <= 0 ||
        residentPages > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) / static_cast<uint64_t>(page))
      return -1;
    return static_cast<int64_t>(residentPages * static_cast<uint64_t>(page));
  } catch (...) { return -1; }
#else
  // A negative CSV value explicitly means current RSS is unsupported, not zero RSS.
  return -1;
#endif
}

void initializeProfile() noexcept {
  if (state.profile_checked) return;
  state.profile_checked = true;
#ifdef _WIN32
  const wchar_t *path = _wgetenv(L"THESIS_MEMORY_PROFILE");
#else
  const char *path = std::getenv("THESIS_MEMORY_PROFILE");
#endif
  if (!path || !*path) return;
  try {
#ifdef _WIN32
    state.profile.open(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
#else
    state.profile.open(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
#endif
    if (!state.profile) fail("cannot open THESIS_MEMORY_PROFILE UTF-8 path");
    state.profile << "total_allocations,live_objects,live_bytes,rss_bytes\n";
    state.profile.flush();
    if (!state.profile) fail("cannot write memory profile header");
    state.profiling = true;
  } catch (...) { fail("cannot initialize memory profile"); }
}

void sampleProfile() noexcept {
  if (!state.profiling || counters.total_allocations % 10000 != 0) return;
  try {
    state.profile << counters.total_allocations << ',' << totalLiveObjects() << ','
                  << totalLiveBytes() << ',' << rssBytes() << '\n';
    state.profile.flush();
    if (!state.profile) fail("cannot write memory profile sample");
  } catch (...) { fail("cannot sample memory profile"); }
}

void releaseChild(void *child, void *) { thesis_release(child); }

// ---- 6.3：分批释放的默认预算（specs/mn-scheduler-design.md §3.3）----
//
// 「256 个对象或 64 KiB 释放字节」：一次 release 最多做这么多，剩下的留在
// 当前任务或线程的队列里等下一轮。两个上限先到先停。
constexpr int64_t kDrainStepObjects = 256;
constexpr int64_t kDrainStepBytes = 64 * 1024;

// 处理队列尾部的**一条**，返回它占用的字节数（含 8 字节对象头），给分批预算用。
// 顺序与 1.4 起一致，不能改：
//   1. 先算 payload 长度（fixed_size / size）—— `drop` 可能改动它（Variable 夹具
//      就靠这一点：赋值之后长度就不对了），所以必须在 drop 之前取；
//   2. visit 释放子边（归零的子对象只是入队，不递归）；
//   3. drop 释放 native 辅助存储/析构；
//   4. free 规范分配；
//   5. 最后记账：共享记进程级、本地记线程（§5.5）。
uint64_t releaseEntryAtQueueBack(ReleaseQueue &queue) noexcept {
  const ReleaseEntry entry = queue.entries.back();
  queue.entries.pop_back();
  void *payload = entry.payload;
  auto *h = header(payload);
  const auto &info = type(h->type_index);
  const uint64_t payload_bytes = info.fixed_size ? info.fixed_size : info.size(payload);
  if (!payload_bytes || payload_bytes > std::numeric_limits<uint64_t>::max() - sizeof(ThesisHeader))
    fail("invalid payload size during release");
  const uint64_t bytes = payload_bytes + sizeof(ThesisHeader);
  if (info.visit) info.visit(payload, releaseChild, nullptr);
  if (info.drop) info.drop(payload);
  givePooled(h, bytes);
  if (entry.shared) {
    // 共享对象的账在进程级；这里可能在任意线程上执行（§5.5）。
    if (sharedObjects.fetch_sub(1, std::memory_order_relaxed) <= 0 ||
        sharedBytes.fetch_sub(bytes, std::memory_order_relaxed) < bytes)
      fail("unbalanced shared memory statistics");
  } else {
    if (counters.live_objects <= 0 || counters.live_bytes < bytes) fail("unbalanced memory statistics");
    --counters.live_objects;
    counters.live_bytes -= bytes;
  }
  return bytes;
}

// 按预算处理队列，返回处理完之后队列里还剩多少个对象。
// 嵌套调用（draining 已置位）什么都不做，只把剩余量报出去 —— 与 1.4 起
// 「visit 期间再入的 drain 是空操作」的规则一致（`runtime_test` 的 nodeVisit
// 就在 visit 里调 thesis_drain 钉住这一条）。
int64_t drainBatch(int64_t max_objects, int64_t max_bytes) noexcept {
  if (max_objects <= 0) max_objects = kDrainStepObjects;
  const uint64_t byte_budget =
      max_bytes <= 0 ? static_cast<uint64_t>(kDrainStepBytes) : static_cast<uint64_t>(max_bytes);
  auto &queue = releaseQueue();
  if (queue.draining) return static_cast<int64_t>(queue.entries.size());
  queue.draining = true;
  uint64_t bytes_left = byte_budget;
  // 单个对象不可切分；允许它耗尽剩余预算，但不要让累计字节数回绕。
  while (!queue.entries.empty() && max_objects-- > 0 && bytes_left > 0) {
    const uint64_t bytes = releaseEntryAtQueueBack(queue);
    bytes_left = bytes < bytes_left ? bytes_left - bytes : 0;
  }
  queue.draining = false;
  return static_cast<int64_t>(queue.entries.size());
}

const ThesisHeapTypeInfo emptyListType{sizeof(ThesisListPayload), nullptr, nullptr, nullptr};
struct EmptyList {
  ThesisHeader header;
  ThesisListPayload payload;
};
static_assert(offsetof(EmptyList, payload) == sizeof(ThesisHeader), "empty List header offset");
const EmptyList emptyList{{0, THESIS_HEAP_EMPTY_LIST}, {0, 0}};
}

thesis::memory::ReleaseQueue *thesis::memory::exchangeReleaseQueue(ReleaseQueue *queue) noexcept {
  auto *previous = activeQueue;
  activeQueue = queue;
  return previous;
}

extern "C" const ThesisHeapTypeInfo *thesis_builtin_type_info(uint32_t id) noexcept {
  switch (id) {
    case THESIS_HEAP_TEXT: return &thesis_text_heap_type;
    case THESIS_HEAP_TEXTBUF: return &thesis_textbuf_heap_type;
    case THESIS_HEAP_BYTES: return &thesis_bytes_heap_type;
    case THESIS_HEAP_COLLECTION: return &thesis_collection_heap_type;
    case THESIS_HEAP_EMPTY_LIST: return &emptyListType;
    // ROADMAP 7.4（specs/numeric-design.md §3.3 / §4.2）。不在这里登记的话，
    // `thesis_alloc` 一进来 `type(heap_type)` 就 fail —— 1.4 的内建堆类型表
    // 是每一种新类型的必经登记点。
    case THESIS_HEAP_BIGINT: return &thesis_bigint_heap_type;
    case THESIS_HEAP_FLOATARRAY: return &thesis_floatarray_heap_type;
    case THESIS_HEAP_BYTESVIEW: return &thesis_bytes_view_heap_type;
    default: return nullptr;
  }
}

// 内存上限（THESIS_MEMORY_LIMIT，字节）：未设置＝不限制。
// 测试用它确定性地触发 OOM，生产也可以拿它给进程设预算。
uint64_t memoryLimit() noexcept {
  static const uint64_t limit = [] {
    const char *text = std::getenv("THESIS_MEMORY_LIMIT");
    if (text == nullptr) return uint64_t{0};
    return static_cast<uint64_t>(std::strtoull(text, nullptr, 10));
  }();
  return limit;
}

extern "C" void *thesis_alloc(uint32_t heap_type, uint64_t payload_bytes) noexcept {
  initializeProfile();
  if (heap_type == THESIS_HEAP_EMPTY_LIST) fail("permanent empty List cannot be allocated");
  const auto &info = type(heap_type);
  if (!payload_bytes || payload_bytes > std::numeric_limits<size_t>::max() - sizeof(ThesisHeader) ||
      (info.fixed_size && payload_bytes != info.fixed_size)) fail("invalid managed allocation size");
  const uint64_t bytes = payload_bytes + sizeof(ThesisHeader);
  if (counters.live_objects == std::numeric_limits<int64_t>::max() ||
      counters.live_bytes > std::numeric_limits<uint64_t>::max() - bytes ||
      counters.total_allocations == std::numeric_limits<uint64_t>::max()) fail("memory statistics overflow");
  if (const uint64_t limit = memoryLimit(); limit != 0 && totalLiveBytes() + bytes > limit)
    thesis_trap("内存耗尽", nullptr, 0, nullptr);
  void *block = takePooled(bytes);
  if (block == nullptr) block = std::malloc(static_cast<size_t>(bytes));
  if (!block) fail("out of memory");
  auto *storage = static_cast<ThesisHeader *>(block);
  storage->refs = 1;
  storage->type_index = heap_type;
  ++counters.live_objects;
  counters.live_bytes += bytes;
  ++counters.total_allocations;
  sampleProfile();
  return storage + 1;
}

extern "C" void *thesis_retain(void *payload) noexcept {
  if (!payload) return nullptr;
  auto *h = header(payload);
  if (h->refs < 0) {
    // 共享：计数 = -refs。加一就是 refs 再减一；跌到 INT32_MIN 就粘成
    // 共享永久，宁可泄漏一个对象，不可回绕。
    if (h->refs == kSharedPinned) return payload;
    ++counters.atomic_ops;
    atomicAdd(&h->refs, -1);
    return payload;
  }
  if (h->refs == 0) return payload;
  if (h->refs == std::numeric_limits<int32_t>::max()) h->refs = 0;  // 粘成永久
  else ++h->refs;
  return payload;
}

extern "C" int64_t thesis_is_unique(const void *payload) noexcept {
  // 判据本身在 memory.h 的 `thesis_unique`，这里只是它的 C ABI 入口。
  return thesis_unique(payload);
}

extern "C" void *thesis_realloc_uniquely_owned(void *payload, uint64_t payload_bytes) noexcept {
  if (!payload) return nullptr;
  auto *h = header(payload);
  if (h->refs != 1) return nullptr;  // 共享/永久：调用方必须走新分配
  if (payload_bytes > std::numeric_limits<size_t>::max() - sizeof(ThesisHeader)) return nullptr;
  auto &info = type(h->type_index);
  if (info.fixed_size) return nullptr;  // 定长对象谈不上改尺寸
  const uint64_t old_bytes = info.size(payload) + sizeof(ThesisHeader);
  const uint64_t new_bytes = payload_bytes + sizeof(ThesisHeader);
  if (const uint64_t limit = memoryLimit(); limit != 0 && new_bytes > old_bytes) {
    const uint64_t after = totalLiveBytes() + (new_bytes - old_bytes);
    if (after > limit) return nullptr;  // 让调用方走将报 OOM 的普通路径
  }
  // 池按**精确字节数**认块（见 MemoryPool 注释），这里按 `new_bytes` 真分。
  auto *resized = static_cast<ThesisHeader *>(std::realloc(h, static_cast<size_t>(new_bytes)));
  if (!resized) return nullptr;
  // 计数用**改之前**的 size 记账；两个 size 都不能回绕。
  if (new_bytes >= old_bytes) counters.live_bytes += new_bytes - old_bytes;
  else {
    if (counters.live_bytes < old_bytes - new_bytes) fail("unbalanced memory statistics on resize");
    counters.live_bytes -= old_bytes - new_bytes;
  }
  return resized + 1;
}

extern "C" void thesis_release(void *payload) noexcept {
  if (!payload) return;
  auto *h = header(payload);
  if (h->refs == 0 || h->refs == kSharedPinned) return;
  const bool shared = h->refs < 0;
  if (shared) {
    // 共享：减一就是 refs 加一；只有最后一个持有者把对象入队。
    ++counters.atomic_ops;
    const int32_t previous = atomicAddRelease(&h->refs, 1);
    if (previous != -1) return;
    acquireFence();
  } else if (--h->refs != 0) {
    return;
  }
  auto &queue = releaseQueue();
  try { queue.entries.push_back(ReleaseEntry{payload, shared}); }
  catch (...) { fail("cannot grow release work queue"); }
  // 归零只做一批；遍历子边时只入队，不递归进入下一批。
  if (!queue.draining) thesis_drain_step(0, 0);
}

extern "C" bool thesis_drain_step(int64_t max_objects, int64_t max_bytes) noexcept {
  return drainBatch(max_objects, max_bytes) != 0;
}

extern "C" bool thesis_drain_pending() noexcept { return !releaseQueue().entries.empty(); }

extern "C" int64_t thesis_release_queue_length() noexcept {
  return static_cast<int64_t>(releaseQueue().entries.size());
}

extern "C" void thesis_drain() noexcept {
  // 编译器在每条可能释放对象的语句后面都发一次排空，而队列绝大多数时候是空的
  // （归零的对象在 `thesis_release` 里已经做过一批）。空队列在这里就返回：
  // 只读两个不需要初始化的线程局部指针。本线程从没用过独立队列时
  // `standaloneQueue` 还是空指针，那也说明没有东西在排队。
  const ReleaseQueue *queue = activeQueue != nullptr ? activeQueue : standaloneQueue;
  if (queue == nullptr || queue->draining || queue->entries.empty()) return;
  // 排空：反复做一批直到空。作用域出口、`--leak-check` 和泄漏基线依赖这个
  // 语义（观测不到释放时机，但这些门要在量之前把队列清干净）。
  while (thesis_drain_step(0, 0)) {}
}

extern "C" int64_t thesis_live_objects() noexcept { return totalLiveObjects(); }
extern "C" uint64_t thesis_live_bytes() noexcept { return totalLiveBytes(); }
extern "C" int64_t thesis_atomic_refcount_ops() noexcept { return counters.atomic_ops; }
extern "C" void thesis_reset_atomic_refcount_ops() noexcept { counters.atomic_ops = 0; }
extern "C" int64_t thesis_thread_live_objects() noexcept { return counters.live_objects; }
extern "C" uint64_t thesis_thread_live_bytes() noexcept { return counters.live_bytes; }
extern "C" void thesis_memory_profile_disable_thread() noexcept { state.profile_checked = true; }
extern "C" int64_t thesis_shared_live_objects() noexcept {
  return sharedObjects.load(std::memory_order_relaxed);
}
extern "C" uint64_t thesis_shared_live_bytes() noexcept {
  return sharedBytes.load(std::memory_order_relaxed);
}

// 把值（连同它指向的整张对象图）标成共享。类型表的 visit 就是 share_children：
// 它已经把「怎么走到子对象」写了一次（§5.2），这里复用它。标记用显式工作栈，
// 不递归——深树和长链表不会撑爆 C 栈。幂等：碰到共享/永久的子对象就停。
namespace {
void shareChild(void *child, void *context) {
  if (!child) return;
  auto *work = static_cast<std::vector<void *> *>(context);
  try { work->push_back(child); }
  catch (...) { fail("cannot grow share work stack"); }
}
}  // namespace

extern "C" void thesis_share(void *payload) noexcept {
  if (!payload) return;
  std::vector<void *> work;
  try { work.push_back(payload); }
  catch (...) { fail("cannot grow share work stack"); }
  while (!work.empty()) {
    void *current = work.back();
    work.pop_back();
    auto *h = header(current);
    if (h->refs <= 0) continue;  // 永久（0）或已共享（<0）：单向、幂等
    const auto &info = type(h->type_index);
    const uint64_t payload_bytes = info.fixed_size ? info.fixed_size : info.size(current);
    if (!payload_bytes || payload_bytes > std::numeric_limits<uint64_t>::max() - sizeof(ThesisHeader))
      fail("invalid payload size during share");
    const uint64_t bytes = payload_bytes + sizeof(ThesisHeader);
    // 账先挪到进程级，再把计数取负；之后这个对象的加减都走原子路径。
    if (counters.live_objects <= 0 || counters.live_bytes < bytes) fail("unbalanced memory statistics on share");
    --counters.live_objects;
    counters.live_bytes -= bytes;
    sharedObjects.fetch_add(1, std::memory_order_relaxed);
    sharedBytes.fetch_add(bytes, std::memory_order_relaxed);
    h->refs = -h->refs;
    if (info.visit) info.visit(current, shareChild, &work);
  }
}
// 从进程启动到现在已经分配过多少次（含释放）。测试用它把「每次拼接都要新分配
// 一份」这种 O(n²) 的行为钉死：摊销追加一轮循环只动常数次分配。
extern "C" uint64_t thesis_total_allocations() noexcept { return counters.total_allocations; }

extern "C" void *thesis_empty_list() noexcept {
  return const_cast<ThesisListPayload *>(&emptyList.payload);
}

extern "C" void *thesis_list_alloc(uint32_t heap_type, int64_t capacity, int64_t stride) noexcept {
  if (capacity < 0 || stride <= 0) fail("invalid List capacity or element size");
  if (capacity == 0) return thesis_empty_list();
  if (heap_type < THESIS_FIRST_DYNAMIC_HEAP) fail("nonempty List requires a dynamic heap type");
  const auto count = static_cast<uint64_t>(capacity);
  const auto size = static_cast<uint64_t>(stride);
  if (count > (std::numeric_limits<uint64_t>::max() - sizeof(ThesisListPayload)) / size)
    fail("List allocation size overflow");
  auto *payload = static_cast<ThesisListPayload *>(thesis_alloc(heap_type, sizeof(ThesisListPayload) + count * size));
  payload->count = 0;
  payload->capacity = capacity;
  return payload;
}

