// 正则三内建的运行期实现：解析 → Thompson 构造 → Pike VM。
//
// 为什么没有回溯：`(a*)*b` 这类模式在回溯引擎上对 10 万字符输入是指数级的
// （ReDoS），而 example 必须确定。Pike VM 每一步只保留「程序里每条指令一个
// 线程」，同一条指令在同一个输入位置不可能有两条线程 —— 这就是线性时间的
// 全部理由（时间 O(n·m)，每个线程自带一份捕获槽，所以再乘捕获组数这个常量）。
//
// 分三层，各自只认一层的事实：
//   1. 解析：码点序列 → AST（`Node`）。不认识的构造在这里就抛 `PatternError`，
//      带码点下标 —— 语义错在解析期暴露，不在匹配期猜。
//   2. 构造：AST → 指令数组（`Program`）。向后发射（`emit(node, next)`），
//      `Split.x` 是**优先**分支，`Split.y` 是备选；优先级决定 `a|ab` 取 `a`、
//      `a*` 取最长（和回溯引擎的左优先语义一致）。
//   3. 执行：Pike VM。`visited` 按「代」去重；遇到 `Match` 就丢掉比它优先级低的
//      待处理分支，于是记录下来的总是「当前位置上优先级最高的那个匹配」。

#include "regex.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "memory.h"
#include "trap.h"

