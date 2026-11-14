#pragma once

// `Bytes`：任意字节序，可含 NUL（ROADMAP 2.3 / §10 第 1 条）。
//
// 运行期表示和 `Text` 一样：8 字节长度 + 字节 + 结尾 NUL。所有读路径都必须
// 按**长度**处理，绝不能用 `strlen` / `strcmp` / `strstr` —— `Bytes` 的核心
// 用途就是装 NUL。`bytes.cpp` 里的每个函数都守这条。

#include <cstdint>

#include "memory.h"

extern const ThesisHeapTypeInfo thesis_bytes_heap_type;

extern "C" {
/// 8 字节长度前缀之后就是字节本身；结尾补一个 NUL 供调试器和 `%s` 用。
const char *thesis_bytes_data(const void *bytes) noexcept;
int64_t thesis_bytes_length(const void *bytes) noexcept;
/// 从一段裸字节造一个 `Bytes`；返回**持有一份引用**的堆对象。
void *thesis_bytes_from_raw(const char *data, int64_t length) noexcept;
/// 逐字节相等：1 = 相等。
int64_t thesis_bytes_equal(const void *a, const void *b) noexcept;
/// 打印成 `b"\x61\x00"`：十六进制、逐字节稳定（跨平台输出必须相同）。
void thesis_format_bytes(void *sink, const void *bytes) noexcept;
}
