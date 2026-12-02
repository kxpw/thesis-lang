#pragma once

// ROADMAP 2.4 文本操作的运行期原语。
//
// 边界（写下来，别靠猜）：
//
//   * 下标和长度一律按**码点**算。`text_len("你好") == 2`，不是 6 个字节，
//     也不是用户看到的「字」—— 一个 emoji 组合序列在码点层是好几项。
//     字节层的事实只有 `text_bytes` / `text_from_bytes` 和 `Bytes` 认识。
//   * 非法 UTF-8 的字节按一个 U+FFFD 计（和 `thesis_text_len` 的 `cpWidth`
//     一致）。这样「切片、查找、大小写」在坏输入上不会互相矛盾。
//   * 大小写是 **simple case mapping**：ASCII、Latin-1、Latin Extended-A 的
//     大小写对、希腊字母、西里尔字母。它不处理 `ß -> SS` 这类全长映射，
//     那需要 Unicode 的大小写折叠表；写成文档里的边界，不假装是全集的。
//   * 排序和比较仍然按**字节序**（`thesis_text_compare`），不按语言环境。

#include <cstdint>

extern "C" {

/// 分配一个长度为 length 的不可变 Text，内容未初始化（只写 NUL 终止符）。
/// 调用方必须在返回前写满 [0, length)。运行期内部使用，给那些能证明输出
/// 合法且长度已知的转换省掉一次中间 `std::string` 拷贝。
void *thesis_text_alloc_uninit(int64_t length) noexcept;

/// `text_split(s, sep) -> List<Text>`：按 sep 的一切非重叠出现切开。
/// `sep` 为空串时不切（返回 `[s]`），否则 `s` 为空时返回 `[""]`。
/// 开头/结尾的分隔符各自产生一个空串，因此
/// `text_join(text_split(s, sep), sep) == s` 恒成立。
void *thesis_text_split(const void *s, const void *sep, uint32_t heap_type) noexcept;

/// `text_join(parts, sep) -> Text`：一次分配算总长再逐段拷，不是逐段拼接。
void *thesis_text_join(const void *parts, const void *sep) noexcept;

/// `text_trim(s) -> Text`：去掉两端的 Unicode White_Space 码点。
void *thesis_text_trim(const void *s) noexcept;

/// `text_starts_with` / `text_ends_with`：1 = 是。
int64_t thesis_text_starts_with(const void *s, const void *part) noexcept;
int64_t thesis_text_ends_with(const void *s, const void *part) noexcept;

/// `text_find(s, part) -> Option<Int>`：1 = 找到并写入码点下标，0 = 没有。
/// 空 `part` 恒为 `Some(0)`。
int64_t thesis_text_find(const void *s, const void *part, int64_t *out) noexcept;

/// `text_replace(s, from, to) -> Text`：替换一切非重叠出现。
/// `from` 为空串时不替换（返回 `s` 的一份拷贝），否则会无限展开。
void *thesis_text_replace(const void *s, const void *from, const void *to) noexcept;

/// `text_upper` / `text_lower`：见上面的 simple case mapping 边界。
void *thesis_text_upper(const void *s) noexcept;
void *thesis_text_lower(const void *s) noexcept;

/// `text_chars(s) -> List<Text>`：每个码点一个 `Text`。
void *thesis_text_chars(const void *s, uint32_t heap_type) noexcept;

/// `text_bytes(s) -> Bytes`：原样字节。
void *thesis_text_bytes(const void *s) noexcept;

/// `text_from_codepoint(cp) -> Result<Text, TextError.InvalidUtf8(at)`：
/// 一个码点 → 一个 `Text`。非法（代理对、> U+10FFFF）返回 null 并把 `*at` 置 0。
/// 为什么需要它：`\uXXXX` 的转义要用**码点**造字符，而语言里没有「从字节造
/// Bytes」的入口（2.3 / 2.4 刻意没做）。没有这个原语，JSON 库只能拒绝所有
/// `\u` 转义 —— 那过不了「必须接受」的用例。
void *thesis_text_from_codepoint(int64_t cp, int64_t *at) noexcept;

/// `text_from_bytes(b) -> Result<Text, TextError.InvalidUtf8(at)`：
/// 合法则返回持有一份引用的 `Text` 并把 `*at` 置 -1；非法则返回 null
/// 并把 `*at` 置成第一个非法字节的下标。
void *thesis_text_from_bytes(const void *b, int64_t *at) noexcept;

/// C 的 `const char*` → 运行时 `Text`（**复制**）。`extern fn … -> Text` 的返回
/// 转换用它：C 库的指针归 C 库，不能直接当成有引用计数的 Text 对象。
/// 非法 UTF-8 返回 nullptr，`*at` 是第一个坏字节的位置。
void *thesis_text_from_c_str(const char *text, int64_t *at) noexcept;

/// Like text_from_bytes(bytes_slice(b, begin, end)), without allocating the slice.
/// Invalid UTF-8 offsets are relative to the clamped slice, not to b.
void *thesis_text_from_bytes_range(const void *b, int64_t begin, int64_t end,
                                  int64_t *at) noexcept;
}
