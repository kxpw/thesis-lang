// 词法分析:源码 → token 流(含缩进)。
//
// 缩进用 Indent / Dedent 两种 token 表示,规则和 Python 相同:
//   - 只允许空格,不允许 tab;
//   - 空行和整行注释不产生 token;
//   - 缩进必须回到某个已有的层级,否则报错。
//
// 两处和 Python 不一样的续行规则(见 INTERPRETER.md §2.1):
//
//   - **括号内自动续行**:`(` `[` 里的换行被吞掉,不产生 NEWLINE / INDENT / DEDENT。
//     这是「跨行表达式」的全部实现 —— 链式的 `.where()` 那一串能一路往下写。
//   - **字符串插值**:普通字符串里的 `{表达式}` 不是一个 token,而是一串:
//     `STR_START (文本表达式)? (STR_MID 文本表达式)* STR_END`。
//     三引号字符串是原文,里面不认插值。
//
// 列号按 **码点** 计(见 utf8.h),汉字算一列。
#pragma once

#include <string>
#include <vector>

#include "thesis/error.h"

namespace thesis {

enum class TokenKind {
  Kw,
  Ident,
  Number,
  Float,  // ValueKind::Text preserves the complete locale-independent literal.
  Str,
  Op,
  Newline,
  Indent,
  Dedent,
  Eof,
  /// 插值字符串的三个边界。见文件头。
  StrStart,
  StrMid,
  StrEnd
};

/// token 附带的值。`Symbol` 是关键字/运算符(固定集合),`Text` 是标识符/字符串,
/// `Int` 是数字字面量以及 INDENT/DEDENT 的宽度。
enum class ValueKind { None, Int, Text, Symbol };

struct Token {
  TokenKind kind = TokenKind::Eof;
  ValueKind vk = ValueKind::None;
  long long intValue = 0;
  std::string strValue;
  size_t line = 0;
  size_t col = 0;

  /// token 的类型名,`thesis tokens` 会打印它。
  const char *kindName() const;

  bool isNone() const { return vk == ValueKind::None; }
  const std::string &symbol() const { return strValue; }
  const std::string &text() const { return strValue; }

  bool isOp(const char *op) const { return kind == TokenKind::Op && strValue == op; }
  bool isKw(const char *kw) const { return kind == TokenKind::Kw && strValue == kw; }
  /// 这个 token 是否开启/关闭一个字面量。插值字符串的边界 token 自己
  /// 就是「一段词法状态」的标记,列诊断时要把它们讲成人话。
  bool isStrBoundary() const {
    return kind == TokenKind::StrStart || kind == TokenKind::StrMid || kind == TokenKind::StrEnd;
  }
};

bool isKeyword(const std::string &word);

/// 别的语言的习惯写法在本语言里的替代：`message` 与 `hint` 分别进诊断的两个字段。
/// 返回 `false` 表示这个 `word` 不是这类词。
struct KeywordAdvice {
  const char *message = nullptr;
  const char *hint = nullptr;
};
bool foreignKeywordAdvice(const std::string &word, KeywordAdvice &out);

/// 保留给后面阶段的关键字（ROADMAP §10 第 7 条）：现在不能当名字。
bool isReservedWord(const std::string &word);

/* ---------- 词表（specs/reserved-words.md 的机器可读镜像） ----------
 *
 * 5.1 的保留字表定稿要求文档与 `lexer.cpp` **逐词一致**。
 * `tests/reserved_words.cpp` 解析那份文档的表格，和下面三个集合做双向断言；
 * 所以这里是唯一一份可以被测试看见的词表，添加/删除词时两边一起改。
 *
 * 这三个函数只读，返回的向量在进程生命周期内不变；词法行为不受影响。
 */
enum class WordClass {
  None,             ///< 不是关键字，可以当普通标识符
  Keyword,          ///< 真关键字：`kKeywords`
  ForeignAdvice,    ///< 为报错保留的外来写法：`kForeignAdvice`
  ReservedForFuture ///< 为将来语法保留：`kReservedWords`
};

/// 真关键字（27 个，含 4.1 的 `extern` / `library` / `symbol`）。
const std::vector<std::string> &keywordWords();
/// 别的语言的习惯写法（14 个）：只在报错时出现，从不合法。
const std::vector<std::string> &foreignAdviceWords();
/// 为将来保留（5 个）：现在不能当名字。
const std::vector<std::string> &reservedWords();

/// 一个词属于哪一类。`isKeyword` = 这三类里的任意一类。
WordClass wordClassOf(const std::string &word);

/// 某个 token 类型的名字。语法报错时「这里应该是 X」的 X 来自**期望的**类型,
/// 不是读到的那个,所以需要一个不依赖 Token 实例的版本。
const char *tokenKindName(TokenKind kind);

/// 去掉三引号字符串的公共缩进:源代码里为了排版缩进的那部分不该进入 runtime。
/// 规则和 Python 的 `textwrap.dedent` 一致:按非空行的最小缩进一起削掉。
std::string dedent(const std::string &text);

/// 切分源码。`src` 提供文件名和逐行文本(用于画脱字符)。
std::vector<Token> tokenize(const std::string &source, const Source &src);

}  // namespace thesis
