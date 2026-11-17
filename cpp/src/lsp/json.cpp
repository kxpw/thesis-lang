// 最小 JSON 读写，只够 LSP 用。
//
// 为什么自己写而不是引一个库（见 specs/lsp-design.md §3）：
// 本项目的构建只依赖 LLVM，「只有一个第三方依赖」是一个刻意维持的性质。
// LSP 需要的 JSON 子集很小——对象、数组、字符串、数字、三个字面量——
// 而一个 JSON 库会同时带来它自己的构建系统、它自己的错误处理风格、
// 以及一个「字符串到底是 UTF-8 还是可能有非法序列」的额外问题。
//
// 写方向不重复实现：`jsonQuote` 已经在 format.h 里（`thesis ast` 用它），
// 转义规则和 JSON.stringify 一致。这里只做**读**。
//
// **读方向是新增的，`writeJson` 是本文件为 `Json` 做的配套**：`Json` 是
// 从输入里建出来的树，写回去是编辑器协议里必须的（回应报文也要是 JSON）。
// 转义规则照 `jsonQuote`，两条方向因此不可能对不上。
#include "lsp/json.h"

#include <cstdlib>
#include <sstream>

namespace thesis {
namespace lsp {

namespace {

/// 一个 UTF-16 转义里的码点，转回 UTF-8 追加。
void appendCodepoint(std::string &out, unsigned int cp) {
  if (cp <= 0x7F) {
    out += static_cast<char>(cp);
  } else if (cp <= 0x7FF) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp <= 0xFFFF) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

/// 读四位十六进制。失败返回 0。
unsigned int hex4(const std::string &s, size_t i) {
  unsigned int v = 0;
  for (int k = 0; k < 4 && i + k < s.size(); ++k) {
    char c = s[i + k];
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
    else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
    else return 0;
    v = v * 16 + static_cast<unsigned>(d);
  }
  return v;
}

class Reader {
public:
  explicit Reader(const std::string &text) : s_(text) {}

  Json parse() {
    skipWs();
    Json v = parseValue();
    skipWs();
    if (pos_ != s_.size()) fail("尾随内容");
    return v;
  }

  const JsonError &error() const { return error_; }

private:
  void fail(const char *what) {
    error_.message = std::string(what) + "（偏移 " + std::to_string(pos_) + "）";
    error_.at = pos_;
    ++errors_;
  }

  void skipWs() {
    while (pos_ < s_.size()) {
      char c = s_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos_;
      else break;
    }
  }

  /// 看下一个字符是不是 `want`，**不动游标**。
  ///
  /// 曾经这里会顺手吞掉那个字符，而调用处又各自 `++pos_` 一次，
  /// 于是每遇到一个 `}` 就多跳一格。症状是明明合法的报文被报
  /// 「尾随内容（偏移 13）」而输入只有 12 字节——偏移跑到输入外面去了。
  /// 看和吞是两件事，必须分开：看用 `peek`，吞用 `consume`。
  bool peek(char want) const {
    return pos_ < s_.size() && s_[pos_] == want;
  }

  /// 下一个字符是 `want` 就吞掉它。
  bool consume(char want) {
    if (!peek(want)) return false;
    ++pos_;
    return true;
  }

  bool expect(char want) {
    if (!consume(want)) { fail("期望"); return false; }
    return true;
  }

  Json parseValue() {
    if (pos_ >= s_.size()) { fail("期望值"); return Json{}; }
    const char c = s_[pos_];
    switch (c) {
      case '{': return parseObject();
      case '[': return parseArray();
      case '"': return parseString();
      case 't':
        if (s_.compare(pos_, 4, "true") == 0) { pos_ += 4; return boolJson(true); }
        fail("期望 true");
        return Json{};
      case 'f':
        if (s_.compare(pos_, 5, "false") == 0) { pos_ += 5; return boolJson(false); }
        fail("期望 false");
        return Json{};
      case 'n':
        if (s_.compare(pos_, 4, "null") == 0) { pos_ += 4; return Json{}; }
        fail("期望 null");
        return Json{};
      default: return parseNumber();
    }
  }

