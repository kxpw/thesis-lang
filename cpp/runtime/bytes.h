#pragma once

// `Bytes`：任意字节序，可含 NUL（ROADMAP 2.3 / §10 第 1 条）。
//
// 运行期表示和 `Text` 一样：8 字节长度 + 字节 + 结尾 NUL。所有读路径都必须
// 按**长度**处理，绝不能用 `strlen` / `strcmp` / `strstr` —— `Bytes` 的核心
// 用途就是装 NUL。`bytes.cpp` 里的每个函数都守这条。

#include <cstdint>

#include "memory.h"

extern const ThesisHeapTypeInfo thesis_bytes_heap_type;
extern const ThesisHeapTypeInfo thesis_bytes_view_heap_type;

/// 只读 `Bytes` 视图的载荷。长度仍在偏移 0，所以 `len` / 相等 / 哈希不需要
/// 为视图分叉；只有取数据指针时看一眼类型。`owner` 是 RC 边，释放视图时由
/// 类型描述符的 `visit` 交给内存系统的 drain。
struct ThesisBytesViewPayload {
  int64_t length;
  const char *data;
  void *owner;
};

extern "C" {
/// 8 字节长度前缀之后就是字节本身；结尾补一个 NUL 供调试器和 `%s` 用。
const char *thesis_bytes_data(const void *bytes) noexcept;
int64_t thesis_bytes_length(const void *bytes) noexcept;
/// 从一段裸字节造一个 `Bytes`；返回**持有一份引用**的堆对象。
void *thesis_bytes_from_raw(const char *data, int64_t length) noexcept;
/// 造一个不复制数据的只读视图，并 retain `owner`（可为 null）。
void *thesis_bytes_view(const char *data, int64_t length, void *owner) noexcept;
/// 逐字节相等：1 = 相等。
int64_t thesis_bytes_equal(const void *a, const void *b) noexcept;
/// 把 `List<Int>` 的每个元素当成一个字节。任一元素不在 0..255 时返回 null
/// （调用方折成 `None`）；不截断，也不跳过坏的项。
void *thesis_bytes_from_list(const void *list) noexcept;
/// 按字节内容算；逐字节相等的 `Bytes` 一定同值（Map / Set 的键）。
uint64_t thesis_bytes_hash(const void *bytes) noexcept;
/// 打印成 `b"\x61\x00"`：十六进制、逐字节稳定（跨平台输出必须相同）。
void thesis_format_bytes(void *sink, const void *bytes) noexcept;
/// ROADMAP 2.6 带进来的三个最小原语：`Bytes` 上的**按字节**访问。
///
/// 为什么现在才加：2.3 / 2.4 刻意只做了「能拿、能相等、能打印、能看长度」。
/// 2.6 的要求是「解析 10 MB 不比 Python 慢 3 倍以上」，而在 `Text` 上逐字符
/// 扫描是 O(n²)（`text_slice` 每次都要从头走）。要在 thesis 里写出线性时间的
/// 解析器，就必须有一个 O(1) 的字节读取口。
///
/// 边界：`thesis_bytes_at` 返回 0..255；越界由调用方处理（返回 -1）。
int64_t thesis_bytes_at(const void *bytes, int64_t index) noexcept;
/// `[begin, end)` 的字节切片，越界夹紧（和 `text_slice` 同一套规则）。
void *thesis_bytes_slice(const void *bytes, int64_t begin, int64_t end) noexcept;
}
