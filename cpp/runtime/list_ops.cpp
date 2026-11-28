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
///
/// `less` 按值传进来（模板参数），所以内层那个「比较」是直接展开的：没有逐元素
/// 的间接调用。两段的接缝若已经有序（`!less(右首, 左尾)`），整段直搬 —— 这让
/// 「几乎有序」的输入退化成 memcpy，对随机输入也只多一次比较。
/// `sizeof(T)` 在编译期已知的归并：搬运是 `T` 的读/写，不是 `memcpy(size)`。
template <class Word, class Less>
void mergeSortFixed(char *data, int64_t count, Less less);

template <class Less>
void mergeSort(char *data, int64_t count, int64_t elementSize, Less less) {
  if (count < 2 || elementSize <= 0) return;
  // 元素宽度的分发：8 / 4 字节元素用**定宽字**搬运，`memcpy(size)` 里那个
  // 运行期长度就变成了常量，整段归并才真的被展开成 load/store；否则每搬一个
  // 元素都是一次带长度参数的 libc 调用。其余宽度回落到通用版。
  if (elementSize == 8) return mergeSortFixed<int64_t>(data, count, less);
  if (elementSize == 4) return mergeSortFixed<int32_t>(data, count, less);
  const auto size = static_cast<size_t>(elementSize);
  std::vector<char> scratch(static_cast<size_t>(count) * size);
  char *source = data;
  char *target = scratch.data();
  for (int64_t width = 1; width < count; width *= 2) {
    for (int64_t begin = 0; begin < count; begin += 2 * width) {
      const int64_t middle = begin + width < count ? begin + width : count;
      const int64_t end = begin + 2 * width < count ? begin + 2 * width : count;
      if (middle >= end || !less(source + middle * elementSize, source + (middle - 1) * elementSize)) {
        std::memcpy(target + begin * elementSize, source + begin * elementSize,
                    static_cast<size_t>((end - begin) * elementSize));
        continue;
      }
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

/// `sizeof(T)` 在编译期已知的归并：搬运是 `T` 的读/写，不是 `memcpy(size)`。
template <class Word, class Less>
void mergeSortFixed(char *data, int64_t count, Less less) {
  auto *words = reinterpret_cast<Word *>(data);
  std::vector<Word> scratch(static_cast<size_t>(count));
  Word *source = words;
  Word *target = scratch.data();
  auto address = [](Word *base, int64_t index) {
    return reinterpret_cast<const char *>(base + index);
  };
  for (int64_t width = 1; width < count; width *= 2) {
    for (int64_t begin = 0; begin < count; begin += 2 * width) {
      const int64_t middle = begin + width < count ? begin + width : count;
      const int64_t end = begin + 2 * width < count ? begin + 2 * width : count;
      if (middle >= end || !less(address(source, middle), address(source, middle - 1))) {
        std::copy(source + begin, source + end, target + begin);
        continue;
      }
      int64_t i = begin, j = middle, out = begin;
      while (i < middle && j < end) {
        if (less(address(source, j), address(source, i))) target[out++] = source[j++];
        else target[out++] = source[i++];
      }
      while (i < middle) target[out++] = source[i++];
      while (j < end) target[out++] = source[j++];
    }
    Word *swap = source; source = target; target = swap;
    if (width > count / 2) break;
  }
  if (source != words) std::copy(source, source + count, words);
}

/// 键的全序：0 = Int、1 = Float、2 = Text。与发射器里的 `sortKindOf` 一致。
int compareKey(const char *a, const char *b, int64_t kind) {
  if (kind == 0) {
    int64_t x = 0, y = 0;
    std::memcpy(&x, a, sizeof x);
    std::memcpy(&y, b, sizeof y);
    return x < y ? -1 : x > y ? 1 : 0;
  }
  if (kind == 1) return compareFloat(a, b);
  const void *x = nullptr, *y = nullptr;
  std::memcpy(&x, a, sizeof x);
  std::memcpy(&y, b, sizeof y);
  const int64_t order = thesis_text_compare(x, y);
  return order < 0 ? -1 : order > 0 ? 1 : 0;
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
    const char *src = elementsOf(xs);
    // 8 / 4 字节元素用定宽字倒着搬：`memcpy(size)` 里的运行期长度与逐元素
    // 逆向寻址一起把循环变成了未展开的形式，`count * 8` 的逆序拷贝反而是
    // 一次可以向量化的写。其余宽度回落到通用版。
    if (element_size == 8) {
      auto *to = reinterpret_cast<int64_t *>(dst);
      auto *from = reinterpret_cast<const int64_t *>(src);
      for (int64_t i = 0; i < count; ++i) to[i] = from[count - 1 - i];
    } else if (element_size == 4) {
      auto *to = reinterpret_cast<int32_t *>(dst);
      auto *from = reinterpret_cast<const int32_t *>(src);
      for (int64_t i = 0; i < count; ++i) to[i] = from[count - 1 - i];
    } else {
      const auto size = static_cast<size_t>(element_size);
      for (int64_t i = 0; i < count; ++i)
        std::memcpy(dst + i * element_size, src + (count - 1 - i) * element_size, size);
    }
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
    // 比较器在这里是**直接**绑定的，不走函数指针：`kind` 已定，三种情形各自的
    // 比较都能被内联进归并的内层循环。
    char *data = elementsMutable(out);
    if (kind == 0)
      mergeSort(data, count, element_size, [](const char *a, const char *b) {
        int64_t x = 0, y = 0;
        std::memcpy(&x, a, sizeof x);
        std::memcpy(&y, b, sizeof y);
        return x < y;
      });
    else if (kind == 1)
      mergeSort(data, count, element_size, [](const char *a, const char *b) {
        return compareFloat(a, b) < 0;
      });
    else
      mergeSort(data, count, element_size, [](const char *a, const char *b) {
        return compareText(a, b) < 0;
      });
    return out;
  });
}

// 装饰-排序-去装饰。`keyOf(elem, context, out)` 把键写进 `out`（8 字节）——
// 每个元素只求一次键，而不是每次比较求两次。发射器只在键类型没有引用计数
// （Int / Float）时走这条路：Text 键的所有权得跟着元素走，代价不值得。
extern "C" void *thesis_list_sort_by_key(const void *xs, void *keyOf, void *context, int64_t kind,
                                        uint32_t heap_type, int64_t element_size) noexcept {
  return boundary([&]() -> void * {
    if (!xs || element_size <= 0 || !keyOf) fail("invalid List sort_by");
    const int64_t count = countOf(xs);
    void *out = allocate(count, heap_type, element_size);
    auto size = static_cast<size_t>(count * element_size);
    char *data = elementsMutable(out);
    std::memcpy(data, elementsOf(xs), size);
    retainChildren(out, heap_type);
    if (count < 2) return out;
    auto *fn = reinterpret_cast<void (*)(const void *, void *, void *)>(keyOf);
    struct Keyed {
      int64_t key;
      int64_t index;
    };
    std::vector<Keyed> keyed(static_cast<size_t>(count));
    for (int64_t i = 0; i < count; ++i) {
      int64_t key = 0;
      fn(data + i * element_size, context, &key);
      keyed[static_cast<size_t>(i)] = Keyed{key, i};
    }
    // 稳定性：归并本身稳定，`keyed` 是按原下标顺序填的，相等键的相对次序不变。
    mergeSort(reinterpret_cast<char *>(keyed.data()), count, static_cast<int64_t>(sizeof(Keyed)),
              [kind](const char *a, const char *b) {
                const auto *x = reinterpret_cast<const Keyed *>(a);
                const auto *y = reinterpret_cast<const Keyed *>(b);
                return compareKey(reinterpret_cast<const char *>(&x->key),
                                  reinterpret_cast<const char *>(&y->key), kind) < 0;
              });
    // 按排序后的下标重排元素字节（scratch 里是原样副本）。
    std::vector<char> original(static_cast<size_t>(count) * static_cast<size_t>(element_size));
    std::memcpy(original.data(), data, size);
    for (int64_t i = 0; i < count; ++i) {
      const int64_t from = keyed[static_cast<size_t>(i)].index;
      std::memcpy(data + i * element_size, original.data() + from * element_size,
                  static_cast<size_t>(element_size));
    }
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
    auto *fn = reinterpret_cast<int32_t (*)(const void *, const void *, void *)>(comparator);
    mergeSort(elementsMutable(out), count, element_size,
              [fn, context](const char *a, const char *b) { return fn(a, b, context) < 0; });
    return out;
  });
}

extern "C" void *thesis_map_keys(void *map, uint32_t list_heap_type, int64_t element_size) noexcept {
  return thesis_runtime::projectCollectionSide(map, list_heap_type, element_size, false);
}

extern "C" void *thesis_map_values(void *map, uint32_t list_heap_type, int64_t element_size) noexcept {
  return thesis_runtime::projectCollectionSide(map, list_heap_type, element_size, true);
}
