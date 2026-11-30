// 版本号与区间（ROADMAP 4.2 的后半段：「版本求解」的第一步）。
//
// 这里只做**判定**，不做求解：给定一组已存在的版本和一个区间，回答「最高且
// 满足的是哪个」。求解（多个包的要求互相约束）要等注册表索引，这一层不掺进去。
//
// 语法是语义化版本的一个**子集**，故意小：
//
//   1.2.3            精确
//   v1.2.3           tag 上常见的前缀，等价于 1.2.3
//   ^1.2.3           >=1.2.3 且 <2.0.0（0.x 见下）
//   ^0.3.1           >=0.3.1 且 <0.4.0（0.x 的次版本可能破坏兼容）
//   ^0.0.2           >=0.0.2 且 <0.0.3（0.0.x 只有补丁位可动）
//   ~1.2.3           >=1.2.3 且 <1.3.0
//   >=1.0 <2.0       空格分隔的多个比较项，全部满足（AND）
//   *                任意
//
// **预发布版本（`1.2.3-beta.1`）一律不参与匹配**：它们的排序规则（SemVer §11）
// 会额外要求「区间里显式提到预发布」，那条规则在本项目还没有用例支撑，宁可不支持
// 也不假装支持。`thesis add --version` 因此只挑稳定版本。
#pragma once

#include <string>
#include <vector>

namespace thesis {

struct SemVer {
  int major = 0;
  int minor = 0;
  int patch = 0;
  std::string pre;  ///< 预发布后缀；空表示稳定版
};

/// 解析 `1.2.3` / `v1.2.3` / `1.2.3-beta.1`。缺位不补（`1.2` 不是合法版本号，
/// 那在**区间**里才有意义）。
bool parseSemVer(const std::string &text, SemVer &out);

/// -1 / 0 / 1。预发布按 SemVer §11 排序（稳定版 > 预发布）。
int compareSemVer(const SemVer &a, const SemVer &b);

/// 区间是否合法；不合法时把原因写进 `error`（直接给作者看的句子）。
bool validVersionRange(const std::string &range, std::string &error);

/// `version` 是否满足 `range`。区间不合法时返回 false（调用方先验）。
bool versionSatisfies(const SemVer &version, const std::string &range);

/// 从候选里挑最高且满足区间的那个；没有就返回 nullptr。
const SemVer *highestSatisfying(const std::vector<SemVer> &candidates,
                                const std::string &range);

}  // namespace thesis
