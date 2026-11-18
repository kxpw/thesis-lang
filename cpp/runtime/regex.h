#pragma once

// 正则三内建（`regex_match` / `regex_find` / `regex_replace`）的运行期原语。
//
// 为什么自己写：本机没有 RE2 / PCRE / Oniguruma，也不联网取。回溯引擎有指数级
// 最坏情况（ReDoS），而 thesis 的立场是「example 必须确定、可重放」—— 一个
// 「同一输入可能跑 1 ms 也可能跑 1 小时」的正则库不该进标准库。这里用
// **Thompson 构造 + Pike VM**：每个输入位置最多保留「程序里每条指令一个线程」，
// 时间 O(n·m)、空间 O(m·捕获组数)，没有回溯，也就没有 ReDoS。
//
// 支持的语法（本文件就是清单，别靠猜）：
//   * 字面量（任意码点，UTF-8 输入按**码点**匹配）；
//   * `.` —— 除 U+000A (`\n`) 以外的任意码点；
//   * 字符类 `[abc]`、`[a-z]`、`[^...]`、`[a-]`（末尾的 `-` 是字面量）；
//   * 转义 `\d \w \s \n \t \r \\`，以及把任一 ASCII 标点转义成它自己
//     （`\.` `\*` `\(` `\{` `\-` 等）；`\d` = ASCII 数字，`\w` = 字母/数字/下划线，
//     `\s` = `\t \n \v \f \r 空格`；
//   * 锚点 `^`（只匹配整个文本的开头）与 `$`（只匹配整个文本的结尾）；
//   * 分组 `(...)`（捕获）、选择 `|`、量词 `* + ?`；
//   * 有界量词 `{m}` / `{m,}` / `{m,n}`（m ≤ n ≤ 1000；超了是 InvalidPattern）。
//
// **不支持**（解析器拒绝，报 `RegexError.InvalidPattern(pattern, at)`，
// `at` 是第一个看不懂的字符的**码点**下标）：
//   * 反向引用（`\1` … `\9`）；
//   * lookaround / 非捕获组 / 命名组（任何 `(?` 开头）；
//   * `\b` `\B` 等边界断言、`\A` `\z` `\G`、`\uXXXX`；
//   * 递归、条件、注释组；
//   * 未转义的 `{` 出现在原子之后但不成有界量词（想匹配字面 `{` 写 `\{`）。
// 本引擎天然线性，不存在「会退化为回溯的构造」；解析器拒绝的是**看不懂**的
// 结构，而不是「可能很慢」的结构 —— 前者无法保证语义，后者不需要担心。
//
// 下标约定：与 `text_len` / `text_slice` 一致，一律按**码点**算。非法 UTF-8
// 的字节按一个 U+FFFD 计（和 `thesis_text_len` 的 `cpWidth` 一致）。
//
// 错误通道：pattern 不合法时原语返回 `-1`（或 null）并把码点下标写进 `*at`；
// 这一层不认识 `RegexError` 枚举，枚举的布局归发射器。

#include <cstdint>

extern "C" {

/// `regex_match(pattern, text) -> Result<Bool, RegexError>` 的原语。
/// 语义是**整串匹配**（等价于把 pattern 包成 `^…$`）；用户不需要自己写 `^…$`，
/// 写了也只是重复一次同样的断言。
/// 返回 1 = 匹配、0 = 不匹配、-1 = pattern 不合法（此时写 `*at`）。
int64_t thesis_regex_match_raw(const void *pattern, const void *text, int64_t *at) noexcept;

/// `regex_find(pattern, text) -> Result<Option<RegexMatch>, RegexError>` 的原语。
/// 返回 1 = 找到（写 `*start` / `*end`，码点下标，左闭右开）、
/// 0 = 没有、-1 = pattern 不合法（写 `*at`）。
///
/// `*groups` 在找到时收到一个**持有一份引用**的 `List<Text>`：第 i 项是第 i 个
/// 捕获组（i 从 1 数起，按 `(` 的先后），组没有参与匹配时是空串。整串匹配本身
/// 由 `start` / `end` 表示，所以列表里**不含**第 0 组。没有捕获组时是空列表。
/// 没找到时 `*groups` 置 null（不分配）。
int64_t thesis_regex_find_raw(const void *pattern, const void *text, int64_t *start,
                              int64_t *end, void **groups, uint32_t heap_type,
                              int64_t *at) noexcept;

/// `regex_replace(pattern, text, to) -> Result<Text, RegexError>` 的原语。
/// 替换**一切非重叠匹配**；`to` 里 `$0` = 整串匹配、`$1`–`$9` = 捕获组、
/// `$$` = 字面 `$`，其它 `$` 原样保留。空匹配也替换，然后前进一个码点
/// （不会无限展开）。pattern 不合法时返回 null 并写 `*at`。
void *thesis_regex_replace_raw(const void *pattern, const void *text, const void *to,
                               int64_t *at) noexcept;
}
