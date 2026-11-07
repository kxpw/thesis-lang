// UTF-8 与文本小工具。
//
// thesis 的列号按 **码点** 计(和 Rust 的 `chars` 一致),所以词法分析先把源码
// 解码成码点数组,再按下标算列;输出时重新编码成 UTF-8 字节。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace thesis {

using Chars = std::vector<uint32_t>;

/// 源码字节 → 码点。非法字节按 U+FFFD 处理(Rust 的 `chars` 要求合法 UTF-8,
/// 读到非法字节时 Rust 会先在读文件那一步失败,这里不会走到)。
Chars decode(const std::string &text);

/// 单个码点 → UTF-8 字节。
std::string encode(uint32_t cp);

/// 码点区间 [begin, end) → UTF-8 字节。
std::string slice(const Chars &cs, size_t begin, size_t end);

/// 整个码点数组 → UTF-8 字节。
inline std::string slice(const Chars &cs) { return slice(cs, 0, cs.size()); }

/// 码点数组里从 start 开始的若干码点 → UTF-8 字节。
std::string sliceFrom(const Chars &cs, size_t start);

/// Rust `format!("{:?}", s)` 的等价物:带引号,转义 `\` `"` `'` 和控制符。
/// Rust 的 str Debug 会转义单引号,这个细节影响 `看不懂的字符 "…"` 的输出。
std::string debugQuote(const std::string &text);

/// 按第一个分隔符切分;找不到时返回 {整串, ""}。
std::pair<std::string, std::string> splitFirst(const std::string &text, char sep);

}  // namespace thesis
