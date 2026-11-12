// 统一的诊断类型:文件 / 行 / 列 / 源码行 / hint / 错误码。
//
// 诊断是这门语言的一部分,所以位置和建议是一等字段,不是可选的。
// 流水线各阶段共用这一种类型 —— CLI 只需要一个 catch。
//
// `code` 是契约,ID 一旦发出去就不能改;`message` / `hint` 是渲染,随时可以重写。
// 三种渲染(`format` / `formatShort` / `formatJson`)读的是同一组字段,
// 所以「人看到的」和「工具看到的」不可能对不上。
#pragma once

#include <stdexcept>
#include <string>
#include <vector>

#include "thesis/codes.h"

namespace thesis {

/// 源码:命令行给出的路径 + 按 '\n' 切出的行(用于画脱字符)。
/// 和 Rust 的 `source.split('\n')` 一致:行尾的 '\r' 会保留在行文本里。
struct Source {
  std::string file;
  std::vector<std::string> lines;

  Source() = default;
  Source(std::string f, std::vector<std::string> l) : file(std::move(f)), lines(std::move(l)) {}

  /// 1 起的行号 → 该行文本;越界(含 line == 0)返回空串。
  std::string lineText(size_t line) const {
    if (line == 0 || line > lines.size()) return std::string();
    return lines[line - 1];
  }
};

struct ThesisError : std::runtime_error {
  std::string message;
  std::string file = "<input>";
  /// 1 起;0 表示「不知道位置」。
  size_t line = 0;
  /// 1 起;0 表示「不知道列」。
  size_t col = 0;
  std::string hint;
  std::string source_line;
  /// 语言诊断的编号。`None` 表示「这不是语言的一部分」——后端 bug 和环境错误就是这种。
  DiagCode code = DiagCode::None;
  /// 出错的那个函数自己写下的 `intent`(原文,含三引号或引号)与它所在的源码行。
  ///
  /// thesis 的报错可以不说「你没满足类型系统」,而说「你没实现自己写下的意图」——
  /// 所以凡是「这段代码违背了它自己的规格」的诊断,都要把规格原样摆出来。
  /// 只有带这一项的码才会渲染它(见 `codeQuotesIntent`),快照因此不会被无关的
  /// intent 行污染。空串表示「这个函数没写 intent」或「这条码不引用」。
  std::string intent;
  size_t intent_line = 0;
  std::string intent_source_line;

  explicit ThesisError(std::string m);

  // 链式赋值:对应 Rust 的 with_file / with_span / with_hint / with_source_line。
  ThesisError &withFile(std::string f) { file = std::move(f); return *this; }
  ThesisError &at(size_t l, size_t c) { line = l; col = c; return *this; }
  ThesisError &withHint(std::string h) { hint = std::move(h); return *this; }
  ThesisError &withCode(DiagCode c) { code = c; return *this; }
  ThesisError &withSourceLine(std::string s) { source_line = std::move(s); return *this; }
  /// 挂上函数自己写下的 `intent`(`text` 是原文,带引号)。
  ThesisError &withIntent(std::string text, size_t l = 0) {
    intent = std::move(text);
    intent_line = l;
    return *this;
  }
  /// `intent` 那一段的源码行(不是出错行)。判空用 `intent` 判,所以越界可以留空。
  ThesisError &withIntentSourceLine(std::string s) { intent_source_line = std::move(s); return *this; }
  /// 位置 + 该位置的源码行,一次配好(源码行越界时留空)。
  ThesisError &locate(const Source &src, size_t l, size_t c) {
    file = src.file;
    line = l;
    col = c;
    source_line = src.lineText(l);
    return *this;
  }

  /// `file:line:col: message` + 源码行 + 脱字符 + intent + hint;末尾不带换行。
  ///
  /// 这是默认的渲染,也是诊断快照钉住的那一种。**带不带错误码都不改它**——
  /// 快照的护栏作用全靠这一点。是否渲染 `intent` 由码表决定(`codeQuotesIntent`),
  /// 不由「能不能拿到」决定:拿得到但这条码不引用,就不渲染。
  std::string format() const;

  /// 一行、可 grep 的形式:`file:line:col: error[T0101]: message`。
  /// 没有码时写 `error:`，和 `format()` 的区别只有源码行、hint 和那个码。
  std::string formatShort() const;

  /// 一个 JSON 对象,单行,字段顺序固定(快照和 diff 才稳定)。
  /// `code` 为 `None` 时写 `null`,不写空串:「没有码」是一个信息。
  std::string formatJson() const;
};

/// 一条警告。和 `ThesisError` 共用位置/提示的形状，但不阻断编译。
///
/// 警告可以带一个**结构化修复**：`fixEndCol > 0` 时，把源码里
/// `[fixLine:fixCol, fixLine:fixEndCol)` 这一段换成 `fixReplacement`。
/// 工具照这个区间替换就能消掉警告，不需要去解析 `rendered` 里的文字。
struct Warning {
  /// 语言诊断编号；`None` 表示这是「这个文件有两处 X」式的提示，不对应一条规则。
  DiagCode code = DiagCode::None;
  std::string message;
  std::string file = "<input>";
  /// 1 起；0 表示「不知道位置」。
  size_t line = 0;
  size_t col = 0;
  std::string hint;
  std::string sourceLine;

  /// 出错的函数自己写下的 `intent` 原文与它所在的行。只有 `codeQuotesIntent` 为真的码
  /// 才渲染它（和 `ThesisError` 同一套开关）。
  std::string intent;
  size_t intentLine = 0;
  std::string intentSourceLine;

  /// 结构化修复的区间（列按码点计，1 起，右端开）。`fixEndCol == 0` 表示没有修复。
  size_t fixLine = 0;
  size_t fixCol = 0;
  size_t fixEndCol = 0;
  std::string fixReplacement;

  /// `file:line:col: warning: message` + hint；末尾不带换行。
  std::string format() const;
  /// 单行 JSON，字段顺序固定，和 `ThesisError::formatJson()` 同一套字段名。
  std::string formatJson() const;
};

/// 按 '\n' 切行。行尾的 '\r' 保留在行文本里,末尾的空行也保留 ——
/// 和 Rust 的 `split('\n')` 一模一样,诊断里的源码行才不会错位。
std::vector<std::string> splitLines(const std::string &text);

/// 词法 / 语法 / 检查 / 推断各阶段都在自己的源文件里用这一句抛错。
/// 第一个参数是错误码:每个抛点都得说清它是哪一条,漏了就等于没进码表。
[[noreturn]] void fail(DiagCode code, const std::string &message, const std::string &hint,
                       const Source &src, size_t line, size_t col);

}  // namespace thesis
