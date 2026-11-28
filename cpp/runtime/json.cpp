// JSON 解析与编码原语（C ABI）。契约与边界见 json.h。
//
// 这个文件里只有两件事：**一棵严格的解析器**和**五个编码原语**。
//
// 为什么自己写而不拉第三方库：整棵构建只依赖 LLVM（specs/lsp-design.md 对
// 编译器侧说过同一句话），运行期更不该多一个依赖。而且这里要的本来就是
// **严格子集**：JSON 的语法很小，真正的成本在「拒绝什么」这张表上。
//
// 严格性（每一条都有自测用例，见 .scratch/json-probe/main.cpp）：
//   1. 顶层值之后不许有多余数据；空输入不是值；
//   2. 数字只认 JSON 文法：不许前导零（`01`）、不许 `1.`、不许 `1e`、不许前导
//      `+`；`NaN` / `Infinity` 不是 JSON 值；
//   3. 字符串里不许有裸控制字符（< 0x20）；非 ASCII 字节必须是合法 UTF-8
//      （RFC 8259 的 JSON 文本就是 UTF-8）；
//   4. 转义只认 `\" \\ \/ \b \f \n \r \t \uXXXX`；`\u` 的高代理必须紧跟低代理，
//      孤立代理报错；
//   5. 对象不许有重复键 —— 比较的是**解码后**的字节，所以 `"a"` 与 `"\u0061"`
//      也算重复；
//   6. 整数 token 必须落在 int64 里，超了报错，**不**悄悄降成 Float；float
//      token 必须落在 binary64 里（和 `thesis_text_parse_float` 一致）；
//   7. 上限：输入 ≤ 16 MiB、嵌套 ≤ 256 层、节点 ≤ 100000 个。
//
// 出错不抛异常：C ABI 只返回 NULL / 0，原因放进 thread_local 的一句中文里。
// 解析器本身没有全局可变状态，所以多线程各自解析互不影响。

#include "json.h"

#include <charconv>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "float.h"
#include "float_format.h"
#include "memory.h"
#include "test_report.h"

namespace {

// ---- 上限 ----
//
// 三条上限互相吻合：16 MiB 的输入在最紧的形状（`[0,0,…]`，每个节点约 2 字节）
// 下也够撑 10 万个节点，而 10 万个节点 × 约 100 字节（string + 两个 vector）
// 约 10 MB，和输入是同一量级。再大就不是「一份 JSON 配置/响应」了，该走流式。
//
// 256 层：递归下降的栈深。Windows 默认 1 MiB 栈，每层解析帧只有几十字节、
// 释放帧更小，256 层留了两三个数量级的余量；而 JSON 是数据不是 AST，真实
// 嵌套 256 层已经离谱。RFC 8259 §9 明确建议实现自己限制深度。
constexpr int64_t kMaxInputBytes = 16 * 1024 * 1024;
constexpr int64_t kMaxDepth = 256;
constexpr int64_t kMaxNodes = 100000;

/// 节点 kind。这串数字是 C ABI 的一部分（编译器侧按它写 match），改一个
/// 数字就是改契约。
enum NodeKind : int64_t {
  kKindNull = 0,
  kKindBool = 1,
  kKindInt = 2,
  kKindFloat = 3,
  kKindText = 4,
  kKindArray = 5,
  kKindObject = 6,
};

/// 解析出来的一个值。整棵树各自 `new` 出来，父节点持有子节点的所有权
/// （析构递归释放）；`thesis_json_node_free` 就是 `delete` 根。
/// 深度上限 256 使这条析构递归的栈深 ≤ 257 层，不会爆栈。
struct Node {
  NodeKind kind = kKindNull;
  bool boolean = false;
  int64_t integer = 0;
  double real = 0.0;
  std::string text;               ///< kind == Text：已解码的 UTF-8 字节
  std::vector<std::string> keys;  ///< kind == Object：键，按出现顺序
  std::vector<Node *> children;   ///< Array 元素 / Object 值，与 keys 平行

