// 录制重放（ROADMAP 6.7）的磁带实现：v1 JSON 的读、写、校验。
//
// 为什么要自己写一个最小 JSON：运行期库不许依赖编译器前端（`src/lsp/json.cpp`
// 是 LSP 的东西），而磁带只有一种固定形状。这里支持的子集刚好够：对象、数组、
// 字符串、整数、true/false/null。遇到子集之外的东西按「磁带不可用」拒绝，
// 不猜——磁带是夹具，读错一个字节就该停下来。

#include "tape.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "trap.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;

/// 磁带格式错误：只在 `thesis_tape_load` 内部抛，出口处统一变成陷阱。
struct TapeFormatError {
  std::string detail;
};

[[noreturn]] void unavailable(const std::string &detail) {
  std::string reason = std::string("磁带不可用（") + kTapeUnavailableCode + "）：" + detail;
  thesis_trap(reason.c_str(), nullptr, 0, nullptr);
}

// ---- 最小 JSON 解析 ----

struct JsonValue {
  enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
  bool boolean = false;
  int64_t number = 0;
  std::string string;
  std::vector<JsonValue> array;
  std::vector<std::pair<std::string, JsonValue>> object;
};

void appendUtf8(std::string &out, uint32_t cp) {
  if (cp <= 0x7f) {
    out += static_cast<char>(cp);
  } else if (cp <= 0x7ff) {
    out += static_cast<char>(0xc0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3f));
  } else if (cp <= 0xffff) {
    out += static_cast<char>(0xe0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (cp & 0x3f));
  } else {
    out += static_cast<char>(0xf0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (cp & 0x3f));
  }
}

class JsonParser {
 public:
  explicit JsonParser(const std::string &text) : text_(text) {}

  JsonValue parse() {
    JsonValue v = value(0);
    whitespace();
    if (pos_ != text_.size()) fail("末尾还有多余内容");
    return v;
  }

 private:
  const std::string &text_;
  size_t pos_ = 0;

  [[noreturn]] void fail(const std::string &why) const {
    throw TapeFormatError{why + "（第 " + std::to_string(pos_) + " 个字节附近）"};
  }

