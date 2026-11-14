// ROADMAP 2.5 的列表与映射算法。边界写在 `list_ops.h` 的开头。
//
// 为什么单独一个文件：`collections.cpp` 管的是**集合的表示与写时复制**（句柄、
// 容量、引用计数），这里管的是**读侧算法**（切片、拼接、排序）。改表示的
// 人不该顺手改排序的稳定性。

#include "list_ops.h"

#include <cstring>
#include <limits>
#include <vector>

#include "collections.h"
#include "memory.h"
#include "trap.h"

namespace {

[[noreturn]] void fail(const char *message) noexcept {
  (void)message;
  thesis_trap("运行时内部错误", nullptr, 0, nullptr);
}

template <class F> auto boundary(F f) noexcept -> decltype(f()) {
  try {
    return f();
  } catch (...) {
    fail("list operation failed");
  }
}

void retainingVisit(void *child, void *) { thesis_retain(child); }

const char *payloadOf(const void *list) { return static_cast<const char *>(list); }
const char *elementsOf(const void *list) { return payloadOf(list) + sizeof(ThesisListPayload); }
char *elementsMutable(void *list) { return static_cast<char *>(list) + sizeof(ThesisListPayload); }
int64_t countOf(const void *list) {
  return static_cast<const ThesisListPayload *>(list)->count;
}

/// 新分配一块 `count` 个元素的 List；元素字节由调用方填。
/// 填完必须调 `retainChildren` —— 那些字节搬过来的是**共享**的引用。
void *allocate(int64_t count, uint32_t heap_type, int64_t element_size) {
  void *list = thesis_list_alloc(heap_type, count, element_size);
  // count == 0 时 `thesis_list_alloc` 返回**只读的永久空列表**（heap 4）：
  // 写它的 count 是往只读段写，会直接崩。它本来就是 0，不用写。
  if (count > 0) static_cast<ThesisListPayload *>(list)->count = count;
  return list;
}

/// 让新缓冲为每个元素各持一份引用（visitor 只访问已计入 count 的元素）。
void retainChildren(void *list, uint32_t heap_type) {
  if (countOf(list) <= 0) return;  // 永久空列表没有子引用
  const auto *info = thesis_type_info(heap_type);
  if (!info) fail("missing dynamic List heap type");
  if (info->visit) info->visit(list, retainingVisit, nullptr);
}

int compareInt(const void *a, const void *b) {
  int64_t x = 0, y = 0;
  std::memcpy(&x, a, sizeof x);
  std::memcpy(&y, b, sizeof y);
  return x < y ? -1 : x > y ? 1 : 0;
}
int compareFloat(const void *a, const void *b) {
  double x = 0, y = 0;
  std::memcpy(&x, a, sizeof x);
  std::memcpy(&y, b, sizeof y);
  // NaN 没有全序：把 NaN 排在所有数之前，和 IEEE 的「无序」相比这是一个**决定**。
  // 不加这一条，排序在这些输入上就不是全序，稳定性也无从谈起。
  const bool xn = x != x, yn = y != y;
  if (xn || yn) return xn && yn ? 0 : xn ? -1 : 1;
  return x < y ? -1 : x > y ? 1 : 0;
}
int compareText(const void *a, const void *b) {
  const void *x = nullptr, *y = nullptr;
  std::memcpy(&x, a, sizeof x);
  std::memcpy(&y, b, sizeof y);
  const int64_t order = thesis_text_compare(x, y);
  return order < 0 ? -1 : order > 0 ? 1 : 0;
}

/// 稳定的自底向上归并：先把元素搬进临时缓冲，再逐轮把两段并回去。
/// 元素字节整体搬运，不对元素做 retain/release —— 排序是**置换**所有权，
/// 计数不该动。
void stableMerge(char *data, int64_t count, int64_t elementSize,
                 int (*compare)(const void *, const void *), void *comparator, void *context) {
  if (count < 2 || elementSize <= 0) return;
  const auto size = static_cast<size_t>(elementSize);
  std::vector<char> scratch(static_cast<size_t>(count) * size);
  char *source = data;
  char *target = scratch.data();
  auto less = [&](const char *a, const char *b) {
    if (comparator) {
      auto *fn = reinterpret_cast<int32_t (*)(const void *, const void *, void *)>(comparator);
      return fn(a, b, context) < 0;
    }
    return compare(a, b) < 0;
  };
  for (int64_t width = 1; width < count; width *= 2) {
    for (int64_t begin = 0; begin < count; begin += 2 * width) {
      const int64_t middle = begin + width < count ? begin + width : count;
      const int64_t end = begin + 2 * width < count ? begin + 2 * width : count;
      int64_t i = begin, j = middle, out = begin;
      while (i < middle && j < end) {
        if (less(source + j * elementSize, source + i * elementSize)) {
          std::memcpy(target + out * elementSize, source + j * elementSize, size);
          ++j;
        } else {
          std::memcpy(target + out * elementSize, source + i * elementSize, size);
          ++i;
        }
        ++out;
      }
      while (i < middle) { std::memcpy(target + out * elementSize, source + i * elementSize, size); ++i; ++out; }
      while (j < end) { std::memcpy(target + out * elementSize, source + j * elementSize, size); ++j; ++out; }
    }
    char *swap = source; source = target; target = swap;
    if (width > count / 2) break;
  }
  if (source != data) std::memcpy(data, source, static_cast<size_t>(count) * size);
}

}  // namespace