  ~Node() {
    for (Node *child : children) delete child;
  }
};

/// 唯一的线程局部状态：最近一次失败的说明。解析器本身没有状态。
thread_local std::string tLastError;

std::string clip(const std::string &text) {
  constexpr size_t kLimit = 40;
  return text.size() <= kLimit ? text : text.substr(0, kLimit) + "…";
}

/// 一个字节的人读形状：可打印 ASCII 用反引号括起来，其余用 0xNN。
std::string describeByte(unsigned char value) {
  if (value >= 0x20 && value <= 0x7E) {
    std::string text = "`";
    text += static_cast<char>(value);
    return text + "`";
  }
  static const char kHex[] = "0123456789ABCDEF";
  std::string text = "0x";
  text += kHex[value >> 4];
  text += kHex[value & 0x0F];
  return text;
}

int hexDigit(unsigned char value) noexcept {
  if (value >= '0' && value <= '9') return value - '0';
  if (value >= 'a' && value <= 'f') return value - 'a' + 10;
  if (value >= 'A' && value <= 'F') return value - 'A' + 10;
  return -1;
}

/// 校验并解出 `at` 处的 UTF-8 序列。合法返回宽度（1..4）并写 `*codepoint`；
/// 非法返回 0。规则与 text_ops.cpp 的解码一致：拒绝超长编码、代理码点、
/// > U+10FFFF。
int64_t utf8WidthAt(const char *bytes, int64_t size, int64_t at, uint32_t *codepoint) noexcept {
  const auto lead = static_cast<unsigned char>(bytes[at]);
  if (lead < 0x80) {
    *codepoint = lead;
    return 1;
  }
  int64_t width = 0;
  uint32_t value = 0;
  if (lead >= 0xC2 && lead <= 0xDF) {
    width = 2;
    value = lead & 0x1F;
  } else if (lead >= 0xE0 && lead <= 0xEF) {
    width = 3;
    value = lead & 0x0F;
  } else if (lead >= 0xF0 && lead <= 0xF4) {
    width = 4;
    value = lead & 0x07;
  } else {
    return 0;  // continuation / 0xC0 / 0xC1 / 0xF5..0xFF 都不能当首字节
  }
  if (at + width > size) return 0;
  for (int64_t k = 1; k < width; ++k) {
    const auto next = static_cast<unsigned char>(bytes[at + k]);
    if ((next & 0xC0) != 0x80) return 0;
    value = (value << 6) | (next & 0x3F);
  }
  if (width == 2 && value < 0x80) return 0;
  if (width == 3 && value < 0x800) return 0;
  if (width == 4 && value < 0x10000) return 0;
  if (value >= 0xD800 && value <= 0xDFFF) return 0;
  if (value > 0x10FFFF) return 0;
  *codepoint = value;
  return width;
}

void appendUtf8(std::string &out, uint32_t codepoint) {
  if (codepoint <= 0x7F) {
    out.push_back(static_cast<char>(codepoint));
  } else if (codepoint <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
    out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  } else if (codepoint <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
    out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
    out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  }
}

/// 退出作用域时把嵌套深度还回去。parseObject / parseArray 有多个出口，手写
/// `--depth_` 早晚漏一个。
struct DepthScope {
  int64_t &depth;
  explicit DepthScope(int64_t &value) noexcept : depth(value) {}
  ~DepthScope() { --depth; }
};

/// 递归下降的严格解析器。所有状态都是成员，实例不跨调用存活。
class Parser {
 public:
  Parser(const char *bytes, int64_t size) noexcept : begin_(bytes), size_(size) {}

  /// 解析一个顶层值；失败返回 NULL 并已写好 tLastError。
  Node *parse() {
    std::unique_ptr<Node> root = parseValue();
    if (!root) return nullptr;
    skipSpace();
    if (position_ != size_) {
      failAt(position_, "顶层值之后还有多余的数据（JSON 只有一个顶层值）");
      return nullptr;
    }
    tLastError.clear();
    return root.release();
  }

