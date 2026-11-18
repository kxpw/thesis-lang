// 路径匹配（ROADMAP 7.6）的运行期实现。设计见 specs/automation-design.md §2。
//
// 三件事在这里落地，理由在设计稿：
//   1. **码点级**，不是字节级：`?` 匹配一个字符，`path_match("?", "汉")` 是 true。
//   2. **`/` 和 `\` 在所有平台上都是分隔符**。这是文本操作，不是文件系统操作；
//      例子必须与平台无关（ROADMAP §1.2）。
//   3. **一条回退链**：`*` / `**` 都只记住最近一个星号，失配时只把「路径那边」
//      往前推一格。空间 O(模式长 + 路径长)，最坏时间 O(模式长 × 路径长)。
//      不做正则引擎那种回溯表 —— 7.6 要匹配的是目录名。
//
// `**` 的语义就是「任意个字符，分隔符也算」这一条字面意思，**不是** gitignore 的
// 「零层或多层目录」：`a/**/b` 匹配 `a/x/b`、`a/x/y/b`，但**不**匹配 `a/b`
// （那需要 `**` 匹配空、然后 `/` 自己匹配上 `/` —— 中间还少一个分隔符）。
// 这一条写进 docs/automation.md 的例子，因为它是最容易被误读的一条。

#include "path_match.h"

#include <cstdint>
#include <string>
#include <vector>

#include "memory.h"

namespace {

/// 一个匹配单元。`*` / `**` 是星号，`?` 是任意一个非分隔符码点，其余是字面量。
enum class Kind { Literal, AnyOne, Star, DoubleStar };

struct Token {
  Kind kind;
  uint32_t cp;  // 只有 Literal 用
};

bool isSeparator(uint32_t cp) noexcept { return cp == '/' || cp == '\\'; }

/// UTF-8 解码成一个码点序列。非法字节按**各自一个码点**处理，与
/// `thesis_text_len` 的 `cpWidth` 同一套规则（那边非法首字节宽 1），
/// 所以「长度」和「能匹配几个 `?`」在这门语言里永远是同一个数。
void decodeCodepoints(const void *text, std::vector<uint32_t> &out) {
  const char *s = thesis_text_data(text);
  const int64_t n = thesis_text_byte_length(text);
  out.reserve(static_cast<size_t>(n));
  int64_t i = 0;
  while (i < n) {
    const auto b = static_cast<unsigned char>(s[i]);
    int64_t extra = 0;
    uint32_t cp = b;
    if (b < 0x80) {
      extra = 0;
      cp = b;
    } else if ((b & 0xE0) == 0xC0) {
      extra = 1;
      cp = b & 0x1Fu;
    } else if ((b & 0xF0) == 0xE0) {
      extra = 2;
      cp = b & 0x0Fu;
    } else if ((b & 0xF8) == 0xF0) {
      extra = 3;
      cp = b & 0x07u;
    } else {
      out.push_back(b);  // 非法首字节：各自一个码点
      ++i;
      continue;
    }
    bool ok = i + extra < n;
    for (int64_t k = 1; ok && k <= extra; ++k) {
      const auto t = static_cast<unsigned char>(s[i + k]);
      if ((t & 0xC0) != 0x80) {
        ok = false;
        break;
      }
      cp = (cp << 6) | (t & 0x3Fu);
    }
    if (!ok) {
      out.push_back(b);  // 截断的序列：首字节自己一个码点
      ++i;
      continue;
    }
    out.push_back(cp);
    i += extra + 1;
  }
}

/// 把模式切成一串 Token。`**` 必须先于 `*` 判，否则第二个 `*` 会被当成
/// 单星号、`**` 的「跨分隔符」就丢了。
void tokenize(const std::vector<uint32_t> &pattern, std::vector<Token> &out) {
  out.reserve(pattern.size());
  for (size_t i = 0; i < pattern.size(); ++i) {
    const uint32_t cp = pattern[i];
    if (cp == '*') {
      if (i + 1 < pattern.size() && pattern[i + 1] == '*') {
        out.push_back(Token{Kind::DoubleStar, 0});
        ++i;
      } else {
        out.push_back(Token{Kind::Star, 0});
      }
      continue;
    }
    if (cp == '?') {
      out.push_back(Token{Kind::AnyOne, 0});
      continue;
    }
    out.push_back(Token{Kind::Literal, cp});
  }
}

}  // namespace

extern "C" int64_t thesis_path_match(const void *pattern, const void *path) noexcept {
  std::vector<uint32_t> patternCps;
  std::vector<uint32_t> pathCps;
  std::vector<Token> tokens;
  decodeCodepoints(pattern, patternCps);
  decodeCodepoints(path, pathCps);
  tokenize(patternCps, tokens);

  const size_t m = tokens.size();
  const size_t n = pathCps.size();
  constexpr size_t kNone = static_cast<size_t>(-1);

  size_t i = 0;          // pattern token 下标
  size_t j = 0;          // path 码点下标
  size_t starToken = kNone;  // 最近一个星号的 token 下标
  size_t starJ = 0;          // 那个星号当前已吃到的路径位置
  bool starCrosses = false;  // 那个星号能不能跨分隔符（`**` 能，`*` 不能）

  while (j < n) {
    if (i < m) {
      const Token &token = tokens[i];
      if (token.kind == Kind::Star || token.kind == Kind::DoubleStar) {
        starToken = i;
        starJ = j;
        starCrosses = token.kind == Kind::DoubleStar;
        ++i;
        continue;
      }
      if (token.kind == Kind::AnyOne) {
        if (!isSeparator(pathCps[j])) {
          ++i;
          ++j;
          continue;
        }
      } else if (token.cp == pathCps[j] ||
                 // 分隔符在模式与路径之间**互换**：模式里的 `\` 匹配路径里的 `/`，
                 // 反之亦然。这是「两个分隔符都不是平台相关的」的另一半 ——
                 // 只让 `*` 认得它们、却让字面量分平台，等于模式还是分平台的。
                 (isSeparator(token.cp) && isSeparator(pathCps[j]))) {
        ++i;
        ++j;
        continue;
      }
    }
    // 失配：让最近那个星号多吃一个码点，再从它后面重试。
    if (starToken != kNone) {
      // `*` 不能跨分隔符。走到分隔符就说明「再吃也没有意义」——
      // 吃掉它会越过这一层，而单星号的定义就是不许越过。
      if (!starCrosses && isSeparator(pathCps[starJ])) return 0;
      ++starJ;
      j = starJ;
      i = starToken + 1;
      continue;
    }
    return 0;
  }

  // 路径吃完了：模式剩下的必须全是星号（它们可以匹配空）。
  while (i < m && (tokens[i].kind == Kind::Star || tokens[i].kind == Kind::DoubleStar)) ++i;
  return i == m ? 1 : 0;
}