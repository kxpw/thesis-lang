#include "thesis/lexer.h"

#include <cerrno>
#include <cstdlib>
#include <utility>

#include "thesis/utf8.h"

namespace thesis {

namespace {

  // `in` 只在 `for 名字 in …` 里有意义,但它必须是关键字:否则 `for i in n`
  // 会被读成三个名字,报成「应该是换行」,读者看不出是循环写错了。
  const char *const kKeywords[] = {"fn",     "intent", "example", "when",   "otherwise",
                                   "enum",   "true",   "false",   "and",    "or",
                                   "let",    "const",  "match",   "not",    "import",
                                   "as",     "while",  "for",     "in",     "break",
                                   "continue", "pub", "trait", "impl",   "extern",
                                   "library", "symbol", "derive",
                                   // 2026-12-01：`namespace` 从「外来写法」升格
                                   // （specs/namespace-design.md）。
                                   "namespace",
                                   // 6.1：`spawn` 从保留词升格。设计稿
                                   // （specs/concurrency-syntax-design.md 规则一）
                                   // 定的是「`spawn 调用` 是表达式」，所以它在文法里
                                   // 有真角色，不能继续只是占名。
                                   "spawn"};

  // 别的语言的习惯写法。它们在 thesis 里没有语法，但**必须是关键字**：
  // 被当成普通名字时，读者得到的只是「没有定义的名字」，而不是那句能照着改的话。
  // 每一条配一句替读者写出本语言等价的提示（ROADMAP-DETAIL §1.10 那张表）。
  struct KeywordAdviceRow {
    const char *word;
    const char *message;
    const char *hint;
  };
  const KeywordAdviceRow kForeignAdvice[] = {
      {"if", "thesis 没有 if：从几个结果里挑一个，写 `when 条件 → 结果`，最后一行 `otherwise → …`",
       "把 if / else 改写成 when / otherwise 分支表"},
      {"else", "thesis 没有 if：从几个结果里挑一个，写 `when 条件 → 结果`，最后一行 `otherwise → …`",
       "把 if / else 改写成 when / otherwise 分支表"},
      {"return", "thesis 没有 return：函数的结果是命中的那条分支的值",
       "把要返回的值写在那条分支的 → 后面"},
      {"null", "thesis 没有空值：可能没有的值用 `Option<T>`，写 `None`",
       "用 Some(值) / None 表示有值与无值"},
      {"nil", "thesis 没有空值：可能没有的值用 `Option<T>`，写 `None`",
       "用 Some(值) / None 表示有值与无值"},
      {"try", "thesis 没有异常：失败是 `Result<T, E>`，在 `match` 里处理",
       "把可能失败的结果写成 Result，用 match 拆开"},
      {"catch", "thesis 没有异常：失败是 `Result<T, E>`，在 `match` 里处理",
       "把可能失败的结果写成 Result，用 match 拆开"},
      {"throw", "thesis 没有异常：失败是 `Result<T, E>`，在 `match` 里处理",
       "把可能失败的结果写成 Result，用 match 拆开"},
      {"var", "thesis 没有 var：`let` 建立的名字本来就可以赋值",
       "可变的用 let，不变的用 const"},
      {"mut", "thesis 没有 mut：`let` 建立的名字本来就可以赋值",
       "可变的用 let，不变的用 const"},
      {"class", "thesis 没有 class：数据用 `enum` 声明，只有一个变体时可以直接取字段",
       "用单变体 enum 当记录"},
      {"struct", "thesis 没有 struct：数据用 `enum` 声明，只有一个变体时可以直接取字段",
       "用单变体 enum 当记录"},
      {"async", "thesis 的函数不分同步和异步", "直接调用函数；并发在路线图里"},
      {"await", "thesis 的函数不分同步和异步", "直接调用函数；并发在路线图里"},
  };