 private:
  unsigned char byteAt(int64_t index) const noexcept {
    return static_cast<unsigned char>(begin_[index]);
  }

  std::string describePosition(int64_t index) const {
    if (index >= size_) {
      return "第 " + std::to_string(size_) + " 个字节之后（输入末尾）：";
    }
    return "第 " + std::to_string(index + 1) + " 个字节：";
  }

  void failAt(int64_t index, const std::string &message) {
    tLastError = describePosition(index) + message;
  }

  void skipSpace() noexcept {
    while (position_ < size_) {
      const unsigned char value = byteAt(position_);
      if (value != ' ' && value != '\t' && value != '\n' && value != '\r') return;
      ++position_;
    }
  }

  std::unique_ptr<Node> makeNode(NodeKind kind) {
    if (nodes_ >= kMaxNodes) {
      failAt(position_, "节点数超过 " + std::to_string(kMaxNodes) + " 个");
      return nullptr;
    }
    ++nodes_;
    std::unique_ptr<Node> node(new Node());
    node->kind = kind;
    return node;
  }

  // ---- 值 ----

  std::unique_ptr<Node> parseValue() {
    skipSpace();
    if (position_ >= size_) {
      failAt(position_, "这里本来应该有一个 JSON 值，但输入结束了");
      return nullptr;
    }
    switch (byteAt(position_)) {
      case '{': return parseObject();
      case '[': return parseArray();
      case '"': return parseText();
      case 't': return parseLiteral("true", kKindBool, true);
      case 'f': return parseLiteral("false", kKindBool, false);
      case 'n': return parseLiteral("null", kKindNull, false);
      default: break;
    }
    const unsigned char lead = byteAt(position_);
    if (lead == '-' || (lead >= '0' && lead <= '9')) return parseNumber();
    failAt(position_, "这里不是合法的 JSON 值开头：" + describeByte(lead));
    return nullptr;
  }

  std::unique_ptr<Node> parseLiteral(const char *word, NodeKind kind, bool boolean) {
    const auto length = static_cast<int64_t>(std::strlen(word));
    if (position_ + length > size_ ||
        std::memcmp(begin_ + position_, word, static_cast<size_t>(length)) != 0) {
      failAt(position_, std::string("这里应该是 `") + word + "`，但字节对不上");
      return nullptr;
    }
    std::unique_ptr<Node> node = makeNode(kind);
    if (!node) return nullptr;
    node->boolean = boolean;
    position_ += length;
    return node;
  }

  std::unique_ptr<Node> parseText() {
    std::string value;
    if (!parseString(value)) return nullptr;
    std::unique_ptr<Node> node = makeNode(kKindText);
    if (!node) return nullptr;
    node->text = std::move(value);
    return node;
  }

  // ---- 数组 / 对象 ----

  std::unique_ptr<Node> parseArray() {
    const int64_t openAt = position_;
    ++position_;  // '['
    if (depth_ >= kMaxDepth) {
      failAt(openAt, "嵌套深度超过 " + std::to_string(kMaxDepth) + " 层");
      return nullptr;
    }
    ++depth_;
    const DepthScope scope(depth_);
    std::unique_ptr<Node> node = makeNode(kKindArray);
    if (!node) return nullptr;

    skipSpace();
    if (position_ < size_ && byteAt(position_) == ']') {
      ++position_;
      return node;
    }
    while (true) {
      std::unique_ptr<Node> item = parseValue();
      if (!item) return nullptr;
      node->children.push_back(item.release());
      skipSpace();
      if (position_ < size_ && byteAt(position_) == ',') {
        ++position_;
        continue;
      }
      if (position_ < size_ && byteAt(position_) == ']') {
        ++position_;
        return node;
      }
      failAt(position_, "数组里这里需要一个 `,` 或 `]`");
      return nullptr;
    }
  }