  static Json boolJson(bool b) {
    Json v;
    v.kind = Json::Kind::Bool;
    v.boolean = b;
    return v;
  }

  Json parseObject() {
    Json v;
    v.kind = Json::Kind::Object;
    ++pos_;  // {
    skipWs();
    if (peek('}')) {
      ++pos_;
      return v;
    }
    while (true) {
      skipWs();
      if (pos_ >= s_.size() || s_[pos_] != '"') { fail("期望键"); return Json{}; }
      Json key = parseString();
      skipWs();
      if (!expect(':')) return Json{};
      skipWs();
      Json value = parseValue();
      if (errors_ > 0) return Json{};
      v.members[key.text] = std::move(value);
      skipWs();
      if (consume(',')) continue;
      if (peek('}')) { ++pos_; return v; }
      fail("期望 , 或 }");
      return Json{};
    }
  }

  Json parseArray() {
    Json v;
    v.kind = Json::Kind::Array;
    ++pos_;  // [
    skipWs();
    if (peek(']')) {
      ++pos_;
      return v;
    }
    while (true) {
      skipWs();
      Json item = parseValue();
      if (errors_ > 0) return Json{};
      v.items.push_back(std::move(item));
      skipWs();
      if (consume(',')) continue;
      if (peek(']')) { ++pos_; return v; }
      fail("期望 , 或 ]");
      return Json{};
    }
  }

  Json parseString() {
    Json v;
    v.kind = Json::Kind::String;
    ++pos_;  // 开头的引号
    while (pos_ < s_.size()) {
      char c = s_[pos_];
      if (c == '"') {
        ++pos_;
        return v;
      }
      if (c == '\\') {
        ++pos_;
        if (pos_ >= s_.size()) { fail("转义悬空"); return Json{}; }
        const char e = s_[pos_];
        switch (e) {
          case '"': v.text += '"'; ++pos_; break;
          case '\\': v.text += '\\'; ++pos_; break;
          case '/': v.text += '/'; ++pos_; break;
          case 'b': v.text += '\b'; ++pos_; break;
          case 'f': v.text += '\f'; ++pos_; break;
          case 'n': v.text += '\n'; ++pos_; break;
          case 'r': v.text += '\r'; ++pos_; break;
          case 't': v.text += '\t'; ++pos_; break;
          case 'u': {
            ++pos_;
            const unsigned cp = hex4(s_, pos_);
            pos_ += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              // 代理对。取到后半段，否则这半会写出一个非法码点。
              unsigned low = 0;
              if (pos_ < s_.size() && s_[pos_] == '\\' && pos_ + 1 < s_.size() &&
                  s_[pos_ + 1] == 'u') {
                pos_ += 2;
                low = hex4(s_, pos_);
                pos_ += 4;
              }
              appendCodepoint(v.text, 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00));
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
              appendCodepoint(v.text, 0xFFFD);
            } else {
              appendCodepoint(v.text, cp);
            }
            break;
          }
          default:
            fail("非法转义");
            return Json{};
        }
        continue;
      }
      // 裸控制字符在 JSON 里是非法的；接受其余字节原样通过。
      v.text += c;
      ++pos_;
    }
    fail("字符串未闭合");
    return Json{};
  }

  Json parseNumber() {
    const size_t start = pos_;
    if (pos_ < s_.size() && (s_[pos_] == '-' || s_[pos_] == '+')) ++pos_;
    while (pos_ < s_.size() && ((s_[pos_] >= '0' && s_[pos_] <= '9') || s_[pos_] == '.' ||
                                s_[pos_] == 'e' || s_[pos_] == 'E' || s_[pos_] == '-' ||
                                s_[pos_] == '+')) {
      ++pos_;
    }
    if (pos_ == start) {
      fail("期望值");
      return Json{};
    }
    Json v;
    v.kind = Json::Kind::Number;
    v.number = std::strtod(s_.substr(start, pos_ - start).c_str(), nullptr);
    return v;
  }

