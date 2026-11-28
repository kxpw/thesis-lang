#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Canonical managed pointers address the payload, exactly eight bytes after this
// header. There is no other size/header prefix. Current payload alignment is <= 8.
struct alignas(8) ThesisHeader {
  int32_t refs;
  uint32_t type_index;
};
static_assert(sizeof(ThesisHeader) == 8, "managed header must be eight bytes");
static_assert(offsetof(ThesisHeader, type_index) == 4, "type index must follow refs");

// 唯一性判断只有这一处定义：refs == 1（共享对象是负数，永久是 0）。
// `thesis_is_unique` 是它的 C ABI 入口；运行时内部每次更新都要问一次，直接用这个。
inline bool thesis_unique(const void *payload) noexcept {
  return payload && (static_cast<const ThesisHeader *>(payload) - 1)->refs == 1;
}

// Text 的字节从哪里开始。两种 Text 堆类型的前缀不同：不可变的是 `[i64 长度]`，
// 可增长的（堆类型 6）是 `[i64 长度][i64 容量]`。偏移只在这里定义一次；
// `thesis_text_data` 是它带空指针检查的 C ABI 入口，运行时内部的热路径
// （Map 的文本键）直接用这个。长度两种布局都在第一个字。
inline const char *thesis_text_start(const void *text) noexcept {
  const bool growable = (static_cast<const ThesisHeader *>(text) - 1)->type_index == 6;
  return static_cast<const char *>(text) + (growable ? 16 : 8);
}

namespace thesis::memory {

// Internal to the runtime. Queues may be suspended with a fiber, but all RC
// accounting stays on its owner thread; this does not permit fiber migration.
struct ReleaseEntry {
  void *payload;
  bool shared;
};
struct ReleaseQueue {
  bool draining = false;
  std::vector<ReleaseEntry> entries;
};

// nullptr selects the caller thread's standalone queue. The scheduler changes
// this only around a fiber switch, without moving/processing either queue.
ReleaseQueue *exchangeReleaseQueue(ReleaseQueue *queue) noexcept;

}  // namespace thesis::memory

using ThesisVisitFn = void (*)(void *child_payload, void *context);

struct ThesisHeapTypeInfo {
  uint64_t fixed_size;
  uint64_t (*size)(const void *payload);
  void (*visit)(const void *payload, ThesisVisitFn, void *context);
  // Only native auxiliary storage/destructors. The core has already visited RC
  // edges; drop must not release those edges or free the canonical allocation.
  void (*drop)(void *payload);
};

struct ThesisModuleTypes {
  uint32_t abi_version, first_dynamic, count, reserved;
  const ThesisHeapTypeInfo *const *entries;
};

constexpr uint32_t THESIS_MEMORY_ABI_VERSION = 1;
constexpr uint32_t THESIS_HEAP_TEXT = 1;
constexpr uint32_t THESIS_HEAP_COLLECTION = 2;
constexpr uint32_t THESIS_HEAP_EMPTY_LIST = 4;
// `Bytes`（ROADMAP 2.3）：任意字节序，表示和 `Text` 一样（8 字节长度 + 字节）。
constexpr uint32_t THESIS_HEAP_BYTES = 5;
// 可增长的 `Text`（ROADMAP 2.4）：载荷是 `[i64 长度][i64 容量][字节][NUL]`，
// 数据在 payload+16。为什么要有第二个 Text 堆类型：`Text` 是值语义的不可变
// 字符串，但 `s = s + x` 在循环里必须是**摊销线性**的 —— 只有在一块我们自己
// 分配、且当前唯一持有的缓冲上就地追加才做得到。字面量（type 1）在只读段，
// 容量等于长度，永远走「另分配」那一支。
constexpr uint32_t THESIS_HEAP_TEXTBUF = 6;
static_assert(THESIS_HEAP_TEXTBUF == 6, "thesis_text_start spells this id out above its declaration");
// ROADMAP 7.4 的两个数值堆类型（specs/numeric-design.md §3.3 / §4.2）。
// `BigInt`：载荷 `[i64 limb 个数][i64 符号][uint32_t limbs]`，大小可变。
// `FloatArray`：载荷 `[i64 个数][i64 容量][double 元素]`，大小可变。
// 两者的描述符里 `visit` 都是 null —— 载荷里没有指针，没有要遍历的 RC 边。
constexpr uint32_t THESIS_HEAP_BIGINT = 7;
constexpr uint32_t THESIS_HEAP_FLOATARRAY = 8;
// `Bytes` 的只读视图：`[i64 length][const char *data][void *owner]`。
// 唯一用途是让 `floatarray_bytes_view` 不再复制元素区；owner 是一条 RC 边，
// 视图活着时数组不会被原地改写（共享对象写时复制）。
constexpr uint32_t THESIS_HEAP_BYTESVIEW = 9;
constexpr uint32_t THESIS_FIRST_DYNAMIC_HEAP = 256;

struct ThesisListPayload {
  int64_t count;
  int64_t capacity;
  // Elements follow this structure. Only count initialized elements own values.
};
static_assert(sizeof(ThesisListPayload) == 16, "list payload prefix must be 16 bytes");