  std::unique_ptr<Node> parseObject() {
    const int64_t openAt = position_;
    ++position_;  // '{'
    if (depth_ >= kMaxDepth) {
      failAt(openAt, "嵌套深度超过 " + std::to_string(kMaxDepth) + " 层");
      return nullptr;
    }
    ++depth_;
    const DepthScope scope(depth_);
    std::unique_ptr<Node> node = makeNode(kKindObject);
    if (!node) return nullptr;

    skipSpace();
    if (position_ < size_ && byteAt(position_) == '}') {
      ++position_;
      return node;
    }
    while (true) {
      skipSpace();
      if (position_ >= size_ || byteAt(position_) != '"') {
        failAt(position_, "对象里这里需要一个用引号括起来的键");
        return nullptr;
      }
      const int64_t keyAt = position_;
      std::string key;
      if (!parseString(key)) return nullptr;
      // 重复键：比较的是解码后的字节，所以 `"a"` 和 `"\u0061"` 也算重复。
      for (const std::string &known : node->keys) {
        if (known == key) {
          failAt(keyAt, "对象里有两个 `" + clip(key) + "`");
          return nullptr;
        }
      }
      skipSpace();
      if (position_ >= size_ || byteAt(position_) != ':') {
        failAt(position_, "键后面需要一个 `:`");
        return nullptr;
      }
      ++position_;
      std::unique_ptr<Node> value = parseValue();
      if (!value) return nullptr;
      node->keys.push_back(std::move(key));
      node->children.push_back(value.release());
      skipSpace();
      if (position_ < size_ && byteAt(position_) == ',') {
        ++position_;
        continue;
      }
      if (position_ < size_ && byteAt(position_) == '}') {
        ++position_;
        return node;
      }
      failAt(position_, "对象里这里需要一个 `,` 或 `}`");
      return nullptr;
    }
  }

  // ---- 数字 ----

  std::unique_ptr<Node> parseNumber() {
    const int64_t start = position_;
    const bool negative = byteAt(position_) == '-';
    if (negative) ++position_;
    if (position_ >= size_ || byteAt(position_) < '0' || byteAt(position_) > '9') {
      failAt(position_, "数字缺少整数部分（`-` 后面必须是数字）");
      return nullptr;
    }
    if (byteAt(position_) == '0') {
      ++position_;
      if (position_ < size_ && byteAt(position_) >= '0' && byteAt(position_) <= '9') {
        failAt(position_, "数字有前导零（JSON 不允许 `01` 这种写法）");
        return nullptr;
      }
    } else {
      while (position_ < size_ && byteAt(position_) >= '0' && byteAt(position_) <= '9') {
        ++position_;
      }
    }
    bool isFloat = false;
    if (position_ < size_ && byteAt(position_) == '.') {
      isFloat = true;
      ++position_;
      if (position_ >= size_ || byteAt(position_) < '0' || byteAt(position_) > '9') {
        failAt(position_, "小数点后面至少需要一位数字（JSON 不允许 `1.`）");
        return nullptr;
      }
      while (position_ < size_ && byteAt(position_) >= '0' && byteAt(position_) <= '9') {
        ++position_;
      }
    }
    if (position_ < size_ && (byteAt(position_) == 'e' || byteAt(position_) == 'E')) {
      isFloat = true;
      ++position_;
      if (position_ < size_ && (byteAt(position_) == '+' || byteAt(position_) == '-')) {
        ++position_;
      }
      if (position_ >= size_ || byteAt(position_) < '0' || byteAt(position_) > '9') {
        failAt(position_, "指数后面至少需要一位数字（JSON 不允许 `1e`）");
        return nullptr;
      }
      while (position_ < size_ && byteAt(position_) >= '0' && byteAt(position_) <= '9') {
        ++position_;
      }
    }

    if (isFloat) {
      // 复用运行期自己的定点/浮点解析（float_format.h）：它和
      // `thesis_text_parse_float` 是同一份实现，locale 无关，超出 binary64
      // 就返回 false —— 这里跟着报错，不偷偷变成 inf。
      double value = 0.0;
      if (!thesis_runtime::parseFloat(begin_ + start, begin_ + position_, value)) {
        failAt(start, "浮点数超出 double 能表示的范围（太大或太小）");
        return nullptr;
      }
      std::unique_ptr<Node> node = makeNode(kKindFloat);
      if (!node) return nullptr;
      node->real = value;
      return node;
    }

    // 整数 token：必须落在 int64 里。按 uint64 累积、边乘边比上界，避免
    // 先溢出再判断（那正是「悄悄降成 Float」的来源）。
    const char *digits = begin_ + start + (negative ? 1 : 0);
    const char *end = begin_ + position_;
    const uint64_t limit =
        negative ? (static_cast<uint64_t>(1) << 63) : (static_cast<uint64_t>(1) << 63) - 1;
    uint64_t magnitude = 0;
    for (const char *cursor = digits; cursor != end; ++cursor) {
      const auto digit = static_cast<uint64_t>(*cursor - '0');
      if (magnitude > (limit - digit) / 10) {
        failAt(start, "整数超出 int64 的范围（" +
                          clip(std::string(begin_ + start, static_cast<size_t>(position_ - start))) +
                          "）");
        return nullptr;
      }
      magnitude = magnitude * 10 + digit;
    }
    std::unique_ptr<Node> node = makeNode(kKindInt);
    if (!node) return nullptr;
    if (negative) {
      node->integer = magnitude == (static_cast<uint64_t>(1) << 63)
                          ? INT64_MIN
                          : -static_cast<int64_t>(magnitude);
    } else {
      node->integer = static_cast<int64_t>(magnitude);
    }
    return node;
  }

