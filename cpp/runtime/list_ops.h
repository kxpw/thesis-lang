#pragma once

// ROADMAP 2.5 的列表与映射原语。边界写在这里，别靠猜：
//
//   * 全部操作返回**新的** `List`（值语义），原列表不动。追加的摊销线性已在
//     1.8 落地（`thesis_list_append_take`），这里不重复。
//   * `list_slice` 越界**夹紧**，和 `text_slice` 一致：负数当 0、超过长度当尾部、
//     `from > to` 给空列表。
//   * `list_sort` 只认 `Int`、`Float`、`Text` 三种元素；它们各自有全序。
//     其它元素类型要排序就写 `list_sort_by`，用一个键函数把它降到这三种之一。
//   * 两种排序都是**稳定**的：相等元素保持原来的相对顺序。
//   * `list_has` 用调用方给的相等函数（编译器按元素类型生成），所以它和 `==`
//     是同一条规则，不会出现「`==` 说相等、`list_has` 说没有」。
//   * `map_keys` / `map_values` 按**插入顺序**（1.8 的 Map 就是这个顺序）。
//
// 元素一律按 `element_size` 字节搬运；拥有引用的元素通过 List 堆类型的
// visitor 在新缓冲上各 retain 一次。

#include <cstdint>

extern "C" {

/// `list_slice(xs, from, to)`：码点式的区间语义，但单位是元素。
void *thesis_list_slice(const void *xs, int64_t from, int64_t to, uint32_t heap_type,
                        int64_t element_size) noexcept;

/// `list_concat(a, b)`：一次分配装下两段。
void *thesis_list_concat(const void *a, const void *b, uint32_t heap_type,
                         int64_t element_size) noexcept;

/// `list_reverse(xs)`：逆序，一次分配。
void *thesis_list_reverse(const void *xs, uint32_t heap_type, int64_t element_size) noexcept;

/// `list_has(xs, v)`：1 = 存在。`equal` 是 `int64_t (*)(const void*, const void*)`，
/// 两个参数都是**元素地址**。
int64_t thesis_list_has(const void *xs, const void *value, int64_t element_size,
                        void *equal) noexcept;

/// `list_sort(xs)`：`kind` 0 = Int、1 = Float、2 = Text。
void *thesis_list_sort(const void *xs, int64_t kind, uint32_t heap_type,
                       int64_t element_size) noexcept;

/// `list_sort_by(xs, key)`：`comparator` 是 `int32_t (*)(const void*, const void*, void*)`，
/// 前两个参数是**元素地址**，第三个是调用方给的不透明上下文（闭包）。
void *thesis_list_sort_by(const void *xs, void *comparator, void *context, uint32_t heap_type,
                          int64_t element_size) noexcept;

/// `list_sort_by(xs, key)` 的装饰版本：`keyOf` 是 `void (*)(元素地址, 闭包, int64_t 输出)`，
/// 每个元素只求一次键（Int / Float 键，8 字节）。`kind` 同 `thesis_list_sort`。
void *thesis_list_sort_by_key(const void *xs, void *keyOf, void *context, int64_t kind,
                             uint32_t heap_type, int64_t element_size) noexcept;

/// `map_keys(m)` / `map_values(m)`：按插入顺序取出，元素各持一份引用。
void *thesis_map_keys(void *map, uint32_t list_heap_type, int64_t element_size) noexcept;
void *thesis_map_values(void *map, uint32_t list_heap_type, int64_t element_size) noexcept;
}
