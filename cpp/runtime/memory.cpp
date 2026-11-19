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

struct MemoryState {
  int64_t live_objects = 0;
  uint64_t live_bytes = 0;
  uint64_t total_allocations = 0;
  // 本线程执行过的原子计数操作（共享对象加/减）。单线程程序必须保持 0。
  int64_t atomic_ops = 0;
  ReleaseQueue standalone_queue;
  bool profile_checked = false;
  bool profiling = false;
  std::ofstream profile;
};
thread_local MemoryState state;
thread_local ReleaseQueue *activeQueue = nullptr;

ReleaseQueue &releaseQueue() noexcept {
  return activeQueue != nullptr ? *activeQueue : state.standalone_queue;
}

int64_t totalLiveObjects() noexcept {
  return state.live_objects + sharedObjects.load(std::memory_order_relaxed);
}
uint64_t totalLiveBytes() noexcept {
  return state.live_bytes + sharedBytes.load(std::memory_order_relaxed);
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
  PROCESS_MEMORY_COUNTERS counters{};
  if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) return -1;
  const auto bytes = static_cast<uint64_t>(counters.WorkingSetSize);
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
  if (!state.profiling || state.total_allocations % 10000 != 0) return;
  try {
    state.profile << state.total_allocations << ',' << totalLiveObjects() << ','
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
  std::free(h);
  if (entry.shared) {
    // 共享对象的账在进程级；这里可能在任意线程上执行（§5.5）。
    if (sharedObjects.fetch_sub(1, std::memory_order_relaxed) <= 0 ||
        sharedBytes.fetch_sub(bytes, std::memory_order_relaxed) < bytes)
      fail("unbalanced shared memory statistics");
  } else {
    if (state.live_objects <= 0 || state.live_bytes < bytes) fail("unbalanced memory statistics");
    --state.live_objects;
    state.live_bytes -= bytes;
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
  if (state.live_objects == std::numeric_limits<int64_t>::max() ||
      state.live_bytes > std::numeric_limits<uint64_t>::max() - bytes ||
      state.total_allocations == std::numeric_limits<uint64_t>::max()) fail("memory statistics overflow");
  if (const uint64_t limit = memoryLimit(); limit != 0 && totalLiveBytes() + bytes > limit)
    thesis_trap("内存耗尽", nullptr, 0, nullptr);
  auto *storage = static_cast<ThesisHeader *>(std::malloc(static_cast<size_t>(bytes)));
  if (!storage) fail("out of memory");
  storage->refs = 1;
  storage->type_index = heap_type;
  ++state.live_objects;
  state.live_bytes += bytes;
  ++state.total_allocations;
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
    ++state.atomic_ops;
    atomicAdd(&h->refs, -1);
    return payload;
  }
  if (h->refs == 0) return payload;
  if (h->refs == std::numeric_limits<int32_t>::max()) h->refs = 0;  // 粘成永久
  else ++h->refs;
  return payload;
}

extern "C" int64_t thesis_is_unique(const void *payload) noexcept {
  if (!payload) return 0;
  // 唯一性判断只有一处定义：refs == 1。共享对象是负数（§5.4），永久是 0。
  return header(payload)->refs == 1;
}

extern "C" void thesis_release(void *payload) noexcept {
  if (!payload) return;
  auto *h = header(payload);
  if (h->refs == 0 || h->refs == kSharedPinned) return;
  const bool shared = h->refs < 0;
  if (shared) {
    // 共享：减一就是 refs 加一；只有最后一个持有者把对象入队。
    ++state.atomic_ops;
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
  if (releaseQueue().draining) return;
  // 排空：反复做一批直到空。作用域出口、`--leak-check` 和泄漏基线依赖这个
  // 语义（观测不到释放时机，但这些门要在量之前把队列清干净）。
  while (thesis_drain_step(0, 0)) {}
}

extern "C" int64_t thesis_live_objects() noexcept { return totalLiveObjects(); }
extern "C" uint64_t thesis_live_bytes() noexcept { return totalLiveBytes(); }
extern "C" int64_t thesis_atomic_refcount_ops() noexcept { return state.atomic_ops; }
extern "C" void thesis_reset_atomic_refcount_ops() noexcept { state.atomic_ops = 0; }
extern "C" int64_t thesis_thread_live_objects() noexcept { return state.live_objects; }
extern "C" uint64_t thesis_thread_live_bytes() noexcept { return state.live_bytes; }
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
    if (state.live_objects <= 0 || state.live_bytes < bytes) fail("unbalanced memory statistics on share");
    --state.live_objects;
    state.live_bytes -= bytes;
    sharedObjects.fetch_add(1, std::memory_order_relaxed);
    sharedBytes.fetch_add(bytes, std::memory_order_relaxed);
    h->refs = -h->refs;
    if (info.visit) info.visit(current, shareChild, &work);
  }
}
// 从进程启动到现在已经分配过多少次（含释放）。测试用它把「每次拼接都要新分配
// 一份」这种 O(n²) 的行为钉死：摊销追加一轮循环只动常数次分配。
extern "C" uint64_t thesis_total_allocations() noexcept { return state.total_allocations; }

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