  // ---- 字符串 ----

  /// `position_` 在开引号上；成功时把解码后的 UTF-8 写进 out。
  bool parseString(std::string &out) {
    ++position_;  // 开引号
    while (true) {
      if (position_ >= size_) {
        failAt(position_, "字符串没有结束引号（输入在这里结束）");
        return false;
      }
      const unsigned char value = byteAt(position_);
      if (value == '"') {
        ++position_;
        return true;
      }
      if (value == '\\') {
        if (!parseEscape(out)) return false;
        continue;
      }
      if (value < 0x20) {
        failAt(position_, "字符串里有裸控制字符 " + describeByte(value));
        return false;
      }
      if (value < 0x80) {
        out.push_back(static_cast<char>(value));
        ++position_;
        continue;
      }
      // 非 ASCII：必须是合法 UTF-8，然后原样保留字节。
      uint32_t codepoint = 0;
      const int64_t width = utf8WidthAt(begin_, size_, position_, &codepoint);
      if (width == 0) {
        failAt(position_, "字符串里的字节不是合法 UTF-8");
        return false;
      }
      out.append(begin_ + position_, static_cast<size_t>(width));
      position_ += width;
    }
  }

  bool parseEscape(std::string &out) {
    const int64_t escapeAt = position_;  // 反斜杠
    ++position_;
    if (position_ >= size_) {
      failAt(escapeAt, "转义符 `\\` 后面没有字符（输入结束）");
      return false;
    }
    const unsigned char value = byteAt(position_);
    switch (value) {
      case '"': out.push_back('"'); ++position_; return true;
      case '\\': out.push_back('\\'); ++position_; return true;
      case '/': out.push_back('/'); ++position_; return true;
      case 'b': out.push_back('\b'); ++position_; return true;
      case 'f': out.push_back('\f'); ++position_; return true;
      case 'n': out.push_back('\n'); ++position_; return true;
      case 'r': out.push_back('\r'); ++position_; return true;
      case 't': out.push_back('\t'); ++position_; return true;
      case 'u': return parseUnicodeEscape(out, escapeAt);
      default:
        failAt(escapeAt, "非法转义：`\\` 后面跟着 " + describeByte(value));
        return false;
    }
  }