extern "C" void *thesis_list_slice(const void *xs, int64_t from, int64_t to, uint32_t heap_type,
                                   int64_t element_size) noexcept {
  return boundary([&]() -> void * {
    if (!xs || element_size <= 0) fail("invalid List slice");
    const int64_t count = countOf(xs);
    if (from < 0) from = 0;
    if (to < 0) to = 0;
    if (from > count) from = count;
    if (to > count) to = count;
    if (to < from) to = from;
    void *out = allocate(to - from, heap_type, element_size);
    if (to > from)
      std::memcpy(elementsMutable(out), elementsOf(xs) + from * element_size,
                  static_cast<size_t>((to - from) * element_size));
    retainChildren(out, heap_type);
    return out;
  });
}

extern "C" void *thesis_list_concat(const void *a, const void *b, uint32_t heap_type,
                                    int64_t element_size) noexcept {
  return boundary([&]() -> void * {
    if (!a || !b || element_size <= 0) fail("invalid List concat");
    const int64_t na = countOf(a), nb = countOf(b);
    void *out = allocate(na + nb, heap_type, element_size);
    if (na) std::memcpy(elementsMutable(out), elementsOf(a), static_cast<size_t>(na * element_size));
    if (nb) std::memcpy(elementsMutable(out) + na * element_size, elementsOf(b),
                        static_cast<size_t>(nb * element_size));
    retainChildren(out, heap_type);
    return out;
  });
}

extern "C" void *thesis_list_reverse(const void *xs, uint32_t heap_type,
                                     int64_t element_size) noexcept {
  return boundary([&]() -> void * {
    if (!xs || element_size <= 0) fail("invalid List reverse");
    const int64_t count = countOf(xs);
    void *out = allocate(count, heap_type, element_size);
    auto *dst = elementsMutable(out);
    const auto size = static_cast<size_t>(element_size);
    for (int64_t i = 0; i < count; ++i)
      std::memcpy(dst + i * element_size, elementsOf(xs) + (count - 1 - i) * element_size, size);
    retainChildren(out, heap_type);
    return out;
  });
}

extern "C" int64_t thesis_list_has(const void *xs, const void *value, int64_t element_size,
                                   void *equal) noexcept {
  if (!xs || !value || element_size <= 0 || !equal) fail("invalid List has");
  auto *fn = reinterpret_cast<int64_t (*)(const void *, const void *)>(equal);
  const int64_t count = countOf(xs);
  const char *elements = elementsOf(xs);
  for (int64_t i = 0; i < count; ++i)
    if (fn(elements + i * element_size, value)) return 1;
  return 0;
}

extern "C" void *thesis_list_sort(const void *xs, int64_t kind, uint32_t heap_type,
                                  int64_t element_size) noexcept {
  return boundary([&]() -> void * {
    if (!xs || element_size <= 0) fail("invalid List sort");
    const int64_t count = countOf(xs);
    void *out = allocate(count, heap_type, element_size);
    auto size = static_cast<size_t>(count * element_size);
    std::memcpy(elementsMutable(out), elementsOf(xs), size);
    retainChildren(out, heap_type);
    int (*compare)(const void *, const void *) = kind == 0 ? compareInt
        : kind == 1 ? compareFloat : compareText;
    stableMerge(elementsMutable(out), count, element_size, compare, nullptr, nullptr);
    return out;
  });
}

extern "C" void *thesis_list_sort_by(const void *xs, void *comparator, void *context,
                                     uint32_t heap_type, int64_t element_size) noexcept {
  return boundary([&]() -> void * {
    if (!xs || element_size <= 0 || !comparator) fail("invalid List sort_by");
    const int64_t count = countOf(xs);
    void *out = allocate(count, heap_type, element_size);
    std::memcpy(elementsMutable(out), elementsOf(xs), static_cast<size_t>(count * element_size));
    retainChildren(out, heap_type);
    stableMerge(elementsMutable(out), count, element_size, nullptr, comparator, context);
    return out;
  });
}

/// 把集合第 i 项的两个输出拷出来。`thesis_collection_at_copy` 给的是**持有**
/// 的副本（它自己 retain 过），所以直接放进列表就是列表的引用，不再加一次。
extern "C" void thesis_collection_at_copy(void *handle, int64_t index, void *outKey,
                                          void *outValue) noexcept;

namespace {
void *collectionSide(void *map, uint32_t list_heap_type, int64_t element_size, bool values) {
  if (!map || element_size <= 0) fail("invalid Map projection");
  const int64_t count = thesis_collection_size(map);
  void *out = allocate(count, list_heap_type, element_size);
  // 逐项抬高 count，所以先从 0 起；空表直接返回只读的永久空列表，不写它。
  if (count > 0) static_cast<ThesisListPayload *>(out)->count = 0;
  auto *elements = elementsMutable(out);
  for (int64_t i = 0; i < count; ++i) {
    void *slot = elements + i * element_size;
    if (values) thesis_collection_at_copy(map, i, nullptr, slot);
    else thesis_collection_at_copy(map, i, slot, nullptr);
    // 逐个抬高 count：异常路径上已经填好的元素也要被 visitor 看到。
    static_cast<ThesisListPayload *>(out)->count = i + 1;
  }
  return out;
}
}  // namespace

extern "C" void *thesis_map_keys(void *map, uint32_t list_heap_type, int64_t element_size) noexcept {
  return boundary([&]() -> void * { return collectionSide(map, list_heap_type, element_size, false); });
}

extern "C" void *thesis_map_values(void *map, uint32_t list_heap_type, int64_t element_size) noexcept {
  return boundary([&]() -> void * { return collectionSide(map, list_heap_type, element_size, true); });
}
