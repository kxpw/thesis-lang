#pragma once

#include <cstddef>
#include <cstdint>

// Canonical managed pointers address the payload, exactly eight bytes after this
// header. There is no other size/header prefix. Current payload alignment is <= 8.
struct alignas(8) ThesisHeader {
  int32_t refs;
  uint32_t type_index;
};
static_assert(sizeof(ThesisHeader) == 8, "managed header must be eight bytes");
static_assert(offsetof(ThesisHeader, type_index) == 4, "type index must follow refs");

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
// ROADMAP 7.4 的两个数值堆类型（specs/numeric-design.md §3.3 / §4.2）。
// `BigInt`：载荷 `[i64 limb 个数][i64 符号][uint32_t limbs]`，大小可变。
// `FloatArray`：载荷 `[i64 个数][i64 容量][double 元素]`，大小可变。
// 两者的描述符里 `visit` 都是 null —— 载荷里没有指针，没有要遍历的 RC 边。
constexpr uint32_t THESIS_HEAP_BIGINT = 7;
constexpr uint32_t THESIS_HEAP_FLOATARRAY = 8;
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
int64_t thesis_live_objects() noexcept;
uint64_t thesis_live_bytes() noexcept;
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
int64_t thesis_text_compare(const void *a, const void *b) noexcept;
int64_t thesis_text_len(const void *text) noexcept;
void *thesis_text_slice(const void *text, int64_t begin, int64_t end) noexcept;
bool thesis_text_contains(const void *text, const void *needle) noexcept;
void *thesis_text_from_int(int64_t value) noexcept;
int64_t thesis_text_parse_int(const void *text, int64_t *out) noexcept;
}