  /// `position_` 在 `u` 上。高代理必须紧跟一个 `\uDC00`..`\uDFFF` 的低代理，
  /// 两个码元合成一个码点；孤立代理是错误（RFC 8259 里就是非法的）。
  bool parseUnicodeEscape(std::string &out, int64_t escapeAt) {
    ++position_;  // 'u'
    uint32_t unit = 0;
    if (!readHex4(unit, escapeAt)) return false;
    if (unit >= 0xD800 && unit <= 0xDBFF) {
      if (position_ + 1 >= size_ || byteAt(position_) != '\\' || byteAt(position_ + 1) != 'u') {
        failAt(escapeAt, "高代理码元后面没有低代理码元（孤立代理对）");
        return false;
      }
      position_ += 2;
      uint32_t low = 0;
      if (!readHex4(low, escapeAt)) return false;
      if (low < 0xDC00 || low > 0xDFFF) {
        failAt(escapeAt, "代理对的后半部分不是低代理码元");
        return false;
      }
      unit = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
    } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
      failAt(escapeAt, "孤立的低代理码元（前面没有高代理）");
      return false;
    }
    appendUtf8(out, unit);
    return true;
  }

  bool readHex4(uint32_t &out, int64_t escapeAt) {
    if (position_ + 4 > size_) {
      failAt(escapeAt, "`\\u` 后面需要 4 位十六进制数字（输入结束）");
      return false;
    }
    uint32_t value = 0;
    for (int64_t k = 0; k < 4; ++k) {
      const int digit = hexDigit(byteAt(position_ + k));
      if (digit < 0) {
        failAt(position_ + k, "`\\u` 后面需要 4 位十六进制数字");
        return false;
      }
      value = (value << 4) | static_cast<uint32_t>(digit);
    }
    position_ += 4;
    out = value;
    return true;
  }

  const char *begin_;
  int64_t size_;
  int64_t position_ = 0;
  int64_t depth_ = 0;
  int64_t nodes_ = 0;
};

/// 编码时哪些字节必须转义：引号、反斜杠、所有 < 0x20 的控制字符。
/// 斜杠 `/` 不转义（JSON 允许两种写法，标准编码器都写原字符）；非 ASCII
/// 的 UTF-8 字节原样输出。
///
/// 编码端**不校验** UTF-8：`Text` 按语言约定就是合法 UTF-8（`text_from_bytes`
/// 在构造时校验过），这里再扫一遍只是白花钱；真塞进非法字节，输出会原样带
/// 出去，那就不是合法 JSON —— 这是调用方的契约，不是解析端的。
bool needsEscape(unsigned char value) noexcept {
  return value == '"' || value == '\\' || value < 0x20;
}

}  // namespace

// ---- 解析 ----

extern "C" void *thesis_json_node_parse(const char *bytes, int64_t length) noexcept {
  tLastError.clear();
  if (!bytes) {
    tLastError = "输入指针是 NULL：没有可解析的字节";
    return nullptr;
  }
  if (length < 0) {
    tLastError = "输入长度是负数：不能解析";
    return nullptr;
  }
  if (length > kMaxInputBytes) {
    tLastError = "输入有 " + std::to_string(length) + " 字节，超过 16 MiB 上限";
    return nullptr;
  }
  try {
    Parser parser(bytes, length);
    return parser.parse();
  } catch (...) {
    // C 边界不抛异常：内存不足这类失败也走「返回 NULL + 一句消息」。
    tLastError = "解析失败：内存不足或解析器内部异常";
    return nullptr;
  }
}

extern "C" void thesis_json_node_free(void *node) noexcept {
  delete static_cast<Node *>(node);
}

// ---- 访问 ----