  void whitespace() {
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
      ++pos_;
    }
  }

  char peek() const { return pos_ < text_.size() ? text_[pos_] : '\0'; }

  void expect(char c) {
    if (peek() != c) fail(std::string("应该是「") + c + "」");
    ++pos_;
  }

  JsonValue value(int depth) {
    if (depth > 32) fail("嵌套超过 32 层");
    whitespace();
    if (pos_ >= text_.size()) fail("内容提前结束");
    const char c = text_[pos_];
    if (c == '{') return objectValue(depth);
    if (c == '[') return arrayValue(depth);
    if (c == '"') {
      JsonValue v;
      v.kind = JsonValue::String;
      v.string = stringValue();
      return v;
    }
    if (c == 't' || c == 'f' || c == 'n') return literalValue();
    if (c == '-' || (c >= '0' && c <= '9')) return numberValue();
    fail("不是合法的 JSON 值");
  }

  JsonValue objectValue(int depth) {
    JsonValue v;
    v.kind = JsonValue::Object;
    expect('{');
    whitespace();
    if (peek() == '}') {
      ++pos_;
      return v;
    }
    for (;;) {
      whitespace();
      if (peek() != '"') fail("对象的键必须是字符串");
      std::string key = stringValue();
      whitespace();
      expect(':');
      v.object.emplace_back(std::move(key), value(depth + 1));
      whitespace();
      if (peek() == ',') {
        ++pos_;
        continue;
      }
      expect('}');
      return v;
    }
  }

  JsonValue arrayValue(int depth) {
    JsonValue v;
    v.kind = JsonValue::Array;
    expect('[');
    whitespace();
    if (peek() == ']') {
      ++pos_;
      return v;
    }
    for (;;) {
      v.array.push_back(value(depth + 1));
      whitespace();
      if (peek() == ',') {
        ++pos_;
        continue;
      }
      expect(']');
      return v;
    }
  }

  JsonValue literalValue() {
    JsonValue v;
    if (text_.compare(pos_, 4, "true") == 0) {
      pos_ += 4;
      v.kind = JsonValue::Bool;
      v.boolean = true;
      return v;
    }
    if (text_.compare(pos_, 5, "false") == 0) {
      pos_ += 5;
      v.kind = JsonValue::Bool;
      v.boolean = false;
      return v;
    }
    if (text_.compare(pos_, 4, "null") == 0) {
      pos_ += 4;
      v.kind = JsonValue::Null;
      return v;
    }
    fail("不是合法的字面量");
  }

  JsonValue numberValue() {
    const size_t begin = pos_;
    bool negative = false;
    if (peek() == '-') {
      negative = true;
      ++pos_;
    }
    if (peek() < '0' || peek() > '9') fail("数字缺少数位");
    int64_t value = 0;
    while (peek() >= '0' && peek() <= '9') {
      const int digit = text_[pos_] - '0';
      if (value > (INT64_MAX - digit) / 10) fail("整数超出范围");
      value = value * 10 + digit;
      ++pos_;
    }
    if (peek() == '.' || peek() == 'e' || peek() == 'E') fail("这一版只接受整数");
    (void)begin;
    JsonValue v;
    v.kind = JsonValue::Number;
    v.number = negative ? -value : value;
    return v;
  }

  uint32_t hex4() {
    uint32_t cp = 0;
    for (int i = 0; i < 4; ++i) {
      if (pos_ >= text_.size()) fail("\\u 转义缺少十六进制位");
      const char c = text_[pos_++];
      cp <<= 4;
      if (c >= '0' && c <= '9') cp |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') cp |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') cp |= static_cast<uint32_t>(c - 'A' + 10);
      else fail("\\u 转义不是十六进制");
    }
    return cp;
  }

  std::string stringValue() {
    expect('"');
    std::string out;
    for (;;) {
      if (pos_ >= text_.size()) fail("字符串没有结束引号");
      const unsigned char c = static_cast<unsigned char>(text_[pos_++]);
      if (c == '"') return out;
      if (c != '\\') {
        if (c < 0x20) fail("字符串里有未转义的控制字符");
        out += static_cast<char>(c);
        continue;
      }
      if (pos_ >= text_.size()) fail("转义符后没有内容");
      const char e = text_[pos_++];
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          uint32_t cp = hex4();
          if (cp >= 0xd800 && cp <= 0xdbff) {
            if (pos_ + 1 < text_.size() && text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
              pos_ += 2;
              const uint32_t low = hex4();
              if (low < 0xdc00 || low > 0xdfff) fail("代理对的后半不是低位代理");
              cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
            } else {
              fail("高位代理后面缺少低位代理");
            }
          } else if (cp >= 0xdc00 && cp <= 0xdfff) {
            fail("孤立的低位代理");
          }
          appendUtf8(out, cp);
          break;
        }
        default: fail("不认识的转义符");
      }
    }
  }
};

// ---- 序列化 ----

std::string quote(const std::string &text) {
  std::string out = "\"";
  char buffer[8];
  for (const unsigned char c : text) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          std::snprintf(buffer, sizeof buffer, "\\u%04x", static_cast<unsigned>(c));
          out += buffer;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += '"';
  return out;
}

std::string stringArray(const std::vector<std::string> &items) {
  std::string out = "[";
  for (size_t i = 0; i < items.size(); ++i) {
    if (i != 0) out += ", ";
    out += quote(items[i]);
  }
  out += "]";
  return out;
}

std::string serializeCall(const TapeCall &call) {
  std::string out = "    {\"cap\": " + quote(call.cap) + ", \"op\": " + quote(call.op) +
                    ", \"args\": " + stringArray(call.args) + ", \"result\": {";
  out += "\"status\": " + quote(call.status);
  if (call.status == "ok") {
    if (call.op == "fs_read" || call.op == "read_line") out += ", \"text\": " + quote(call.text);
    if (call.op == "fs_read_bytes") out += ", \"bytes\": " + quote(call.bytes);
    if (call.op == "fs_list") out += ", \"items\": " + stringArray(call.items);
    if (call.op == "fs_exists") out += std::string(", \"value\": ") + (call.value != 0 ? "true" : "false");
  } else if (call.status == "error") {
    out += ", \"error\": " + quote(call.error);
  }
  out += "}}";
  return out;
}

std::string serializeTape(const std::vector<TapeCall> &calls) {
  std::string out = "{\n  \"format\": \"thesis-tape\",\n  \"version\": 1,\n  \"calls\": [";
  for (size_t i = 0; i < calls.size(); ++i) {
    out += i == 0 ? "\n" : ",\n";
    out += serializeCall(calls[i]);
  }
  out += calls.empty() ? "]\n}\n" : "\n  ]\n}\n";
  return out;
}

// ---- 文件 ----

