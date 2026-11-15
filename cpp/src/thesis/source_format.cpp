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


// 连续的分支行把 `→` 对齐成一列（ROADMAP 3.4）。
//
// 为什么在**排好缩进的文本**上再做一遍：对齐要跨行看（一组的宽度由最长的那个
// 条件决定），而主体循环是逐行流式的。所以两遍：先定缩进，再对齐。
//
// 边界：只在箭头**不在字符串和注释里**的时候动手 —— 箭头由 `branchArrows`
// 的位置给出（那是词法层认出来的分支箭头），本函数则自己再扫一遍行内的引号与
// `#`，凡是落在里面的箭头一律跳过。`intent` 与字符串内容一个字节都不动。
std::vector<std::string> alignBranchArrows(const std::vector<std::string> &lines) {
  auto isBranch = [](const std::string &line, size_t from) {
    const std::string body = line.substr(from);
    return body.rfind("when ", 0) == 0 || body.rfind("otherwise", 0) == 0;
  };
  auto arrowAt = [](const std::string &line, size_t from) -> size_t {
    for (size_t i = from; i + 2 < line.size();) {
      if (line[i] == '#') return std::string::npos;
      if (line[i] == '"') { i = stringEnd(line, i); continue; }
      if (line.compare(i, 3, "\xE2\x86\x92") == 0) return i;
      ++i;
    }
    return std::string::npos;
  };
  auto columns = [](const std::string &line, size_t bytes) {
    size_t cp = 0;
    for (size_t i = 0; i < bytes;) {
      const unsigned char c = static_cast<unsigned char>(line[i]);
      if (c < 0x80) i += 1;
      else if ((c >> 5) == 0x6) i += 2;
      else if ((c >> 4) == 0xE) i += 3;
      else if ((c >> 3) == 0x1E) i += 4;
      else i += 1;
      ++cp;
    }
    return cp;
  };
  std::vector<std::string> out = lines;
  size_t i = 0;
  while (i < out.size()) {
    size_t indent = 0;
    while (indent < out[i].size() && out[i][indent] == ' ') ++indent;
    const size_t arrow = arrowAt(out[i], indent);
    if (!isBranch(out[i], indent) || arrow == std::string::npos) { ++i; continue; }
    size_t end = i;
    size_t widest = columns(out[i], arrow);
    std::vector<size_t> members{i}, arrows{arrow};
    while (end + 1 < out.size()) {
      size_t nextIndent = 0;
      while (nextIndent < out[end + 1].size() && out[end + 1][nextIndent] == ' ') ++nextIndent;
      if (nextIndent != indent) break;
      const size_t nextArrow = arrowAt(out[end + 1], nextIndent);
      if (!isBranch(out[end + 1], nextIndent) || nextArrow == std::string::npos) break;
      ++end;
      members.push_back(end);
      arrows.push_back(nextArrow);
      widest = std::max(widest, columns(out[end], nextArrow));
    }
    if (end > i) {
      for (size_t k = 0; k < members.size(); ++k) {
        const size_t own = columns(out[members[k]], arrows[k]);
        if (own < widest) out[members[k]].insert(arrows[k], std::string(widest - own, ' '));
      }
    }
    i = end + 1;
  }
  return out;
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
  // 第二遍：把连续分支行的 `→` 对齐成一列。行尾的 `\r` 留在行内，对齐只看内容。
  {
    std::vector<std::string> lines;
    size_t at = 0;
    while (at < out.size()) {
      const size_t nl = out.find('\n', at);
      const size_t stop = nl == std::string::npos ? out.size() : nl;
      lines.push_back(out.substr(at, stop - at));
      at = stop + 1;
    }
    const auto aligned = alignBranchArrows(lines);
    std::string joined;
    joined.reserve(out.size());
    for (const std::string &line : aligned) joined += line + "\n";
    out = joined;
  }
  parse(out, file);
  return out;
}

}  // namespace thesis