extern "C" int64_t thesis_json_node_kind(const void *node) noexcept {
  if (!node) return -1;
  return static_cast<int64_t>(static_cast<const Node *>(node)->kind);
}

extern "C" int64_t thesis_json_node_bool(const void *node, int64_t *out) noexcept {
  if (!node || !out) return 0;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind != kKindBool) return 0;
  *out = value->boolean ? 1 : 0;
  return 1;
}

extern "C" int64_t thesis_json_node_int(const void *node, int64_t *out) noexcept {
  if (!node || !out) return 0;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind != kKindInt) return 0;  // 只认整数 token；`1.0` 不是 int
  *out = value->integer;
  return 1;
}

extern "C" int64_t thesis_json_node_double(const void *node, double *out) noexcept {
  if (!node || !out) return 0;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind == kKindInt) {
    *out = static_cast<double>(value->integer);
    return 1;
  }
  if (value->kind == kKindFloat) {
    *out = value->real;
    return 1;
  }
  return 0;
}

extern "C" void *thesis_json_node_text_dup(const void *node) noexcept {
  if (!node) return nullptr;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind != kKindText) return nullptr;
  return thesis_text_from_utf8(value->text.data(), static_cast<int64_t>(value->text.size()));
}

extern "C" int64_t thesis_json_node_array_len(const void *node) noexcept {
  if (!node) return -1;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind != kKindArray) return -1;
  return static_cast<int64_t>(value->children.size());
}

extern "C" void *thesis_json_node_array_at(const void *node, int64_t index) noexcept {
  if (!node || index < 0) return nullptr;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind != kKindArray) return nullptr;
  if (index >= static_cast<int64_t>(value->children.size())) return nullptr;
  return value->children[static_cast<size_t>(index)];
}

extern "C" void *thesis_json_node_object_get(const void *node, const char *key,
                                             int64_t keyLength) noexcept {
  if (!node || !key || keyLength < 0) return nullptr;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind != kKindObject) return nullptr;
  for (size_t i = 0; i < value->keys.size(); ++i) {
    const std::string &candidate = value->keys[i];
    if (static_cast<int64_t>(candidate.size()) != keyLength) continue;
    if (keyLength == 0 || std::memcmp(candidate.data(), key, static_cast<size_t>(keyLength)) == 0) {
      return value->children[i];
    }
  }
  return nullptr;
}

// ---- 变体编码的辨认 ----

namespace {

/// 键在 names 里的下标；没有返回 -1。names[i] 为 NULL 视为「这个位置没有
/// 名字」，跳过（调用方数组里放洞是允许的，但不会命中）。
int64_t nameIndex(const std::string &key, const char *const *names, const int64_t *lengths,
                  int64_t count) noexcept {
  if (!names || !lengths || count <= 0) return -1;
  for (int64_t i = 0; i < count; ++i) {
    if (!names[i]) continue;
    if (lengths[i] != static_cast<int64_t>(key.size())) continue;
    if (key.empty() || std::memcmp(key.data(), names[i], key.size()) == 0) return i;
  }
  return -1;
}

}  // namespace

extern "C" int64_t thesis_json_node_variant_tag(const void *node, const char *const *names,
                                                const int64_t *lengths, int64_t count) noexcept {
  if (!node) return -1;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind != kKindObject) return -1;
  // 变体编码的形态是**恰好一个键**；多键或空对象都不是变体。
  if (value->keys.size() != 1) return -1;
  return nameIndex(value->keys[0], names, lengths, count);
}

extern "C" int64_t thesis_json_node_unknown_key(const void *node, const char *const *names,
                                                const int64_t *lengths, int64_t count,
                                                const char **outBytes,
                                                int64_t *outLength) noexcept {
  if (outBytes) *outBytes = nullptr;
  if (outLength) *outLength = 0;
  if (!node) return 0;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind != kKindObject) return 0;
  for (const std::string &key : value->keys) {
    if (nameIndex(key, names, lengths, count) < 0) {
      if (outBytes) *outBytes = key.data();
      if (outLength) *outLength = static_cast<int64_t>(key.size());
      return 1;
    }
  }
  return 0;
}