  // 保留给后面阶段的关键字（ROADMAP §10 第 7 条）。先占住名字，
  // 将来加语法时就不会和用户已经写下的名字冲突。
  // `extern` 已在 4.1 落地成真关键字（调 C 库），`derive` 在 6.4 落地成
  // 真关键字（编译器内建的固定派生），`spawn` 在 6.1 落地（结构化并发）。
  const char *const kReservedWords[] = {"select", "type", "where"};

/// 顺序重要:长的放前面("=>" 要在 "=" 之前,"->" 要在 "-" 之前)。
/// 每一项同时备好码点形式,匹配时按码点比。
struct Punct {
  const char *text;
  size_t width;  // 码点个数
  uint32_t cps[3];
};

const Punct kPunct[] = {
    {"?", 1, {'?', 0}},
    {"→", 1, {0x2192, 0}}, {"=>", 2, {'=', '>', 0}}, {"->", 2, {'-', '>', 0}},
    {"==", 2, {'=', '=', 0}}, {"!=", 2, {'!', '=', 0}}, {"<=", 2, {'<', '=', 0}},
    {">=", 2, {'>', '=', 0}}, {"..", 2, {'.', '.', 0}}, {"+", 1, {'+', 0}},
    {"-", 1, {'-', 0}},      {"*", 1, {'*', 0}},      {"/", 1, {'/', 0}},
    {"%", 1, {'%', 0}},      {"<", 1, {'<', 0}},      {">", 1, {'>', 0}},
    {"=", 1, {'=', 0}},      {"(", 1, {'(', 0}},      {")", 1, {')', 0}},
    {"[", 1, {'[', 0}},      {"]", 1, {']', 0}},      {",", 1, {',', 0}},
    {":", 1, {':', 0}},      {".", 1, {'.', 0}},      {"|", 1, {'|', 0}},
};

bool isDigit(uint32_t cp) { return cp >= '0' && cp <= '9'; }
bool isIdentStart(uint32_t cp) { return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || cp == '_'; }
bool isIdentContinue(uint32_t cp) { return isIdentStart(cp) || isDigit(cp); }

}  // namespace

const char *tokenKindName(TokenKind kind) {
  switch (kind) {
    case TokenKind::Kw: return "KW";
    case TokenKind::Ident: return "IDENT";
    case TokenKind::Number: return "NUMBER";
    case TokenKind::Float: return "FLOAT";
    case TokenKind::Str: return "STRING";
    case TokenKind::Op: return "OP";
    case TokenKind::Newline: return "NEWLINE";
    case TokenKind::Indent: return "INDENT";
    case TokenKind::Dedent: return "DEDENT";
    case TokenKind::Eof: return "EOF";
    case TokenKind::StrStart: return "STR_START";
    case TokenKind::StrMid: return "STR_MID";
    case TokenKind::StrEnd: return "STR_END";
  }
  return "EOF";
}

const char *Token::kindName() const { return tokenKindName(kind); }

const std::vector<std::string> &keywordWords() {
  static const std::vector<std::string> words = [] {
    std::vector<std::string> out;
    for (const char *k : kKeywords) out.emplace_back(k);
    return out;
  }();
  return words;
}

const std::vector<std::string> &foreignAdviceWords() {
  static const std::vector<std::string> words = [] {
    std::vector<std::string> out;
    for (const auto &row : kForeignAdvice) out.emplace_back(row.word);
    return out;
  }();
  return words;
}

const std::vector<std::string> &reservedWords() {
  static const std::vector<std::string> words = [] {
    std::vector<std::string> out;
    for (const char *k : kReservedWords) out.emplace_back(k);
    return out;
  }();
  return words;
}

WordClass wordClassOf(const std::string &word) {
  for (const char *k : kKeywords) {
    if (word == k) return WordClass::Keyword;
  }
  for (const auto &row : kForeignAdvice) {
    if (word == row.word) return WordClass::ForeignAdvice;
  }
  for (const char *k : kReservedWords) {
    if (word == k) return WordClass::ReservedForFuture;
  }
  return WordClass::None;
}

bool isKeyword(const std::string &word) { return wordClassOf(word) != WordClass::None; }

bool foreignKeywordAdvice(const std::string &word, KeywordAdvice &out) {
  for (const auto &row : kForeignAdvice) {
    if (word == row.word) {
      out.message = row.message;
      out.hint = row.hint;
      return true;
    }
  }
  return false;
}

bool isReservedWord(const std::string &word) {
  return wordClassOf(word) == WordClass::ReservedForFuture;
}

std::string dedent(const std::string &text) {
  // 去掉开头的一个 "\n" 和结尾的 "\n + 若干空格"
  std::string body = text;
  if (!body.empty() && body[0] == '\n') body.erase(body.begin());
  if (!body.empty() && body.back() == ' ') {
    size_t i = body.size();
    while (i > 0 && body[i - 1] == ' ') --i;
    if (i > 0 && body[i - 1] == '\n') body.erase(i - 1);
  }

  size_t cut = static_cast<size_t>(-1);
  size_t row = 0;
  while (row <= body.size()) {
    size_t nl = body.find('\n', row);
    size_t end = nl == std::string::npos ? body.size() : nl;
    std::string line = body.substr(row, end - row);
    // 只由空格组成(或空)的行不参与最小缩进的计算。
    bool blank = true;
    for (char ch : line) {
      if (ch != ' ' && ch != '\t' && ch != '\r') {
        blank = false;
        break;
      }
    }
    if (!blank) {
      size_t width = 0;
      while (width < line.size() && line[width] == ' ') ++width;
      cut = cut == static_cast<size_t>(-1) ? width : std::min(cut, width);
    }
    if (nl == std::string::npos) break;
    row = nl + 1;
  }
  if (cut == static_cast<size_t>(-1)) cut = 0;

  std::string out;
  size_t row2 = 0;
  while (true) {
    size_t nl = body.find('\n', row2);
    size_t end = nl == std::string::npos ? body.size() : nl;
    // 按码点跳过 cut 个前导空格:空格是单字节,直接按字节切等价。
    out += body.substr(row2 + std::min(cut, end - row2), end - row2 - std::min(cut, end - row2));
    if (nl == std::string::npos) break;
    out += '\n';
    row2 = nl + 1;
  }
  return out;
}

std::vector<Token> tokenize(const std::string &source, const Source &src) {
  const Chars chars = decode(source);
  const size_t len = chars.size();

  std::vector<Token> tokens;
  std::vector<size_t> indents{0};
  /// 未闭合的括号深度。>0 时换行被吞掉:那是「跨行表达式」。
  /// 三种括号一起算,因为 `[a, (b` 这种混着开的情况没有单独规则 ——
  /// 哪一种先合上都对,只要总数回到 0。
  size_t depth = 0;

  size_t i = 0;
  size_t line = 1;
  size_t lineStart = 0;
  bool atLineStart = true;

  auto push = [&](TokenKind kind, ValueKind vk, size_t at) -> Token & {
    Token t;
    t.kind = kind;
    t.vk = vk;
    t.line = line;
    t.col = at + 1 - lineStart;
    tokens.push_back(std::move(t));
    return tokens.back();
  };

  auto startsWith = [&](const Punct &p) {
    for (size_t k = 0; k < p.width; ++k) {
      if (i + k >= len || chars[i + k] != p.cps[k]) return false;
    }
    return true;
  };

  /// 读一串字符串字面量的内容,直到 `terminator`。调用方已经吃掉了开头的引号。
  /// `escapes` 打开时处理 `\\n` 这类转义,并保留 `\\{` 作为「一个字面的左花括号」。
  /// 返回值之外还会推进 `i` / `line` / `lineStart`,因为三引号能跨行。
  auto readEscaped = [&](Chars &raw, bool escapes, bool stopAtQuote) {
    while (i < len) {
      if (stopAtQuote && chars[i] == '"') return;
      if (chars[i] == '\\' && escapes) {
        if (i + 1 < len) {
          switch (chars[i + 1]) {
            case 'n': raw.push_back('\n'); break;
            // `\r` 是 6.2 加的：HTTP/1.1 的每一行都以 CRLF 结尾，而原样写一个
            // CR 字节会让源码的行尾变得不可读。只在字符串字面量里生效。
            case 'r': raw.push_back('\r'); break;
            case 't': raw.push_back('\t'); break;
            case '"': raw.push_back('"'); break;
            case '\\': raw.push_back('\\'); break;
            // `\{` 是一个字面的左花括号 —— 没有它就没法在插值字符串里写 `{`。
            // 这里把它还原成 `{`,「这是字面量」这件事由调用方自己记:
            // 转义进来的是数据,不是要再扫一遍的语法。
            case '{': raw.push_back('{'); break;
            case '}': raw.push_back('}'); break;
            default: raw.push_back(chars[i + 1]);
          }
        }
        // 末尾孤立的反斜杠:JS 会把 `undefined` 拼进字符串,那是它的 bug。
        // 这里选择吞掉反斜杠(更安全,且不影响任何合法程序)。
        i += 2;
        continue;
      }
      if (chars[i] == '\n') {
        fail(DiagCode::MultilineString, "字符串不能跨行", "要写多行，用 \"\"\" 三引号", src,
             line, i - lineStart + 1);
      }
      raw.push_back(chars[i]);
      ++i;
    }
  };

  while (i < len) {
    /* ---------- 行首:处理缩进 ---------- */
    if (atLineStart) {
      size_t width = 0;
      while (i < len && chars[i] == ' ') {
        ++width;
        ++i;
      }

      if (i < len && chars[i] == '\t') {
        fail(DiagCode::TabIndent, "不能用制表符缩进", "把 tab 换成两个空格", src, line,
             i - lineStart + 1);
      }

      bool blank = i >= len || chars[i] == '\n' || chars[i] == '\r' || chars[i] == '#';
      if (blank) {
        while (i < len && chars[i] != '\n') ++i;
        if (i < len) {
          ++i;
          ++line;
          lineStart = i;
        }
        continue;
      }

      // 括号没关上:这是一个续行的物理行。缩进在这里**不产生块**,
      // 否则一个缩进的续行会和上一行构成「开新块」,和 Python 的行为一致
      // (Python 在括号里的续行同样不判缩进)。
      if (depth > 0) {
        atLineStart = false;
        continue;
      }

      size_t cur = indents.back();
      if (width > cur) {
        indents.push_back(width);
        push(TokenKind::Indent, ValueKind::Int, i).intValue = static_cast<long long>(width);
      } else if (width < cur) {
        while (indents.size() > 1 && indents.back() > width) {
          indents.pop_back();
          push(TokenKind::Dedent, ValueKind::Int, i).intValue = static_cast<long long>(width);
        }
        if (indents.back() != width) {
          fail(DiagCode::DedentMismatch, "缩进对不上", "这一行比上一层浅，但又和任何一层都不等宽",
               src, line, i - lineStart + 1);
        }
      }
      atLineStart = false;
      continue;
    }

    const uint32_t ch = chars[i];

    /* ---------- 空白与换行 ---------- */
    if (ch == '\n') {
      ++i;
      ++line;
      lineStart = i;
      // 括号没关:吞掉换行,下一条物理行是同一个逻辑行的一部分。
      // 插值里的换行不会走到这里:插值内容是在递归调用里单独切的,
      // 而那个调用有自己的 `depth`。
      if (depth == 0) {
        push(TokenKind::Newline, ValueKind::None, i - 1);
      }
      atLineStart = true;
      continue;
    }
    if (ch == '\r') {
      ++i;
      continue;
    }
    if (ch == ' ' || ch == '\t') {
      ++i;
      continue;
    }
    if (ch == '#') {
      while (i < len && chars[i] != '\n') ++i;
      continue;
    }

    /* ---------- 三引号字符串(不认插值:它是给 intent 用的原文块) ---------- */
    if (i + 2 < len && chars[i] == '"' && chars[i + 1] == '"' && chars[i + 2] == '"') {
      const size_t startLine = line;
      const size_t startCol = i + 1 - lineStart;
      i += 3;
      Chars raw;
      while (i < len && !(chars[i] == '"' && i + 1 < len && chars[i + 1] == '"' &&
                          i + 2 < len && chars[i + 2] == '"')) {
        if (chars[i] == '\n') {
          raw.push_back('\n');
          ++i;
          ++line;
          lineStart = i;
        } else {
          raw.push_back(chars[i]);
          ++i;
        }
      }
      if (i >= len) {
        fail(DiagCode::UnterminatedTriple, "三引号字符串没有结束", "缺少收尾的 \"\"\"", src, line,
             i - lineStart + 1);
      }
      i += 3;
      Token t;
      t.kind = TokenKind::Str;
      t.vk = ValueKind::Text;
      t.strValue = dedent(slice(raw));
      t.line = startLine;
      t.col = startCol;
      tokens.push_back(std::move(t));
      continue;
    }

    /* ---------- 普通字符串(认插值) ----------
     *
     * 一个字符串切成一串 token:
     *
     *   无插值:  `"abc"`        → STR("abc")
     *   有插值:  `"a{x}b"`      → STR_START("a") IDENT(x) STR_MID("b") STR_END
     *   头尾空:  `"{x}"`        → STR_START("") IDENT(x) STR_END
     *
     * 为什么空段也要发 STR_START / STR_END,不干脆塌成「只有表达式」:
     * 因为那会让「一个字符串」和「一个表达式」在语法上长得一模一样,
     * 而它们的类型检查不同 —— `"{x}"` 要求 x 能转成文本,`(x)` 不要求。
     */
    if (ch == '"') {
      const size_t start = i;
      const size_t litLine = line;
      const size_t litCol = start + 1 - lineStart;

      // 先把整个字面量扫一遍,切成「文本段 / 表达式段」。
      // 文本段存**原始源码区间**,表达式段存 `{` 之后到 `}` 之前的区间;
      // 两者的解码都推迟到下面统一做,这样转义规则只有一份。
      struct Piece {
        bool isExpr = false;
        size_t from = 0;
        size_t to = 0;
      };
      std::vector<Piece> pieces;
      bool anyExpr = false;

      size_t j = start + 1;
      size_t segFrom = j;
      auto pushText = [&](size_t to) {
        // 空文本段只在**第一个**位置有意义(`"a{x}"` 的尾巴是空的,不并发),
        // 但为了形状统一,这里一律发出来,由下面决定要不要省。
        Piece p;
        p.from = segFrom;
        p.to = to;
        pieces.push_back(p);
      };
      while (j < len) {
        const uint32_t c = chars[j];
        if (c == '"') break;
        if (c == '\\') {
          j += (j + 1 < len) ? 2 : 1;  // 转义整体跳过:`\{` 不是插值起点
          continue;
        }
        if (c == '\n') {
          fail(DiagCode::MultilineString, "字符串不能跨行", "要写多行，用 \"\"\" 三引号", src, line,
               j - lineStart + 1);
        }
        if (c != '{') {
          ++j;
          continue;
        }
        // 到了插值点:先把前面的文本收掉,再找配对的 `}`。
        pushText(j);
        size_t k = j + 1;
        size_t nest = 1;
        while (k < len) {
          const uint32_t d = chars[k];
          if (d == '\\') {
            k += (k + 1 < len) ? 2 : 1;
            continue;
          }
          if (d == '"') {
            // 内嵌字符串:整个跳过,它的 `}` 不算数。
            ++k;
            while (k < len && chars[k] != '"') k += (chars[k] == '\\') ? 2 : 1;
            if (k < len) ++k;
            continue;
          }
          if (d == '{') ++nest;
          if (d == '}') {
            if (--nest == 0) break;
          }
          if (d == '\n') {
            fail(DiagCode::MultilineString, "插值里也不能跨行", "跨行请用括号，或者先用 let 算好",
                 src, line, k - lineStart + 1);
          }
          ++k;
        }
        if (k >= len) {
          fail(DiagCode::UnterminatedInterp, "插值没有结束", "`{` 开了头就要有一个 `}`", src,
               line, j - lineStart + 1);
        }
        Piece e;
        e.isExpr = true;
        e.from = j + 1;
        e.to = k;
        pieces.push_back(e);
        anyExpr = true;
        j = k + 1;
        segFrom = j;
      }
      if (j >= len) {
        fail(DiagCode::UnterminatedString, "字符串没有结束", "缺少收尾的 \"", src, line,
             j - lineStart + 1);
      }
      pushText(j);  // 最后一段(可能是空的)
      i = j + 1;

      if (!anyExpr) {
        // 没有插值:退化成老样子,一个 STR token —— 后面的 token 流和以前一模一样。
        Chars raw;
        const size_t saveI = i;
        i = start + 1;
        readEscaped(raw, /*escapes=*/true, /*stopAtQuote=*/true);
        i = saveI;
        Token &t = push(TokenKind::Str, ValueKind::Text, start);
        t.strValue = slice(raw);
        continue;
      }

      // 找一个文本区间的源码解码(`\n` / `\{` 等)。剪掉两侧的一个引号位置,
      // 因为 `segFrom`/`to` 指的是引号内侧的码点。
      auto textOf = [&](size_t from, size_t to) {
        Chars raw;
        size_t q = from;
        while (q < to) {
          if (chars[q] == '\\' && q + 1 < to) {
            switch (chars[q + 1]) {
              case 'n': raw.push_back('\n'); break;
              case 'r': raw.push_back('\r'); break;
              case 't': raw.push_back('\t'); break;
              case '"': raw.push_back('"'); break;
              case '\\': raw.push_back('\\'); break;
              case '{': raw.push_back('{'); break;
              case '}': raw.push_back('}'); break;
              default: raw.push_back(chars[q + 1]);
            }
            q += 2;
            continue;
          }
          raw.push_back(chars[q]);
          ++q;
        }
        return slice(raw);
      };

      // 发 STR_START + 第一段文本。
      {
        Token t;
        t.kind = TokenKind::StrStart;
        t.vk = ValueKind::Text;
        t.strValue = textOf(pieces[0].from, pieces[0].to);
        t.line = litLine;
        t.col = litCol;
        tokens.push_back(std::move(t));
      }

      // `pieces` 的形状是「文本、表达式、文本、表达式、…、文本」:
      // 第一段和最后一段一定是文本,中间严格交替。所以表达式段总是在
      // 奇数下标,而紧跟它的那一段文本在下标 p+1。
      //
      // 分隔 token 的**文本来自下一段文本**,不是表达式段自己 ——
      // 用错的话 `"hello, {name}!"` 会变成 `STR_MID("name")`,
      // 于是 `!` 不见了,而 `name` 变成了字面文本。
      for (size_t p = 1; p < pieces.size(); ++p) {
        const Piece &piece = pieces[p];
        if (piece.isExpr) {
          // 表达式段:**递归跑一遍词法**。表达式里什么都可能出现
          // (嵌套字符串、调用、闭包),重写一套只会和主词法器分叉。
          std::string sub;
          sub.reserve(piece.to - piece.from);
          for (size_t q = piece.from; q < piece.to; ++q) sub += encode(chars[q]);
          Source subSrc(src.file, std::vector<std::string>{sub});
          std::vector<Token> inner = tokenize(sub, subSrc);
          for (Token &tk : inner) {
            if (tk.kind == TokenKind::Eof || tk.kind == TokenKind::Newline) continue;
            // 位置改回外层:行是字面量那一行,列从 `{` 之后算起。
            tk.line = litLine;
            tk.col = litCol + 1 + (piece.from - start - 1);
            tokens.push_back(std::move(tk));
          }
          continue;
        }
        // 文本段:它跟在某个表达式后面,所以要么是 STR_MID,要么(最后一段)STR_END。
        Token t;
        t.kind = (p + 1 == pieces.size()) ? TokenKind::StrEnd : TokenKind::StrMid;
        t.vk = ValueKind::Text;
        t.strValue = textOf(piece.from, piece.to);
        t.line = litLine;
        t.col = litCol;
        tokens.push_back(std::move(t));
      }
      continue;
    }

    /* ---------- 数字 ---------- */
    if (ch == '.' && i + 1 < len && isDigit(chars[i + 1]))
      fail(DiagCode::TokenExpected, "浮点字面量的小数点前需要数字", "例如 0.5；.5 不是浮点字面量", src, line, i + 1 - lineStart);
    if (isDigit(ch)) {
      const size_t start = i;
      while (i < len && isDigit(chars[i])) ++i;
      if (i + 1 < len && chars[i] == '.' && isDigit(chars[i + 1])) {
        ++i;
        while (i < len && isDigit(chars[i])) ++i;
        if (i < len && (chars[i] == 'e' || chars[i] == 'E')) {
          ++i;
          if (i < len && (chars[i] == '+' || chars[i] == '-')) ++i;
          if (i == len || !isDigit(chars[i]))
            fail(DiagCode::TokenExpected, "浮点指数后面需要数字", "例如 1.0e3 或 1.5e-2", src, line, start + 1 - lineStart);
          while (i < len && isDigit(chars[i])) ++i;
        }
        if (i < len && isIdentStart(chars[i]))
          fail(DiagCode::TokenExpected, "浮点字面量有非法后缀", "浮点数与后面的名字之间需要分隔", src, line, start + 1 - lineStart);
        push(TokenKind::Float, ValueKind::Text, start).strValue = slice(chars, start, i);
        continue;
      }
      const std::string digits = slice(chars, start, i);
      errno = 0;
      char *endp = nullptr;
      const long long value = std::strtoll(digits.c_str(), &endp, 10);
      if (errno == ERANGE || endp != digits.c_str() + digits.size()) {
        throw ThesisError("整数 " + digits + " 超出范围（Int 是 64 位有符号整数）")
            .withCode(DiagCode::IntOutOfRange)
            .withFile(src.file)
            .at(line, start + 1 - lineStart)
            .withHint("thesis 的 Int 范围是 -9223372036854775808 到 9223372036854775807")
            .withSourceLine(src.lineText(line));
      }
      push(TokenKind::Number, ValueKind::Int, start).intValue = value;
      continue;
    }

    /* ---------- 标识符与关键字 ---------- */
    if (isIdentStart(ch)) {
      const size_t start = i;
      while (i < len && isIdentContinue(chars[i])) ++i;
      const std::string word = slice(chars, start, i);
      if (isKeyword(word)) {
        Token &t = push(TokenKind::Kw, ValueKind::Symbol, start);
        t.strValue = word;
      } else {
        Token &t = push(TokenKind::Ident, ValueKind::Text, start);
        t.strValue = word;
      }
      continue;
    }

    /* ---------- 运算符与标点 ---------- */
    bool matched = false;
    for (const Punct &p : kPunct) {
      if (startsWith(p)) {
        const size_t start = i;
        i += p.width;
        // 括号深度:跨行表达式全靠这一对计数。
        // 插值里的括号不用管 —— 插值内容是**递归调用** tokenize 处理的,
        // 那一次调用有自己的 depth。
        if (p.text[0] == '(' || p.text[0] == '[') ++depth;
        else if ((p.text[0] == ')' || p.text[0] == ']') && depth > 0) --depth;
        Token &t = push(TokenKind::Op, ValueKind::Symbol, start);
        t.strValue = p.text;
        matched = true;
        break;
      }
    }
    if (matched) continue;

    fail(DiagCode::UnknownChar, std::string("看不懂的字符 ") + debugQuote(encode(ch)), "", src,
         line, i - lineStart + 1);
  }

  /* ---------- 收尾 ---------- */
  if (!tokens.empty() && depth > 0) {
    // 括号没关:文件结束时还开着。不说的话,报错会落在 EOF 上,
    // 而读者要在几十行之前去找那个 `(`。
    fail(DiagCode::UnclosedParen, "括号没有关上", "一行里开了几个括号就要关几个", src, line,
         i - lineStart + 1);
  }
  if (tokens.empty() || tokens.back().kind != TokenKind::Newline) {
    push(TokenKind::Newline, ValueKind::None, i);
  }
  while (indents.size() > 1) {
    indents.pop_back();
    push(TokenKind::Dedent, ValueKind::None, i);
  }
  push(TokenKind::Eof, ValueKind::None, i);

  return tokens;
}

}  // namespace thesis