namespace {

[[noreturn]] void fail(const char *message) noexcept {
  (void)message;
  thesis_trap("运行时内部错误", nullptr, 0, nullptr);
}

template <class F> auto boundary(F f) noexcept -> decltype(f()) {
  try {
    return f();
  } catch (...) {
    fail("regex operation failed");
  }
}

/* ==================================================================== */
/* 边界：码点解码                                                       */
/* ==================================================================== */

/// 一个码点的字节宽度；非法首字节按 1（和 `thesis_text_len` 的 `cpWidth` 一致）。
int64_t cpWidth(const char *s, int64_t i, int64_t n) noexcept {
  const auto b = static_cast<unsigned char>(s[i]);
  auto cont = [&](int64_t at) { return at < n && (static_cast<unsigned char>(s[at]) & 0xc0) == 0x80; };
  if (b < 0x80) return 1;
  if ((b & 0xe0) == 0xc0 && cont(i + 1)) return 2;
  if ((b & 0xf0) == 0xe0 && cont(i + 1) && cont(i + 2)) return 3;
  if ((b & 0xf8) == 0xf0 && cont(i + 1) && cont(i + 2) && cont(i + 3)) return 4;
  return 1;
}

/// 把一段字节按码点解码，同时记下每个码点下标的字节偏移（末尾多一项 = 总长）。
/// 非法字节给一个 U+FFFD、宽度 1 —— 和 `text_ops.cpp` 的 `decode` 逐条一致，
/// 否则「正则的码点下标」和 `text_slice` 的码点下标会在坏输入上错开。
void decodeText(const char *s, int64_t n, std::vector<uint32_t> &cps,
                std::vector<int64_t> &byteOffsets) {
  cps.clear();
  byteOffsets.clear();
  cps.reserve(static_cast<size_t>(n));
  byteOffsets.reserve(static_cast<size_t>(n) + 1);
  for (int64_t i = 0; i < n;) {
    byteOffsets.push_back(i);
    const auto b = static_cast<unsigned char>(s[i]);
    const int64_t width = cpWidth(s, i, n);
    uint32_t cp = 0xFFFD;
    if (b < 0x80) cp = b;
    else if (width == 2) cp = ((b & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
    else if (width == 3) cp = ((b & 0x0F) << 12) |
                             ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                             (static_cast<unsigned char>(s[i + 2]) & 0x3F);
    else if (width == 4) cp = ((b & 0x07) << 18) |
                              ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                              ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                              (static_cast<unsigned char>(s[i + 3]) & 0x3F);
    if (width == 2 && cp < 0x80) cp = 0xFFFD;
    if (width == 3 && cp < 0x800) cp = 0xFFFD;
    if (width == 4 && cp < 0x10000) cp = 0xFFFD;
    if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
    if (cp > 0x10FFFF) cp = 0xFFFD;
    cps.push_back(cp);
    i += width;
  }
  byteOffsets.push_back(n);
}

/* ==================================================================== */
/* 解析                                                                 */
/* ==================================================================== */

/// 解析失败的出口：`at` 是第一个看不懂的字符的**码点**下标。
struct PatternError {
  int64_t at;
};

// 上限写死并写进文档：超过就报 InvalidPattern，而不是让编译期/运行期
// 去猜「多大算太大」。这些数字远高于手写正则的规模。
constexpr size_t kMaxNodes = 20000;
constexpr size_t kMaxInsts = 20000;
constexpr size_t kMaxNesting = 200;
constexpr long long kMaxRepeat = 1000;
constexpr int kMaxGroups = 64;

struct CharClass {
  bool negated = false;
  std::vector<std::pair<uint32_t, uint32_t>> ranges;

  bool matches(uint32_t cp) const noexcept {
    bool inside = false;
    for (const auto &range : ranges) {
      if (cp >= range.first && cp <= range.second) {
        inside = true;
        break;
      }
    }
    return negated ? !inside : inside;
  }
  void add(uint32_t lo, uint32_t hi) { ranges.emplace_back(lo, hi); }
};

enum class NodeKind {
  Empty,
  Class,
  Concat,
  Alt,
  Star,
  Plus,
  Opt,
  Repeat,
  Group,
  Bol,
  Eol,
};

struct Node {
  NodeKind kind = NodeKind::Empty;
  int a = -1;
  int b = -1;
  int cls = -1;
  int group = 0;
  int min = 0;
  int max = -1;
  size_t pos = 0;
};

bool isDigitCp(uint32_t cp) noexcept { return cp >= '0' && cp <= '9'; }
bool isAsciiAlpha(uint32_t cp) noexcept {
  return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
}

/// 可以转义的 ASCII 标点：非字母、非数字、可打印。
bool isEscapablePunct(uint32_t cp) noexcept {
  return cp >= 0x20 && cp < 0x7F && !isDigitCp(cp) && !isAsciiAlpha(cp);
}

struct ParseResult {
  std::vector<Node> nodes;
  std::vector<CharClass> classes;
  int groups = 0;
  int root = -1;
};

class Parser {
 public:
  explicit Parser(const std::vector<uint32_t> &cps) : cps_(cps) {}

  int run() {
    root_ = parseAlt();
    if (i_ < cps_.size()) throw PatternError{static_cast<int64_t>(i_)};
    return root_;
  }
  int wrapWhole() {
    // `regex_match` = `^…$`。包一层断言，成功那一步再核对 [0, n]。
    const int bol = add(NodeKind::Bol, -1, -1, -1, 0, -1, i_);
    const int eol = add(NodeKind::Eol, -1, -1, -1, 0, -1, i_);
    const int tail = add(NodeKind::Concat, root_, eol, -1, 0, -1, i_);
    return add(NodeKind::Concat, bol, tail, -1, 0, -1, i_);
  }
  ParseResult take() {
    ParseResult out;
    out.nodes = std::move(nodes_);
    out.classes = std::move(classes_);
    out.groups = groups_;
    out.root = root_;
    return out;
  }

 private:
  int add(NodeKind kind, int a, int b, int cls, int group, int max, size_t pos) {
    if (nodes_.size() >= kMaxNodes) throw PatternError{static_cast<int64_t>(pos)};
    Node node;
    node.kind = kind;
    node.a = a;
    node.b = b;
    node.cls = cls;
    node.group = group;
    node.max = max;
    node.pos = pos;
    nodes_.push_back(std::move(node));
    return static_cast<int>(nodes_.size() - 1);
  }

  int addClass(CharClass cls, size_t pos) {
    if (classes_.size() >= kMaxNodes) throw PatternError{static_cast<int64_t>(pos)};
    classes_.push_back(std::move(cls));
    return add(NodeKind::Class, -1, -1, static_cast<int>(classes_.size() - 1), 0, -1, pos);
  }

  int addLiteral(uint32_t cp, size_t pos) {
    CharClass cls;
    cls.add(cp, cp);
    return addClass(std::move(cls), pos);
  }

  /// `\d` `\w` `\s` 的字符集。`\s` 只含 ASCII 空白（文档写明）。
  static CharClass escapeSet(uint32_t letter) {
    CharClass cls;
    switch (letter) {
      case 'd':
        cls.add('0', '9');
        break;
      case 'w':
        cls.add('0', '9');
        cls.add('A', 'Z');
        cls.add('a', 'z');
        cls.add('_', '_');
        break;
      default:  // 's'
        cls.add(0x09, 0x0D);
        cls.add(0x20, 0x20);
        break;
    }
    return cls;
  }

  /// 解析一个转义。返回时 `set` 为真表示它是一整个字符集（`\d` 之类），
  /// 否则 `cp` 是它代表的单个码点。
  struct Escape {
    bool isSet = false;
    CharClass set;
    uint32_t cp = 0;
  };

  Escape parseEscape() {
    const size_t slash = i_;
    ++i_;
    if (i_ >= cps_.size()) throw PatternError{static_cast<int64_t>(slash)};
    const uint32_t c = cps_[i_++];
    Escape out;
    switch (c) {
      case 'd':
      case 'w':
      case 's':
        out.isSet = true;
        out.set = escapeSet(c);
        return out;
      case 'n':
        out.cp = 0x0A;
        return out;
      case 't':
        out.cp = 0x09;
        return out;
      case 'r':
        out.cp = 0x0D;
        return out;
      default:
        if (isEscapablePunct(c)) {
          out.cp = c;
          return out;
        }
        // `\1` 反向引用、`\b` 边界、`\A`/`\z`/`\G`、`\uXXXX` 都落在这里：
        // 它们不是「慢」，而是这一版没有语义 —— 报错而不是猜。
        throw PatternError{static_cast<int64_t>(slash)};
    }
  }

  int parseAlt() {
    std::vector<int> branches;
    branches.push_back(parseConcat());
    while (i_ < cps_.size() && cps_[i_] == '|') {
      ++i_;
      branches.push_back(parseConcat());
    }
    int node = branches.back();
    for (size_t k = branches.size() - 1; k-- > 0;)
      node = add(NodeKind::Alt, branches[k], node, -1, 0, -1, i_);
    return node;
  }

  int parseConcat() {
    std::vector<int> parts;
    while (i_ < cps_.size() && cps_[i_] != '|' && cps_[i_] != ')') parts.push_back(parseRepeat());
    if (parts.empty()) return add(NodeKind::Empty, -1, -1, -1, 0, -1, i_);
    int node = parts.back();
    for (size_t k = parts.size() - 1; k-- > 0;)
      node = add(NodeKind::Concat, parts[k], node, -1, 0, -1, i_);
    return node;
  }

  static bool atQuantifier(uint32_t c) noexcept {
    return c == '*' || c == '+' || c == '?' || c == '{';
  }

  int parseRepeat() {
    const int atom = parseAtom();
    if (i_ >= cps_.size() || !atQuantifier(cps_[i_])) return atom;
    const size_t qpos = i_;
    const uint32_t c = cps_[i_];
    int result = atom;
    if (c == '*') {
      ++i_;
      result = add(NodeKind::Star, atom, -1, -1, 0, -1, qpos);
    } else if (c == '+') {
      ++i_;
      result = add(NodeKind::Plus, atom, -1, -1, 0, -1, qpos);
    } else if (c == '?') {
      ++i_;
      result = add(NodeKind::Opt, atom, -1, -1, 0, -1, qpos);
    } else {
      result = parseBrace(atom, qpos);
    }
    // `a**` / `a*{2}`：量词套量词不是「叠加」，是看不懂的结构。
    if (i_ < cps_.size() && atQuantifier(cps_[i_]))
      throw PatternError{static_cast<int64_t>(i_)};
    return result;
  }

  int parseBrace(int atom, size_t qpos) {
    ++i_;  // '{'
    auto digits = [&](long long &out) -> bool {
      const size_t start = i_;
      long long value = 0;
      while (i_ < cps_.size() && isDigitCp(cps_[i_])) {
        value = value * 10 + static_cast<long long>(cps_[i_] - '0');
        if (value > 1000000) value = 1000000;  // 饱和；下面按上限拒绝
        ++i_;
      }
      if (i_ == start) return false;
      out = value;
      return true;
    };
    long long lo = 0;
    long long hi = 0;
    if (!digits(lo)) throw PatternError{static_cast<int64_t>(qpos)};
    if (i_ < cps_.size() && cps_[i_] == ',') {
      ++i_;
      if (!digits(hi)) hi = -1;  // `{m,}` = 无穷
    } else {
      hi = lo;
    }
    if (i_ >= cps_.size() || cps_[i_] != '}') throw PatternError{static_cast<int64_t>(qpos)};
    ++i_;
    if (hi >= 0 && hi < lo) throw PatternError{static_cast<int64_t>(qpos)};
    if (lo > kMaxRepeat || hi > kMaxRepeat) throw PatternError{static_cast<int64_t>(qpos)};
    Node node;
    node.kind = NodeKind::Repeat;
    node.a = atom;
    node.min = static_cast<int>(lo);
    node.max = static_cast<int>(hi);
    node.pos = qpos;
    if (nodes_.size() >= kMaxNodes) throw PatternError{static_cast<int64_t>(qpos)};
    nodes_.push_back(std::move(node));
    return static_cast<int>(nodes_.size() - 1);
  }

  int parseClass() {
    const size_t startPos = i_;
    ++i_;  // '['
    CharClass cls;
    if (i_ < cps_.size() && cps_[i_] == '^') {
      cls.negated = true;
      ++i_;
    }
    bool first = true;
    bool closed = false;
    while (i_ < cps_.size()) {
      if (cps_[i_] == ']' && !first) {
        ++i_;
        closed = true;
        break;
      }
      first = false;
      // 一个元素：单码点（可能构成区间）或一个预定义集。
      bool single = false;
      uint32_t lo = 0;
      if (cps_[i_] == '\\') {
        const Escape esc = parseEscape();
        if (esc.isSet) {
          for (const auto &range : esc.set.ranges) cls.ranges.push_back(range);
        } else {
          single = true;
          lo = esc.cp;
        }
      } else {
        single = true;
        lo = cps_[i_++];
      }
      if (single) {
        if (i_ + 1 < cps_.size() && cps_[i_] == '-' && cps_[i_ + 1] != ']') {
          const size_t dashPos = i_;
          ++i_;  // '-'
          uint32_t hi = 0;
          bool hiOk = false;
          if (cps_[i_] == '\\') {
            const Escape esc = parseEscape();
            if (!esc.isSet) {
              hi = esc.cp;
              hiOk = true;
            }
          } else {
            hi = cps_[i_++];
            hiOk = true;
          }
          if (!hiOk) throw PatternError{static_cast<int64_t>(dashPos)};
          if (hi < lo) throw PatternError{static_cast<int64_t>(dashPos)};
          cls.add(lo, hi);
        } else {
          cls.add(lo, lo);
        }
      }
    }
    if (!closed) throw PatternError{static_cast<int64_t>(startPos)};
    if (cls.ranges.empty()) throw PatternError{static_cast<int64_t>(startPos)};
    return addClass(std::move(cls), startPos);
  }

  int parseAtom() {
    const size_t pos = i_;
    const uint32_t c = cps_[i_];
    switch (c) {
      case '(': {
        if (depth_ >= kMaxNesting) throw PatternError{static_cast<int64_t>(pos)};
        if (groups_ >= kMaxGroups) throw PatternError{static_cast<int64_t>(pos)};
        ++i_;
        // `(?:` / `(?=` / `(?!` / `(?<` / `(?P` —— 任何 `(?` 都是这一版不支持的。
        if (i_ < cps_.size() && cps_[i_] == '?') throw PatternError{static_cast<int64_t>(pos)};
        // 编号按**左括号出现的先后**：外层是 1，而不是等内层都解析完再编号
        // （那样 `((a)(b))` 会编成 3,1,2 —— 和所有引擎的约定相反）。
        const int group = ++groups_;
        ++depth_;
        const int inner = parseAlt();
        --depth_;
        if (i_ >= cps_.size() || cps_[i_] != ')') throw PatternError{static_cast<int64_t>(pos)};
        ++i_;
        Node node;
        node.kind = NodeKind::Group;
        node.a = inner;
        node.group = group;
        node.pos = pos;
        if (nodes_.size() >= kMaxNodes) throw PatternError{static_cast<int64_t>(pos)};
        nodes_.push_back(std::move(node));
        return static_cast<int>(nodes_.size() - 1);
      }
      case '[':
        return parseClass();
      case '.': {
        ++i_;
        // `.` = 除 `\n` 以为任意码点：用「取反 + 只装 \n」表达，不需要另开指令。
        CharClass cls;
        cls.negated = true;
        cls.add(0x0A, 0x0A);
        return addClass(std::move(cls), pos);
      }
      case '^':
        ++i_;
        return add(NodeKind::Bol, -1, -1, -1, 0, -1, pos);
      case '$':
        ++i_;
        return add(NodeKind::Eol, -1, -1, -1, 0, -1, pos);
      case '\\': {
        const Escape esc = parseEscape();
        if (esc.isSet) return addClass(esc.set, pos);
        return addLiteral(esc.cp, pos);
      }
      case '*':
      case '+':
      case '?':
      case '{':
        // 前面没有东西可重复。`{` 在原子位置也不当字面量：想匹配它写 `\{`。
        throw PatternError{static_cast<int64_t>(pos)};
      default:
        ++i_;
        return addLiteral(c, pos);
    }
  }

  const std::vector<uint32_t> &cps_;
  size_t i_ = 0;
  size_t depth_ = 0;
  int groups_ = 0;
  int root_ = -1;
  std::vector<Node> nodes_;
  std::vector<CharClass> classes_;
};

/* ==================================================================== */
/* 构造（Thompson）                                                     */
/* ==================================================================== */

enum class Op { Char, Split, Jump, Save, Bol, Eol, Match };

struct Inst {
  Op op = Op::Match;
  uint32_t cls = 0;
  int x = 0;
  int y = 0;
};

struct Program {
  std::vector<Inst> insts;
  std::vector<CharClass> classes;
  int entry = 0;
  int groups = 0;
  size_t capsAll = 0;
};

class Compiler {
 public:
  Compiler(const ParseResult &parsed) : nodes_(parsed.nodes), groups_(parsed.groups) {
    prog_.classes = parsed.classes;
  }

  Program build(int root) {
    const int match = push(Inst{Op::Match, 0, 0, 0});
    const int endSave = push(Inst{Op::Save, 0, 1, match});
    const int body = emit(root, endSave);
    prog_.entry = push(Inst{Op::Save, 0, 0, body});
    prog_.groups = groups_;
    prog_.capsAll = static_cast<size_t>(2 * (groups_ + 1));
    return std::move(prog_);
  }

 private:
  int push(const Inst &inst) {
    if (prog_.insts.size() >= kMaxInsts) throw PatternError{-1};
    prog_.insts.push_back(inst);
    return static_cast<int>(prog_.insts.size() - 1);
  }

  int emitStar(int child, int next) {
    const int split = push(Inst{Op::Split, 0, 0, next});
    const int body = emit(child, split);
    prog_.insts[split].x = body;
    return split;
  }
  int emitPlus(int child, int next) {
    const int split = push(Inst{Op::Split, 0, 0, next});
    const int body = emit(child, split);
    prog_.insts[split].x = body;
    return body;
  }
  int emitOpt(int child, int next) {
    const int body = emit(child, next);
    return push(Inst{Op::Split, 0, body, next});
  }

  int emit(int nodeIdx, int next) {
    const Node &node = nodes_[static_cast<size_t>(nodeIdx)];
    if (prog_.insts.size() >= kMaxInsts) throw PatternError{static_cast<int64_t>(node.pos)};
    switch (node.kind) {
      case NodeKind::Empty:
        return next;
      case NodeKind::Class:
        return push(Inst{Op::Char, static_cast<uint32_t>(node.cls), 0, next});
      case NodeKind::Concat: {
        // 右嵌套的链，递归深度和字面量长度成正比 —— 一条长字面量会把编译栈
        // 打穿。这里迭代展开：先发最右边的续接，再从右往左逐段接上。
        std::vector<int> chain;
        int cursor = nodeIdx;
        while (nodes_[static_cast<size_t>(cursor)].kind == NodeKind::Concat) {
          chain.push_back(nodes_[static_cast<size_t>(cursor)].a);
          cursor = nodes_[static_cast<size_t>(cursor)].b;
        }
        int cont = emit(cursor, next);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) cont = emit(*it, cont);
        return cont;
      }
      case NodeKind::Alt: {
        // 左嵌套的链（`a|b|c`），同样迭代展开。`branches` 从最后一个备选
        // 排到第一个；从后往前接，于是第一个分支拿到最高优先级。
        std::vector<int> branches;
        int cursor = nodeIdx;
        while (nodes_[static_cast<size_t>(cursor)].kind == NodeKind::Alt) {
          branches.push_back(nodes_[static_cast<size_t>(cursor)].b);
          cursor = nodes_[static_cast<size_t>(cursor)].a;
        }
        branches.push_back(cursor);
        int cont = next;
        // 先接最后一个备选，第一个备选最后接 —— 它排在最外层，
        // 于是 `Split.x` 指向它，优先级最高（和回溯引擎一致）。
        for (int branch : branches) {
          const int x = emit(branch, next);
          cont = push(Inst{Op::Split, 0, x, cont});
        }
        return cont;
      }
      case NodeKind::Star:
        return emitStar(node.a, next);
      case NodeKind::Plus:
        return emitPlus(node.a, next);
      case NodeKind::Opt:
        return emitOpt(node.a, next);
      case NodeKind::Group: {
        const int saveEnd = push(Inst{Op::Save, 0, 2 * node.group + 1, next});
        const int body = emit(node.a, saveEnd);
        return push(Inst{Op::Save, 0, 2 * node.group, body});
      }
      case NodeKind::Bol:
        return push(Inst{Op::Bol, 0, 0, next});
      case NodeKind::Eol:
        return push(Inst{Op::Eol, 0, 0, next});
      case NodeKind::Repeat: {
        int cont = next;
        if (node.max < 0) {
          // {m,}：m == 0 就是 `*`，否则是「m-1 份 + 一份 `+`」。
          cont = node.min == 0 ? emitStar(node.a, cont) : emitPlus(node.a, cont);
          for (int k = 1; k < node.min; ++k) cont = emit(node.a, cont);
          return cont;
        }
        // {m,n}：先 n-m 份可选的（从后往前接），再接 m 份必选的。
        for (int k = node.min; k < node.max; ++k) cont = emitOpt(node.a, cont);
        for (int k = 0; k < node.min; ++k) cont = emit(node.a, cont);
        return cont;
      }
    }
    return next;
  }

  const std::vector<Node> &nodes_;
  int groups_ = 0;
  Program prog_;
};

bool compilePattern(const std::vector<uint32_t> &cps, bool whole, Program &out,
                    int64_t &errAt) {
  try {
    Parser parser(cps);
    int root = parser.run();
    if (whole) root = parser.wrapWhole();
    ParseResult parsed = parser.take();
    parsed.root = root;
    Compiler compiler(parsed);
    out = compiler.build(root);
    return true;
  } catch (const PatternError &error) {
    // 指令数上限只在构造期才知道超了，那时没有「哪个字符」可指 —— 归到模式
    // 开头（0），保证 `at` 永远是合法的码点下标。
    errAt = error.at < 0 ? 0 : error.at;
    return false;
  }
}

/* ==================================================================== */
/* 执行（Pike VM）                                                      */
/* ==================================================================== */

struct Thread {
  int32_t pc;
  int64_t caps;
};

class Vm {
 public:
  struct Outcome {
    bool ok = false;
    int64_t start = 0;
    int64_t end = 0;
    std::vector<int64_t> caps;
  };

  Vm(const Program &prog, const std::vector<uint32_t> &text)
      : prog_(prog), text_(text), n_(static_cast<int64_t>(text.size())),
        capsAll_(prog.capsAll), visited_(prog.insts.size(), 0), gen_(1) {}

  /// 从 `from` 起找第一个匹配（`from` 之后的位置都可以起步；`^` 仍只认 0）。
  bool search(int64_t from, Outcome &out) {
    found_ = false;
    clist_.clear();
    cpool_.clear();
    const int64_t begin = from < 0 ? 0 : from;
    for (int64_t pos = begin; pos <= n_; ++pos) {
      nextGen();
      matchSeen_ = false;
      list_ = &clist_;
      pool_ = &cpool_;
      if (!found_) {
        const int64_t base = static_cast<int64_t>(cpool_.size());
        cpool_.resize(cpool_.size() + capsAll_, -1);
        addThread(prog_.entry, base, pos);
      }
      if (pos == n_) break;
      nlist_.clear();
      npool_.clear();
      nextGen();
      matchSeen_ = false;
      list_ = &nlist_;
      pool_ = &npool_;
      for (const Thread &thread : clist_) {
        if (matchSeen_) break;  // 剩下的线程优先级都更低
        const Inst &inst = prog_.insts[static_cast<size_t>(thread.pc)];
        if (inst.op != Op::Char) continue;
        if (!prog_.classes[inst.cls].matches(text_[static_cast<size_t>(pos)])) continue;
        // 线程的捕获槽下标是**上一代**那个池里的；先拷进本代的池，
        // 否则闭包里的 Save 会从错误的池里读（同一个下标，不同的数组）。
        const int64_t base = copyCapsFrom(cpool_, thread.caps);
        addThread(inst.y, base, pos + 1);
      }
      clist_.swap(nlist_);
      cpool_.swap(npool_);
      if (clist_.empty() && found_) break;
    }
    if (!found_) return false;
    out.ok = true;
    out.start = foundStart_;
    out.end = foundEnd_;
    out.caps = foundCaps_;
    return true;
  }

 private:
  void nextGen() {
    if (++gen_ == 0) {
      std::fill(visited_.begin(), visited_.end(), 0);
      gen_ = 1;
    }
  }

  int64_t copyCaps(int64_t src) {
    const int64_t base = static_cast<int64_t>(pool_->size());
    pool_->resize(pool_->size() + capsAll_, -1);
    std::memcpy(pool_->data() + base, pool_->data() + src, capsAll_ * sizeof(int64_t));
    return base;
  }

  /// 从指定的池拷一份捕获槽到当前池（跨代步进时用）。
  int64_t copyCapsFrom(const std::vector<int64_t> &source, int64_t src) {
    const int64_t base = static_cast<int64_t>(pool_->size());
    pool_->resize(pool_->size() + capsAll_, -1);
    std::memcpy(pool_->data() + base, source.data() + src, capsAll_ * sizeof(int64_t));
    return base;
  }

  void addThread(int pc, int64_t capsBase, int64_t pos) {
    // 这一代已经有匹配时，后来加进来的线程优先级更低 —— 它们不可能改写
    // 已经记下的结果，直接不进列表（这是「左优先」的落点）。
    if (matchSeen_) return;
    struct Item {
      int32_t pc;
      int64_t caps;
    };
    std::vector<Item> stack;
    stack.push_back(Item{static_cast<int32_t>(pc), capsBase});
    while (!stack.empty()) {
      const Item item = stack.back();
      stack.pop_back();
      const size_t at = static_cast<size_t>(item.pc);
      if (visited_[at] == gen_) continue;
      visited_[at] = gen_;
      const Inst &inst = prog_.insts[at];
      switch (inst.op) {
        case Op::Jump:
          stack.push_back(Item{static_cast<int32_t>(inst.y), item.caps});
          break;
        case Op::Split:
          // 先压 y 再压 x：x 是优先分支，后进先出保证它先被展开。
          stack.push_back(Item{static_cast<int32_t>(inst.y), item.caps});
          stack.push_back(Item{static_cast<int32_t>(inst.x), item.caps});
          break;
        case Op::Save: {
          const int64_t base = copyCaps(item.caps);
          (*pool_)[static_cast<size_t>(base) + static_cast<size_t>(inst.x)] = pos;
          stack.push_back(Item{static_cast<int32_t>(inst.y), base});
          break;
        }
        case Op::Bol:
          if (pos == 0) stack.push_back(Item{static_cast<int32_t>(inst.y), item.caps});
          break;
        case Op::Eol:
          if (pos == n_) stack.push_back(Item{static_cast<int32_t>(inst.y), item.caps});
          break;
        case Op::Char:
          list_->push_back(Thread{static_cast<int32_t>(at), item.caps});
          break;
        case Op::Match:
          if (!matchSeen_) {
            // 已经进列表的线程都比它优先，保留；栈里剩下的是备选分支，
            // 全部比它低优先级 —— 直接丢掉。
            matchSeen_ = true;
            found_ = true;
            foundEnd_ = pos;
            foundStart_ = (*pool_)[static_cast<size_t>(item.caps)];
            foundCaps_.assign(pool_->begin() + item.caps,
                              pool_->begin() + item.caps + static_cast<int64_t>(capsAll_));
          }
          stack.clear();
          break;
      }
    }
  }

  const Program &prog_;
  const std::vector<uint32_t> &text_;
  int64_t n_;
  size_t capsAll_;
  std::vector<Thread> clist_;
  std::vector<Thread> nlist_;
  std::vector<int64_t> cpool_;
  std::vector<int64_t> npool_;
  std::vector<int32_t> visited_;
  uint32_t gen_;
  bool matchSeen_ = false;
  bool found_ = false;
  int64_t foundStart_ = 0;
  int64_t foundEnd_ = 0;
  std::vector<int64_t> foundCaps_;
  std::vector<Thread> *list_ = nullptr;
  std::vector<int64_t> *pool_ = nullptr;
};

/* ==================================================================== */
/* 等长切片的字节视图                                                   */
/* ==================================================================== */

struct TextBytes {
  const char *data = nullptr;
  int64_t length = 0;
};

TextBytes bytesOf(const void *text) {
  TextBytes out;
  out.data = thesis_text_data(text);
  out.length = thesis_text_byte_length(text);
  return out;
}

}  // namespace

extern "C" int64_t thesis_regex_match_raw(const void *pattern, const void *text,
                                          int64_t *at) noexcept {
  if (at) *at = 0;
  return boundary([&]() -> int64_t {
    const TextBytes pat = bytesOf(pattern);
    const TextBytes hay = bytesOf(text);
    std::vector<uint32_t> patCps, hayCps;
    std::vector<int64_t> patOffsets, hayOffsets;
    decodeText(pat.data, pat.length, patCps, patOffsets);
    decodeText(hay.data, hay.length, hayCps, hayOffsets);
    Program prog;
    int64_t errAt = 0;
    if (!compilePattern(patCps, /*whole=*/true, prog, errAt)) {
      if (at) *at = errAt;
      return static_cast<int64_t>(-1);
    }
    Vm vm(prog, hayCps);
    Vm::Outcome out;
    if (!vm.search(0, out)) return static_cast<int64_t>(0);
    const int64_t total = static_cast<int64_t>(hayCps.size());
    return out.start == 0 && out.end == total ? static_cast<int64_t>(1) : static_cast<int64_t>(0);
  });
}

extern "C" int64_t thesis_regex_find_raw(const void *pattern, const void *text, int64_t *start,
                                         int64_t *end, void **groups, uint32_t heap_type,
                                         int64_t *at) noexcept {
  if (at) *at = 0;
  if (groups) *groups = nullptr;
  return boundary([&]() -> int64_t {
    const TextBytes pat = bytesOf(pattern);
    const TextBytes hay = bytesOf(text);
    std::vector<uint32_t> patCps, hayCps;
    std::vector<int64_t> patOffsets, hayOffsets;
    decodeText(pat.data, pat.length, patCps, patOffsets);
    decodeText(hay.data, hay.length, hayCps, hayOffsets);
    Program prog;
    int64_t errAt = 0;
    if (!compilePattern(patCps, /*whole=*/false, prog, errAt)) {
      if (at) *at = errAt;
      return static_cast<int64_t>(-1);
    }
    Vm vm(prog, hayCps);
    Vm::Outcome out;
    if (!vm.search(0, out)) return static_cast<int64_t>(0);
    if (start) *start = out.start;
    if (end) *end = out.end;
    if (groups) {
      const int count = prog.groups;
      void *list = thesis_list_alloc(heap_type, count, static_cast<int64_t>(sizeof(void *)));
      auto *payload = static_cast<ThesisListPayload *>(list);
      auto **slots = reinterpret_cast<void **>(reinterpret_cast<char *>(list) +
                                               sizeof(ThesisListPayload));
      for (int i = 0; i < count; ++i) {
        int64_t from = out.caps[static_cast<size_t>(2 * (i + 1))];
        int64_t to = out.caps[static_cast<size_t>(2 * (i + 1) + 1)];
        if (from < 0 || to < 0 || to < from) {
          from = 0;
          to = 0;
        }
        const int64_t fromByte = hayOffsets[static_cast<size_t>(from)];
        const int64_t toByte = hayOffsets[static_cast<size_t>(to)];
        slots[i] = thesis_text_from_utf8(hay.data + fromByte, toByte - fromByte);
        payload->count = i + 1;
      }
      *groups = list;
    }
    return static_cast<int64_t>(1);
  });
}

extern "C" void *thesis_regex_replace_raw(const void *pattern, const void *text, const void *to,
                                          int64_t *at) noexcept {
  if (at) *at = 0;
  return boundary([&]() -> void * {
    const TextBytes pat = bytesOf(pattern);
    const TextBytes hay = bytesOf(text);
    const TextBytes repl = bytesOf(to);
    std::vector<uint32_t> patCps, hayCps;
    std::vector<int64_t> patOffsets, hayOffsets;
    decodeText(pat.data, pat.length, patCps, patOffsets);
    decodeText(hay.data, hay.length, hayCps, hayOffsets);
    Program prog;
    int64_t errAt = 0;
    if (!compilePattern(patCps, /*whole=*/false, prog, errAt)) {
      if (at) *at = errAt;
      return static_cast<void *>(nullptr);
    }
    const int64_t total = static_cast<int64_t>(hayCps.size());
    std::string out;
    out.reserve(static_cast<size_t>(hay.length));
    auto appendGroup = [&](const Vm::Outcome &match, int64_t group) {
      // 捕获槽布局：第 i 组占 2i / 2i+1（第 0 组就是整串匹配，占 0 / 1）。
      const size_t slot = static_cast<size_t>(2 * group);
      if (slot + 1 >= match.caps.size()) return;  // 超出捕获组数 → 空
      int64_t from = match.caps[slot];
      int64_t to = match.caps[slot + 1];
      if (from < 0 || to < 0 || to < from) return;
      const int64_t fromByte = hayOffsets[static_cast<size_t>(from)];
      const int64_t toByte = hayOffsets[static_cast<size_t>(to)];
      out.append(hay.data + fromByte, static_cast<size_t>(toByte - fromByte));
    };
    auto expand = [&](const Vm::Outcome &match) {
      for (size_t i = 0; i < static_cast<size_t>(repl.length);) {
        const char c = repl.data[i];
        if (c != '$' || i + 1 >= static_cast<size_t>(repl.length)) {
          out.push_back(c);
          ++i;
          continue;
        }
        const char next = repl.data[i + 1];
        if (next == '$') {
          out.push_back('$');
          i += 2;
        } else if (next >= '0' && next <= '9') {
          appendGroup(match, static_cast<int64_t>(next - '0'));
          i += 2;
        } else {
          // `$x` 不是引用：`$` 原样保留，`x` 下一轮照抄。
          out.push_back('$');
          ++i;
        }
      }
    };
    int64_t searchFrom = 0;
    int64_t copiedUpTo = 0;
    Vm vm(prog, hayCps);
    while (searchFrom <= total) {
      Vm::Outcome match;
      if (!vm.search(searchFrom, match)) break;
      const int64_t fromByte = hayOffsets[static_cast<size_t>(match.start)];
      const int64_t toByte = hayOffsets[static_cast<size_t>(match.end)];
      out.append(hay.data + copiedUpTo, static_cast<size_t>(fromByte - copiedUpTo));
      expand(match);
      copiedUpTo = toByte;
      if (match.end == match.start) {
        // 空匹配：替换完前进一个码点，否则会在这里原地不动。
        if (match.end >= total) {
          searchFrom = total + 1;
          break;
        }
        const int64_t nextByte = hayOffsets[static_cast<size_t>(match.end + 1)];
        out.append(hay.data + toByte, static_cast<size_t>(nextByte - toByte));
        copiedUpTo = nextByte;
        searchFrom = match.end + 1;
      } else {
        searchFrom = match.end;
      }
    }
    out.append(hay.data + copiedUpTo, static_cast<size_t>(hay.length - copiedUpTo));
    return thesis_text_from_utf8(out.data(), static_cast<int64_t>(out.size()));
  });
}
