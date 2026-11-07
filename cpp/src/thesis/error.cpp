#include "thesis/error.h"

#include <algorithm>
#include <string>

#include "thesis/format.h"

namespace thesis {

namespace {

/// Diagnostic paths use snapshot-stable separators on every host.
std::string diagnosticFile(const std::string &file) {
  std::string out = file;
  std::replace(out.begin(), out.end(), '\\', '/');
  return out;
}

/// 位置字段的 JSON 写法:0 是「不知道位置」,所以是 null 而不是 0。
std::string num(size_t v) { return v == 0 ? std::string("null") : std::to_string(v); }

std::string field(const char *key, const std::string &value) {
  return std::string("\"") + key + "\":" + value;
}

std::string strField(const char *key, const std::string &value) {
  return field(key, jsonQuote(value));
}

}  // namespace

ThesisError::ThesisError(std::string m)
    : std::runtime_error(m), message(std::move(m)) {}

std::string ThesisError::format() const {
  std::string out;

  if (line > 0) {
    out += diagnosticFile(file) + ":" + std::to_string(line);
    if (col > 0) out += ":" + std::to_string(col);
  } else {
    out += diagnosticFile(file);
  }
  out += ": " + message + "\n";

  if (!source_line.empty()) {
    out += "  ";
    for (char ch : source_line) {
      if (ch == '\t') out += "  ";
      else out += ch;
    }
    out += "\n";
    if (col > 0) {
      out += "  ";
      out += std::string(col - 1, ' ');
      out += "^\n";
    }
  }
  if (!hint.empty()) out += "  hint: " + hint + "\n";

  // 调用方按行打印,末尾换行由调用方决定。
  if (!out.empty() && out.back() == '\n') out.pop_back();
  return out;
}

std::string ThesisError::formatShort() const {
  std::string out;
  if (line > 0) {
    out += diagnosticFile(file) + ":" + std::to_string(line);
    if (col > 0) out += ":" + std::to_string(col);
  } else {
    out += diagnosticFile(file);
  }
  out += ": error";
  // 没有码 = 这不是语言的一部分,那就没什么可引用的;空括号是噪音。
  if (code != DiagCode::None) out += "[" + std::string(codeId(code)) + "]";
  out += ": " + message;
  return out;
}

std::string ThesisError::formatJson() const {
  // 字段顺序写死:快照要能逐字节比对,工具也要能靠固定形状解析。
  std::string out = "{";
  out += strField("level", "error") + ",";
  out += field("code", code == DiagCode::None ? "null" : jsonQuote(codeId(code))) + ",";
  out += strField("message", message) + ",";
  out += strField("file", diagnosticFile(file)) + ",";
  out += field("line", num(line)) + ",";
  out += field("col", num(col)) + ",";
  out += field("hint", hint.empty() ? "null" : jsonQuote(hint)) + ",";
  out += strField("rendered", format());
  out += "}";
  return out;
}

std::vector<std::string> splitLines(const std::string &text) {
  std::vector<std::string> lines;
  size_t row = 0;
  while (true) {
    size_t nl = text.find('\n', row);
    if (nl == std::string::npos) {
      lines.push_back(text.substr(row));
      return lines;
    }
    lines.push_back(text.substr(row, nl - row));
    row = nl + 1;
  }
}

[[noreturn]] void fail(DiagCode code, const std::string &message, const std::string &hint,
                       const Source &src, size_t line, size_t col) {
  throw ThesisError(message).withCode(code).withHint(hint).locate(src, line, col);
}

}  // namespace thesis
