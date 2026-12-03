// 版本号与区间的判定（`semver.h`）。
//
// 这一层是「`thesis add --version '^1.2'` 挑哪个 tag」的唯一依据，而它此前
// **零测试** —— 202 行核心逻辑没有任何一条断言。这里把 `semver.h` 顶部那张
// 语法表逐条钉住，包括它明确**不做**的几件事（预发布不参与匹配、`1.2` 不是
// 合法版本号）。
//
// 为什么不用 `.ths` 的 example：这些函数在 C++ 侧、只在 `thesis add` 里被调用，
// 语言层看不见它们。example 钉住的是「语言内部的规格」，这里是工具内部的规格。

#include <cstdio>
#include <string>
#include <vector>

#include "thesis/semver.h"

namespace {

int failures = 0;

void require(bool condition, const std::string &what) {
  if (condition) return;
  std::printf("  FAIL %s\n", what.c_str());
  ++failures;
}

using thesis::compareSemVer;
using thesis::highestSatisfying;
using thesis::parseSemVer;
using thesis::SemVer;
using thesis::validVersionRange;
using thesis::versionSatisfies;

/// `parseSemVer` 成功并把三段读对。
void parsesVersions() {
  SemVer v;
  require(parseSemVer("1.2.3", v) && v.major == 1 && v.minor == 2 && v.patch == 3 && v.pre.empty(),
          "1.2.3 解析成 1/2/3");
  require(parseSemVer("v1.2.3", v) && v.major == 1, "v 前缀等价");
  require(parseSemVer("V2.0.0", v) && v.major == 2, "大写 V 也接受");
  require(parseSemVer("0.0.0", v) && v.major == 0 && v.minor == 0 && v.patch == 0, "0.0.0 合法");
  require(parseSemVer("10.20.30", v) && v.minor == 20, "多位数");

  // 缺位补零只在**区间**里成立；版本号本身必须三段。
  require(!parseSemVer("1.2", v), "1.2 不是合法版本号");
  require(!parseSemVer("1", v), "1 不是合法版本号");
  require(!parseSemVer("", v), "空串不是版本号");
  require(!parseSemVer("1.2.3.4", v), "四段不是版本号");
  require(!parseSemVer("a.b.c", v), "非数字不是版本号");
  require(!parseSemVer("1.2.3-", v), "空的预发布后缀不合法");

  require(parseSemVer("1.2.3-beta.1", v) && v.pre == "beta.1", "预发布后缀被保留");
  require(!parseSemVer("1.2.3-be@ta", v), "预发布里的非法字符被拒");
}

/// 排序：先三段，再「稳定版 > 预发布」。
void comparesVersions() {
  const auto cmp = [](const char *a, const char *b) {
    SemVer left, right;
    if (!parseSemVer(a, left) || !parseSemVer(b, right)) return 99;
    return compareSemVer(left, right);
  };
  require(cmp("1.2.3", "1.2.3") == 0, "同号相等");
  require(cmp("1.2.3", "1.2.4") == -1, "补丁位");
  require(cmp("1.3.0", "1.2.9") == 1, "次版本优先于补丁");
  require(cmp("2.0.0", "1.99.99") == 1, "主版本优先");
  require(cmp("1.2.3", "1.2.3-beta") == 1, "稳定版高于同号预发布");
}

void validatesRanges() {
  std::string error;
  const char *good[] = {"1.2.3", "^1.2.3", "^0.3.1", "^0.0.2", "~1.2.3", ">=1.0 <2.0", "*",
                        "^1",      "~1.2",     "=1.2.3", ">1.0.0",    "<=2.0.0"};
  for (const char *range : good) {
    error.clear();
    require(validVersionRange(range, error), std::string("合法区间: ") + range + " " + error);
  }
  const char *bad[] = {"", "^^1", "1.2.3.4", ">=", "^", "abc", "1..2", "~"};
  for (const char *range : bad) {
    error.clear();
    require(!validVersionRange(range, error), std::string("非法区间被拒: ") + range);
    require(!error.empty(), std::string("非法区间要有原因: ") + range);
  }
}

/// 语法表里每一条的边界，逐条钉住。
void satisfiesRanges() {
  const auto hits = [](const char *version, const char *range) {
    SemVer v;
    if (!parseSemVer(version, v)) return false;
    return versionSatisfies(v, range);
  };

  // 精确
  require(hits("1.2.3", "1.2.3"), "精确命中");
  require(!hits("1.2.4", "1.2.3"), "精确不命中");

  // ^1.2.3 = >=1.2.3 <2.0.0
  require(hits("1.2.3", "^1.2.3"), "下界命中");
  require(hits("1.9.9", "^1.2.3"), "主版本内");
  require(!hits("2.0.0", "^1.2.3"), "上界排除");
  require(!hits("1.2.2", "^1.2.3"), "低于下界");

  // ^0.3.1 = >=0.3.1 <0.4.0（0.x 的次版本可能破坏兼容）
  require(hits("0.3.1", "^0.3.1"), "0.x 下界");
  require(hits("0.3.9", "^0.3.1"), "0.x 次版本内");
  require(!hits("0.4.0", "^0.3.1"), "0.x 上界");

  // ^0.0.2 = >=0.0.2 <0.0.3（0.0.x 只有补丁位可动）
  require(hits("0.0.2", "^0.0.2"), "0.0.x 下界");
  require(!hits("0.0.3", "^0.0.2"), "0.0.x 上界");

  // ~1.2.3 = >=1.2.3 <1.3.0
  require(hits("1.2.9", "~1.2.3"), "~ 次版本内");
  require(!hits("1.3.0", "~1.2.3"), "~ 上界");
  require(!hits("1.2.2", "~1.2.3"), "~ 下界");

  // 空格分隔是 AND
  require(hits("1.5.0", ">=1.0 <2.0"), "区间内");
  require(!hits("2.0.0", ">=1.0 <2.0"), "上界排除");
  require(!hits("0.9.0", ">=1.0 <2.0"), "下界排除");

  // * 与省略位
  require(hits("9.9.9", "*"), "* 命中一切");
  require(hits("1.5.0", "^1"), "^1 = <2.0.0");
  require(!hits("2.0.0", "^1"), "^1 排除 2.x");
  require(hits("1.2.9", "~1.2"), "~1.2 = <1.3.0");
  require(!hits("1.3.0", "~1.2"), "~1.2 上界");

  // 预发布**不参与匹配**（设计稿明确划出去的那条）
  require(!hits("1.2.3-beta.1", "^1.2.3"), "预发布不参与匹配");
  require(!hits("1.2.3-beta.1", "*"), "预发布连 * 都不命中");

  // 非法区间一律 false（调用方先用 validVersionRange 验）
  require(!hits("1.2.3", "^^1"), "非法区间给 false");
}

void picksHighest() {
  std::vector<SemVer> all;
  for (const char *text : {"1.0.0", "1.2.0", "1.10.0", "2.0.0", "1.2.3-beta"}) {
    SemVer v;
    if (parseSemVer(text, v)) all.push_back(v);
  }
  const SemVer *best = highestSatisfying(all, "^1.0.0");
  require(best != nullptr && best->minor == 10 && best->patch == 0,
          "^1.0.0 选 1.10.0（不是 1.2.0 —— 按数值比，不按字典序）");

  const SemVer *two = highestSatisfying(all, ">=1.0.0");
  require(two != nullptr && two->major == 2, ">=1.0.0 选 2.0.0");

  const SemVer *none = highestSatisfying(all, "^3.0.0");
  require(none == nullptr, "没有满足时给 nullptr");

  const std::vector<SemVer> onlyPre = [] {
    std::vector<SemVer> out;
    SemVer v;
    if (parseSemVer("1.0.0-rc.1", v)) out.push_back(v);
    return out;
  }();
  require(highestSatisfying(onlyPre, "*") == nullptr, "只有预发布时 * 也选不出来");
}

}  // namespace

int main() {
  parsesVersions();
  comparesVersions();
  validatesRanges();
  satisfiesRanges();
  picksHighest();
  if (failures == 0) std::printf("semver: 版本号、区间与选择全部通过\n");
  return failures == 0 ? 0 : 1;
}