std::string temporaryPathFor(const std::string &target) {
  static std::atomic<uint64_t> counter{0};
#ifdef _WIN32
  const auto pid = static_cast<uint64_t>(GetCurrentProcessId());
#else
  const auto pid = static_cast<uint64_t>(getpid());
#endif
  return target + ".tmp." + std::to_string(pid) + "." +
         std::to_string(counter.fetch_add(1));
}

/// 整份重写：先写同目录临时文件，再原子替换。磁带通常只有几十条，
/// 每次重写的代价可以忽略；换来的是「进程被陷阱杀掉时磁盘上仍是完整 JSON」。
bool writeTapeFile(const std::string &path, const std::string &content) {
  const std::string temporary = temporaryPathFor(path);
  {
    std::ofstream out(fs::u8path(temporary), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      std::error_code ec;
      fs::remove(fs::u8path(temporary), ec);
      return false;
    }
  }
#ifdef _WIN32
  const std::wstring from = fs::u8path(temporary).wstring();
  const std::wstring to = fs::u8path(path).wstring();
  if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    std::error_code ec;
    fs::remove(fs::u8path(temporary), ec);
    return false;
  }
#else
  std::error_code ec;
  fs::rename(fs::u8path(temporary), fs::u8path(path), ec);
  if (ec) {
    fs::remove(fs::u8path(temporary), ec);
    return false;
  }
#endif
  return true;
}

/// 录制器：一个进程一份磁带，按调用发生的顺序追加。
struct Recorder {
  bool initialized = false;
  bool enabled = false;
  std::string path;
  std::vector<TapeCall> calls;
  std::mutex mutex;
};

Recorder &recorder() {
  static Recorder instance;
  return instance;
}

const JsonValue *member(const JsonValue &object, const char *key) {
  for (const auto &entry : object.object)
    if (entry.first == key) return &entry.second;
  return nullptr;
}

const std::string &requireString(const JsonValue &object, const char *key,
                                 const std::string &where) {
  const JsonValue *value = member(object, key);
  if (value == nullptr) throw TapeFormatError{where + "缺少字段 " + key};
  if (value->kind != JsonValue::String) throw TapeFormatError{where + "的 " + key + " 不是字符串"};
  return value->string;
}

bool isHex(const std::string &text) {
  if (text.size() % 2 != 0) return false;
  for (const char c : text) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
      return false;
  }
  return true;
}

bool knownFsOp(const std::string &op) {
  return op == "fs_read" || op == "fs_read_bytes" || op == "fs_write" ||
         op == "fs_append" || op == "fs_list" || op == "fs_exists";
}

}  // namespace

std::string thesis_tape_hex_encode(const std::string &bytes) {
  static const char digits[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const unsigned char c : bytes) {
    out += digits[c >> 4];
    out += digits[c & 0x0f];
  }
  return out;
}

bool thesis_tape_hex_decode(const std::string &hex, std::string &out) {
  if (!isHex(hex)) return false;
  out.clear();
  out.reserve(hex.size() / 2);
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return c - 'A' + 10;
  };
  for (size_t i = 0; i < hex.size(); i += 2)
    out += static_cast<char>((nibble(hex[i]) << 4) | nibble(hex[i + 1]));
  return true;
}

std::string thesis_tape_describe(const std::string &op,
                                 const std::vector<std::string> &args) {
  std::string out = op + "(";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i != 0) out += ", ";
    out += quote(args[i]);
  }
  out += ")";
  return out;
}