  const std::string &s_;
  size_t pos_ = 0;
  JsonError error_;
  int errors_ = 0;
};

/// 输出一个字符串字面量（带引号、已转义）。
/// 转义规则照 `format.h` 的 `jsonQuote`：两者是同一件事的两半，规则必须一致，
/// 否则编辑器收到的和编辑器发给我们的内容会互相对不上。
void appendQuoted(std::string &out, const std::string &s) {
  out += '"';
  for (char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
          out += buf;
        } else {
          out += c;
        }
    }
  }
  out += '"';
}

void appendValue(std::string &out, const Json &v) {
  switch (v.kind) {
    case Json::Kind::Null: out += "null"; break;
    case Json::Kind::Bool: out += v.boolean ? "true" : "false"; break;
    case Json::Kind::Number: {
      // 整数就整份打，避免 `4` 打成 `4.000000`（编辑器拿数字当行号，
      // 两种写法在 LSP 里是同一种值，但人类读会差一截）。
      if (v.number == static_cast<double>(static_cast<long long>(v.number))) {
        out += std::to_string(static_cast<long long>(v.number));
      } else {
        std::ostringstream os;
        os.precision(15);
        os << v.number;
        out += os.str();
      }
      break;
    }
    case Json::Kind::String: appendQuoted(out, v.text); break;
    case Json::Kind::Array: {
      out += '[';
      bool first = true;
      for (const Json &it : v.items) {
        if (!first) out += ',';
        first = false;
        appendValue(out, it);
      }
      out += ']';
      break;
    }
    case Json::Kind::Object: {
      out += '{';
      bool first = true;
      for (const auto &[k, val] : v.members) {
        if (!first) out += ',';
        first = false;
        appendQuoted(out, k);
        out += ':';
        appendValue(out, val);
      }
      out += '}';
      break;
    }
  }
}

}  // namespace

Json jnull() { return Json{}; }

Json jbool(bool v) {
  Json j;
  j.kind = Json::Kind::Bool;
  j.boolean = v;
  return j;
}

Json jnum(double v) {
  Json j;
  j.kind = Json::Kind::Number;
  j.number = v;
  return j;
}

Json jstr(std::string v) {
  Json j;
  j.kind = Json::Kind::String;
  j.text = std::move(v);
  return j;
}

Json jarr() {
  Json j;
  j.kind = Json::Kind::Array;
  return j;
}

Json jobj() {
  Json j;
  j.kind = Json::Kind::Object;
  return j;
}

Json &set(Json &obj, const std::string &key, Json value) {
  obj.members[key] = std::move(value);
  return obj;
}

Json &push(Json &arr, Json value) {
  arr.items.push_back(std::move(value));
  return arr;
}

const Json &Json::operator[](const std::string &key) const {
  static const Json kNull;
  if (kind != Kind::Object) return kNull;
  auto it = members.find(key);
  return it == members.end() ? kNull : it->second;
}

const Json &Json::at(size_t index) const {
  static const Json kNull;
  if (kind != Kind::Array || index >= items.size()) return kNull;
  return items[index];
}

const std::string &Json::asString() const {
  static const std::string kEmpty;
  return kind == Kind::String ? text : kEmpty;
}

long long Json::asInt() const {
  if (kind == Kind::Number) return static_cast<long long>(number);
  return 0;
}

bool Json::asBool() const {
  if (kind != Kind::Bool) return false;
  return boolean;
}

Json parseJson(const std::string &text) {
  Reader r(text);
  Json v = r.parse();
  if (r.error().message.empty()) return v;
  throw JsonError{r.error().message, r.error().at};
}

std::string writeJson(const Json &value) {
  std::string out;
  out.reserve(64);
  appendValue(out, value);
  return out;
}

}  // namespace lsp
}  // namespace thesis
