#include "thesis/error.h"

#include <algorithm>
#include <cctype>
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

/// `intent` 那一段的插入符列(0 起,按渲染后宽度算):从 `intent` 关键字
/// 一直指到这行结尾,也就是「你写下的那句话」本身。
///
/// 为什么不用声明里的列:三引号 intent 跨行时,`intent` 关键字在首行、
/// 文字却在后几行 —— 指关键字旁边那一列什么也没指着。按行文本定位才总是指向文字。
size_t intent_column(const std::string &sourceLine, const std::string &text) {
  if (sourceLine.empty()) return 0;
  size_t width = 0;  // 渲染宽度:tab 展开成两个空格
  size_t start = std::string::npos;
  for (size_t i = 0; i + 6 <= sourceLine.size(); ++i) {
    if (sourceLine.compare(i, 6, "intent") == 0) {
      const bool leftOk = i == 0 || !std::isalnum(static_cast<unsigned char>(sourceLine[i - 1]));
      const bool rightOk = i + 6 >= sourceLine.size() ||
                           !std::isalnum(static_cast<unsigned char>(sourceLine[i + 6]));
      if (leftOk && rightOk) break;
    }
    width += sourceLine[i] == '\t' ? 2 : 1;
  }
  if (width >= sourceLine.size()) return 0;
  (void)text;
  return width;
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
  if (!intent.empty() && codeQuotesIntent(code)) {
    // 规格和代码摆在一起:出错那一行是「代码做了什么」,
    // 这一段是「你说过要做什么」——读者一眼能看出两者差在哪。
    out += "  intent: " + intent + "\n";
    if (!intent_source_line.empty()) {
      out += "  ";
      for (char ch : intent_source_line) {
        if (ch == '\t') out += "  ";
        else out += ch;
      }
      out += "\n";
      out += "  " + std::string(intent_column(intent_source_line, intent), ' ') +
             "^\n";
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
  // 工具要能单独拿到规格,而不是从 rendered 里截字符串。
  // 没挂 intent(或这条码不引用)时是 null:「没有」和「空串」不是一回事。
  const bool quotes = !intent.empty() && codeQuotesIntent(code);
  out += field("intent", quotes ? jsonQuote(intent) : "null") + ",";
  out += field("intent_line", quotes ? num(intent_line) : "null") + ",";
  out += strField("rendered", format()) + ",";
  // ROADMAP 3.1：机器接口要能分辨这一行是什么。`kind` 与 `schema_version` 放在
  // **末尾** —— 早先的字段位置一个都不动，快照的 diff 因此只多两行。
  out += field("schema_version", "1") + ",";
  out += strField("kind", "diagnostic");
  out += "}";
  return out;
}

std::string Warning::format() const {
  std::string out;
  if (line > 0) {
    out += diagnosticFile(file) + ":" + std::to_string(line);
    if (col > 0) out += ":" + std::to_string(col);
  } else {
    out += diagnosticFile(file);
  }
  out += ": warning";
  if (code != DiagCode::None) out += "[" + std::string(codeId(code)) + "]";
  out += ": " + message;
  if (!intent.empty() && codeQuotesIntent(code)) out += "\n  intent: " + intent;
  if (!hint.empty()) out += "\n  hint: " + hint;
  return out;
}

std::string Warning::formatJson() const {
  std::string out = "{";
  out += strField("level", "warning") + ",";
  out += field("code", code == DiagCode::None ? "null" : jsonQuote(codeId(code))) + ",";
  out += strField("message", message) + ",";
  out += strField("file", diagnosticFile(file)) + ",";
  out += field("line", num(line)) + ",";
  out += field("col", num(col)) + ",";
  out += field("hint", hint.empty() ? "null" : jsonQuote(hint)) + ",";
  const bool quotes = !intent.empty() && codeQuotesIntent(code);
  out += field("intent", quotes ? jsonQuote(intent) : "null") + ",";
  out += field("intent_line", quotes ? num(intentLine) : "null") + ",";
  // 结构化修复：「怎么改」是机器可读的，工具不必从 rendered 里截字符串。
  if (fixEndCol > 0) {
    out += "\"fix\":{";
    out += field("line", num(fixLine)) + ",";
    out += field("col", num(fixCol)) + ",";
    out += field("end_col", num(fixEndCol)) + ",";
    out += strField("replacement", fixReplacement);
    out += "},";
  } else {
    out += "\"fix\":null,";
  }
  out += strField("rendered", format()) + ",";
  out += field("schema_version", "1") + ",";
  out += strField("kind", "diagnostic");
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