std::vector<TapeCall> thesis_tape_load(const std::string &path) {
  std::ifstream in(fs::u8path(path), std::ios::binary);
  if (!in) unavailable("读不了磁带文件 " + path + "；检查路径是否存在、是否有读权限");
  std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (!in.eof() && in.fail()) unavailable("读磁带文件 " + path + " 时出错");

  JsonValue root;
  try {
    JsonParser parser(content);
    root = parser.parse();
  } catch (const TapeFormatError &error) {
    unavailable("不是合法的 JSON：" + error.detail + "；磁带 " + path);
  }
  try {
    if (root.kind != JsonValue::Object) throw TapeFormatError{"顶层不是对象"};
    const std::string &format = requireString(root, "format", "顶层");
    if (format != "thesis-tape")
      throw TapeFormatError{"format 是「" + format + "」，不是「thesis-tape」"};
    const JsonValue *version = member(root, "version");
    if (version == nullptr || version->kind != JsonValue::Number)
      throw TapeFormatError{"缺少整数字段 version"};
    if (version->number != 1)
      throw TapeFormatError{"version 是 " + std::to_string(version->number) +
                            "，这一版只认识 1"};
    const JsonValue *calls = member(root, "calls");
    if (calls == nullptr || calls->kind != JsonValue::Array)
      throw TapeFormatError{"缺少数组字段 calls"};

    std::vector<TapeCall> out;
    out.reserve(calls->array.size());
    for (size_t i = 0; i < calls->array.size(); ++i) {
      const std::string where = "calls[" + std::to_string(i) + "]";
      const JsonValue &entry = calls->array[i];
      if (entry.kind != JsonValue::Object) throw TapeFormatError{where + "不是对象"};

      TapeCall call;
      call.cap = requireString(entry, "cap", where);
      call.op = requireString(entry, "op", where);
      const JsonValue *args = member(entry, "args");
      if (args == nullptr || args->kind != JsonValue::Array)
        throw TapeFormatError{where + ".args 不是数组"};
      for (const JsonValue &arg : args->array) {
        if (arg.kind != JsonValue::String)
          throw TapeFormatError{where + ".args 里有不是字符串的元素"};
        call.args.push_back(arg.string);
      }
      const JsonValue *result = member(entry, "result");
      if (result == nullptr || result->kind != JsonValue::Object)
        throw TapeFormatError{where + ".result 不是对象"};
      call.status = requireString(*result, "status", where + ".result");

      const bool fs = call.cap == "Fs";
      const bool console = call.cap == "Console";
      if (fs) {
        if (!knownFsOp(call.op))
          throw TapeFormatError{where + " 的 op「" + call.op + "」这一版不认识"};
      } else if (console) {
        if (call.op != "read_line")
          throw TapeFormatError{where + " 的 op「" + call.op + "」这一版不认识"};
      }
      // 不认识的 cap（比如别的分支先落地的 "Net"）整条跳过：重放句柄只消费
      // 自己那一种能力，旧编译器不该因为多了一种 cap 就拒绝整份磁带。

      if (call.status == "ok") {
        if (fs && (call.op == "fs_read" || call.op == "fs_read_bytes")) {
          if (call.op == "fs_read") {
            call.text = requireString(*result, "text", where + ".result");
          } else {
            call.bytes = requireString(*result, "bytes", where + ".result");
            if (!isHex(call.bytes))
              throw TapeFormatError{where + ".result.bytes 不是偶数位的十六进制"};
          }
        } else if (fs && call.op == "fs_list") {
          const JsonValue *items = member(*result, "items");
          if (items == nullptr || items->kind != JsonValue::Array)
            throw TapeFormatError{where + ".result.items 不是数组"};
          for (const JsonValue &item : items->array) {
            if (item.kind != JsonValue::String)
              throw TapeFormatError{where + ".result.items 里有不是字符串的元素"};
            call.items.push_back(item.string);
          }
        } else if (fs && call.op == "fs_exists") {
          const JsonValue *value = member(*result, "value");
          if (value == nullptr || value->kind != JsonValue::Bool)
            throw TapeFormatError{where + ".result.value 不是 true/false"};
          call.value = value->boolean ? 1 : 0;
        } else if (console && call.op == "read_line") {
          call.text = requireString(*result, "text", where + ".result");
        }
      } else if (call.status == "error") {
        call.error = requireString(*result, "error", where + ".result");
        if (call.error != "NotFound" && call.error != "Denied" && call.error != "Invalid" &&
            call.error != "Other")
          throw TapeFormatError{where + ".result.error「" + call.error + "」这一版不认识"};
        if (!fs) throw TapeFormatError{where + " 只有 Fs 的条目可以记 error"};
      } else if (call.status == "eof") {
        if (!console) throw TapeFormatError{where + " 的 eof 只属于 read_line"};
      } else {
        throw TapeFormatError{where + ".result.status「" + call.status + "」这一版不认识"};
      }
      out.push_back(std::move(call));
    }
    return out;
  } catch (const TapeFormatError &error) {
    unavailable(error.detail + "；磁带 " + path);
  }
}

void thesis_tape_record(const TapeCall &call) {
  Recorder &rec = recorder();
  std::lock_guard<std::mutex> lock(rec.mutex);
  if (!rec.initialized) {
    rec.initialized = true;
    const char *configured = std::getenv("THESIS_RECORD");
    if (configured != nullptr && configured[0] != '\0') {
      rec.path = configured;
      rec.enabled = writeTapeFile(rec.path, serializeTape({}));
    }
  }
  if (!rec.enabled) return;
  rec.calls.push_back(call);
  if (!writeTapeFile(rec.path, serializeTape(rec.calls))) {
    // 录制是开发工具：写不进去不影响程序的结果。停下录制，别每调用一次都重试。
    rec.enabled = false;
  }
}