extern "C" int64_t thesis_json_node_first_key(const void *node, const char **outBytes,
                                              int64_t *outLength) noexcept {
  if (outBytes) *outBytes = nullptr;
  if (outLength) *outLength = 0;
  if (!node) return 0;
  const Node *value = static_cast<const Node *>(node);
  if (value->kind != kKindObject || value->keys.empty()) return 0;
  const std::string &key = value->keys.front();
  if (outBytes) *outBytes = key.data();
  if (outLength) *outLength = static_cast<int64_t>(key.size());
  return static_cast<int64_t>(key.size());
}

extern "C" void *thesis_json_last_error_text(void) noexcept {
  return thesis_text_from_utf8(tLastError.data(), static_cast<int64_t>(tLastError.size()));
}

// ---- 编码 ----

extern "C" void thesis_json_sink_text(void *sink, const void *text) noexcept {
  if (!sink) return;
  if (!text) {
    thesis_format_raw(sink, "null");
    return;
  }
  const char *bytes = thesis_text_data(text);
  const int64_t length = thesis_text_byte_length(text);
  if (!bytes || length < 0) {
    thesis_format_raw(sink, "null");
    return;
  }
  try {
    std::string out;
    out.reserve(static_cast<size_t>(length) + 2);
    out.push_back('"');
    int64_t index = 0;
    while (index < length) {
      const auto value = static_cast<unsigned char>(bytes[index]);
      switch (value) {
        case '"': out += "\\\""; ++index; break;
        case '\\': out += "\\\\"; ++index; break;
        case '\b': out += "\\b"; ++index; break;
        case '\f': out += "\\f"; ++index; break;
        case '\n': out += "\\n"; ++index; break;
        case '\r': out += "\\r"; ++index; break;
        case '\t': out += "\\t"; ++index; break;
        default:
          if (value < 0x20) {
            static const char kHex[] = "0123456789abcdef";
            out += "\\u00";
            out.push_back(kHex[value >> 4]);
            out.push_back(kHex[value & 0x0F]);
            ++index;
          } else {
            // 连续的原样字节一次拷完；非 ASCII 的 UTF-8 序列也走这里。
            const int64_t run = index;
            while (index < length &&
                   !needsEscape(static_cast<unsigned char>(bytes[index]))) {
              ++index;
            }
            out.append(bytes + run, static_cast<size_t>(index - run));
          }
          break;
      }
    }
    out.push_back('"');
    // out 里不会有内嵌 NUL（0x00 < 0x20 已被转义），所以 c_str() 够用。
    thesis_format_raw(sink, out.c_str());
  } catch (...) {
    // C 边界不抛异常：写不进去就是没写，调用方拿到的是截断的输出。
  }
}

extern "C" void thesis_json_sink_int(void *sink, int64_t value) noexcept {
  if (!sink) return;
  char buffer[24];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  if (result.ec != std::errc{}) return;
  if (result.ptr >= buffer + sizeof(buffer)) return;
  *result.ptr = '\0';
  thesis_format_raw(sink, buffer);
}

extern "C" void thesis_json_sink_bool(void *sink, int64_t value) noexcept {
  if (!sink) return;
  thesis_format_raw(sink, value != 0 ? "true" : "false");
}

extern "C" void thesis_json_sink_double(void *sink, double value) noexcept {
  if (!sink) return;
  if (!std::isfinite(value)) {
    // JSON 没有 NaN / Infinity；写成 null 是唯一能保持输出合法的选择。
    thesis_format_raw(sink, "null");
    return;
  }
  thesis_format_float(sink, value);
}

extern "C" void thesis_json_sink_raw(void *sink, const char *text) noexcept {
  if (!sink || !text) return;
  thesis_format_raw(sink, text);
}