extern "C" {
void *thesis_alloc(uint32_t heap_type, uint64_t payload_bytes) noexcept;
void *thesis_retain(void *payload) noexcept;
void thesis_release(void *payload) noexcept;
int64_t thesis_is_unique(const void *payload) noexcept;
void thesis_drain() noexcept;

/// 唯一持有的可变大小对象就地改尺寸（`realloc` 语义）；共享/永久对象返回
/// `nullptr`，调用方自己走“新分配 + 迁移 + release”的老路。成功后原来的指针
/// 作废，返回新指针；计数与返回值同步记账。
/// 只有“长度增长不改变已计数元素”的那些大小类才能用它（List 缓冲区就是这样：
/// `size` 只看 count，count 在改尺寸前后一致）。
void *thesis_realloc_uniquely_owned(void *payload, uint64_t payload_bytes) noexcept;

// ---- 6.3：分批释放（specs/mn-scheduler-design.md §3.3）----
//
// 释放时机不是程序可观察的行为（concurrency-memory-design.md §5.5），所以
// 一次丢弃一条十万节点的大链时，运行时不必一口气做完：处理一批、把剩下的留在
// 当前释放队列里，下一轮再继续。独立线程用线程本地队列；M:N 任务用自己的队列，
// 避免切换到别的 JIT 类型域后还处理上一任务的待释放对象。
//
// `thesis_drain_step(max_objects, max_bytes)` 按预算处理队列，返回「是否还有
// 剩余」。预算 <= 0 表示用默认值（256 个对象 / 64 KiB 释放字节，§3.3），先到
// 先停；单个对象就超过字节预算时也会前进一个，否则大对象会让队列永远排不空。
//
// `thesis_drain()` 仍是「排空」语义（循环调用分批直到空）：作用域出口、
// `--leak-check` 与泄漏基线依赖它，观测量不变。
bool thesis_drain_step(int64_t max_objects, int64_t max_bytes) noexcept;
/// 队列里还有没有待释放的对象（调度器/测试用）。嵌套 release 期间也是真值。
bool thesis_drain_pending() noexcept;
/// 队列里待释放对象的确切个数（诊断/测试用）。
int64_t thesis_release_queue_length() noexcept;

int64_t thesis_live_objects() noexcept;
uint64_t thesis_live_bytes() noexcept;

// ---- 6.1：三态计数（specs/concurrency-memory-design.md §5.1 / §7）----
//
// refs > 0  任务本地，普通加减；对象只属于当前任务，不会有两个线程同时改。
// refs < 0  共享，数值取绝对值做原子加减；标记是单向、幂等的。
// refs == 0 永久（字面量、冻结数据、计数溢出后粘住），不计数、不释放。
//
// 共享对象在值跨任务时由 `thesis_share` 沿类型表的 visit 标出来。6.1 用
// 已有的 visit 当 share_children（同一份「怎么走到子对象」的知识），不新增
// 表项。小对象拷贝优化（设计 §7 第 2 条，64 字节量级阈值）6.1 不做，一律标记。
void thesis_share(void *payload) noexcept;

/// 本线程执行过的原子引用计数操作次数（共享对象的加/减各算一次）。不开任务的
/// 程序必须一直是 0 —— 这是「单线程零原子指令」的可测形式。共享标记本身的
/// 负号写入不是计数操作，不计入。
int64_t thesis_atomic_refcount_ops() noexcept;
void thesis_reset_atomic_refcount_ops() noexcept;

/// 6.1：本线程自己的记账（不含进程级共享部分）。任务线程退出前必须归零 ——
/// 共享对象在 `thesis_share` 时已经挪到进程级，剩下的只可能是没被释放的本地对象。
int64_t thesis_thread_live_objects() noexcept;
uint64_t thesis_thread_live_bytes() noexcept;
/// 任务线程不写 `THESIS_MEMORY_PROFILE`，否则会截断主线程正在采样的那个文件。
void thesis_memory_profile_disable_thread() noexcept;

/// 进程级共享对象存活数/字节数（本地 + 共享 = thesis_live_objects/bytes）。
/// 共享对象可能在别的线程归零，所以这部分统计必须是进程级的。
int64_t thesis_shared_live_objects() noexcept;
uint64_t thesis_shared_live_bytes() noexcept;
/// 从进程启动到现在已经分配过多少次（含已释放）。测试用它把「每次拼接都要
/// 新分配一份」这种 O(n²) 的行为钉死：摊销追加一轮循环只动常数次分配。
uint64_t thesis_total_allocations() noexcept;

// The core archive only declares the program/host/test provider. Do not add a
// weak fallback or a mutable production type registry to the runtime library.
const ThesisHeapTypeInfo *thesis_type_info(uint32_t heap_type) noexcept;
const ThesisHeapTypeInfo *thesis_builtin_type_info(uint32_t heap_type) noexcept;

void *thesis_list_alloc(uint32_t heap_type, int64_t capacity, int64_t element_size) noexcept;
void *thesis_empty_list() noexcept;

// Text payload begins with byte_length; these are the only CString boundaries.
const char *thesis_text_data(const void *text) noexcept;
int64_t thesis_text_byte_length(const void *text) noexcept;
void *thesis_text_from_utf8(const char *bytes, int64_t length) noexcept;
// ROADMAP 2.4：可增长 Text 的容量与就地追加。
int64_t thesis_text_capacity(const void *text) noexcept;
void *thesis_text_append_take(void *owned, const void *other) noexcept;

void *thesis_concat(const void *a, const void *b) noexcept;
void *thesis_env_get(const void *name) noexcept;
void *thesis_path_join(const void *base, const void *child) noexcept;
void *thesis_path_name(const void *path) noexcept;
int64_t thesis_text_equal(const void *a, const void *b) noexcept;
// 按字节内容算；和 `thesis_text_equal` 一致：相等的文本一定同值（Map / Set 的键）。
uint64_t thesis_text_hash(const void *text) noexcept;
int64_t thesis_text_compare(const void *a, const void *b) noexcept;
int64_t thesis_text_len(const void *text) noexcept;
void *thesis_text_slice(const void *text, int64_t begin, int64_t end) noexcept;
bool thesis_text_contains(const void *text, const void *needle) noexcept;
void *thesis_text_from_int(int64_t value) noexcept;
int64_t thesis_text_parse_int(const void *text, int64_t *out) noexcept;
}
