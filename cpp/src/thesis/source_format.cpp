#include "thesis/source_format.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "thesis/parser.h"

namespace thesis {
namespace {

// Follow the lexer's ordinary-string boundaries, including quoted interpolation expressions.
size_t stringEnd(const std::string &s, size_t i) {
  ++i;
  while (i < s.size()) {
    if (s[i] == '\\') {
      i += std::min(size_t(2), s.size() - i);
    } else if (s[i] == '"') {
      return i + 1;
    } else if (s[i] == '{') {
      size_t depth = 1;
      ++i;
      while (i < s.size() && depth) {
        if (s[i] == '\\') {
          i += std::min(size_t(2), s.size() - i);
        } else if (s[i] == '"') {
          ++i;
          while (i < s.size() && s[i] != '"')
            i += s[i] == '\\' ? std::min(size_t(2), s.size() - i) : 1;
          if (i < s.size()) ++i;
        } else {
          if (s[i] == '{') ++depth;
          if (s[i] == '}') --depth;
          ++i;
        }
      }
    } else {
      ++i;
    }
  }
  return i;
}

/// 码点下标 → 字节下标（列按码点计，见 lexer.h）。非法字节当一个码点，不卡死。
size_t byteOffsetOfCodePoint(const std::string &s, size_t cpIndex) {
  size_t i = 0;
  for (size_t cp = 0; cp < cpIndex && i < s.size(); ++cp) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) i += 1;
    else if ((c >> 5) == 0x6) i += 2;
    else if ((c >> 4) == 0xE) i += 3;
    else if ((c >> 3) == 0x1E) i += 4;
    else i += 1;
  }
  return i;
}

}  // namespace

std::string formatSource(const std::string &source, const std::string &file) {
  // Validation only: never reconstruct source from the AST (which discards comments).
  const Program program = parse(source, file);
  // 写成 `->` 的分支箭头：格式化器把它们统一成 `→`。函数签名与 `Fn<…>` 的
  // `->` 不在里面——那些是返回类型箭头，本来就该保留。
  std::map<size_t, std::vector<size_t>> branchArrowCols;
  for (const ArrowMark &mark : program.branchArrows) branchArrowCols[mark.line].push_back(mark.col);
  const Source src(file, splitLines(source));
  const auto tokens = tokenize(source, src);

  // Mark exact byte ranges so CRLF, whitespace and delimiters inside literals survive.
  std::vector<bool> protectedByte(source.size(), false);
  for (size_t i = 0; i < source.size();) {
    size_t end = i;
    if (source[i] == '#') {
      end = source.find('\n', i);
      if (end == std::string::npos) end = source.size();
    } else if (source.compare(i, 3, "\"\"\"") == 0) {
      end = source.find("\"\"\"", i + 3);
      end = end == std::string::npos ? source.size() : end + 3;
    } else if (source[i] == '"') {
      end = stringEnd(source, i);
    }
    if (end == i) {
      ++i;
    } else {
      std::fill(protectedByte.begin() + i, protectedByte.begin() + end, true);
      i = end;
    }
  }

  std::string out;
  out.reserve(source.size());
  std::vector<size_t> widths{0};
  size_t token = 0, line = 1, start = 0;
  while (start < source.size()) {
    const size_t nl = source.find('\n', start);
    const size_t end = nl == std::string::npos ? source.size() : nl;
    size_t contentEnd = end;
    if (contentEnd > start && source[contentEnd - 1] == '\r') --contentEnd;
    const size_t lineStart = start;
    size_t first = start;
    while (first < contentEnd && source[first] == ' ') ++first;

    // Structural tokens are authoritative; continuation indentation never opens blocks.
    while (token < tokens.size() && tokens[token].line <= line) {
      const auto &t = tokens[token++];
      if (t.kind == TokenKind::Indent) widths.push_back(static_cast<size_t>(t.intValue));
      if (t.kind == TokenKind::Dedent && widths.size() > 1) widths.pop_back();
      if (t.line == line && t.kind != TokenKind::Indent && t.kind != TokenKind::Dedent &&
          t.kind != TokenKind::Newline && t.kind != TokenKind::Eof) break;
    }
    if (!protectedByte[start] && first < contentEnd) {
      const size_t width = first - start;
      const auto level = std::lower_bound(widths.begin(), widths.end(), width);
      // ponytail: continuation/comment indentation rounds to a level; wrapping needs a CST.
      const size_t depth = static_cast<size_t>(level - widths.begin());
      out.append(depth * 2, ' ');
      start = first;
    }
    size_t trimmed = contentEnd;
    while (trimmed > start && (source[trimmed - 1] == ' ' || source[trimmed - 1] == '\t') &&
           !protectedByte[trimmed - 1]) --trimmed;
    // 分支箭头的列的基准是**行首**，所以先拼整行再按需只取 [start, trimmed)。
    std::string piece = source.substr(lineStart, trimmed - lineStart);
    const auto arrows = branchArrowCols.find(line);
    if (arrows != branchArrowCols.end()) {
      std::vector<size_t> cols = arrows->second;
      std::sort(cols.begin(), cols.end(), [](size_t a, size_t b) { return a > b; });
      for (size_t col : cols) {
        const size_t byte = byteOffsetOfCodePoint(piece, col - 1);
        if (byte + 2 <= piece.size() && piece.compare(byte, 2, "->") == 0)
          piece.replace(byte, 2, "\xE2\x86\x92");  // U+2192
      }
    }
    out += piece.substr(start - lineStart);
    if (end > contentEnd) out.push_back('\r');
    out.push_back('\n');
    if (nl == std::string::npos) break;
    start = nl + 1;
    ++line;
  }
  if (out.empty()) out = "\n";
  parse(out, file);
  return out;
}

}  // namespace thesis
