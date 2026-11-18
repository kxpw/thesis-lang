// 5.5 供应链：从公开签名里汇总一个包能从外部拿到哪些能力。
//
// 这一层不打印、不调度 git、不联网，只做两件事：
//   1. AST → 公开签名 → 能力集合（证据是「哪个函数要求的」）；
//   2. `thesis.toml` 包图 → 一份稳定的依赖节点列表（直接 + 传递，path + git）。
//
// 设计稿：specs/supply-chain-design.md。`thesis audit` 和 `thesis add` 的升级提示
// 读的是同一份结果，所以「audit 说 Fs、add 却没提示 Fs」这种事不会发生。
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "thesis/ast.h"

namespace thesis {

/* ---------- 公开签名（docs / api-diff / audit 共用） ---------- */

/// `List<Int>` / `Result<Int, IoError>` / `Fn<A> -> R` 的稳定文本。
std::string typeRefText(const TypeRef &t);

/// `pub fn name<T: Trait>(参数名: 类型, …) -> 返回类型`
///
/// 形参**名字在内**（人读证据要看得出是哪个参数）；默认值只记「有没有」，不记值。
/// `api-diff` 的签名身份就是这一串字节。
std::string functionSignature(const FnDecl &fn, bool isPublic);

/// 文件里有没有 `pub` 的 fn / enum / const。没有时按旧模块约定**全部导出**
/// （LANGUAGE.md §3.5）。
bool hasAnyPublic(const Program &program);

/* ---------- 能力集合 ---------- */

/// 一条证据：某个公开函数要求了这个能力。
struct CapabilityUse {
  std::string capability;  ///< Console / Fs / Env / Clock / Net / Process / Foreign
  std::string symbol;      ///< 函数名
  std::string signature;   ///< 公开签名的稳定文本
};

struct CapabilitySet {
  /// 按「源码里的函数顺序 + 形参顺序」。同一个 (能力, 函数) 只出现一次。
  std::vector<CapabilityUse> uses;

  bool empty() const { return uses.empty(); }
  bool has(const std::string &capability) const;
};

/// 收集一个程序的公开能力。只看公开 `fn` 的**顶层形参类型名**：能力不能进容器、
/// 返回值和闭包（T0461），所以不需要递归类型。
CapabilitySet collectCapabilities(const Program &program);

/// 能力名的固定输出顺序（和 capability-design.md §1 的表一致），只保留在
/// `caps` 里出现的那些。
std::vector<std::string> capabilityNames(const CapabilitySet &caps);

/* ---------- 包图 ---------- */

struct AuditNode {
  std::string key;      ///< `[dependencies]` 里的键；根包为空
  std::string name;     ///< `package.name`
  std::string edition;  ///< `package.edition`
  /// `root` / `path` / `git`
  std::string source;
  bool isRoot = false;
  /// 直接依赖（根包的 `[dependencies]` 里的那一层）。根包自己是 false。
  bool direct = false;
  std::filesystem::path rootPath;  ///< `thesis.toml` 所在目录
  std::filesystem::path entry;     ///< 入口 `.ths`
  /// 相对根项目的路径，`/` 分隔；根包是 `.`。
  std::string location;
  std::string rev;   ///< git：40 位提交号
  std::string hash;  ///< git：`sha256:…`
};

/// 从根包出发解析直接 + 传递依赖。
///
/// - path 依赖相对**声明它的包**解析；根包与 path 依赖共享「根包的父目录」这个
///   工作区，git 缓存包内部的 path 依赖必须留在那个缓存目录里。
/// - git 依赖在 `cacheRoot/.thesis/packages/<hash>/` 下找；传递的 git 依赖也在
///   同一个缓存根下找（内容寻址）。
/// - 同一个 `thesis.toml` 只出现一次；既直接又传递时标记为直接。
/// - 缺源码、缺 manifest、入口不是 `.ths`、循环、越界、深度/包数超限都抛
///   `ThesisError` —— 「没取到」不能静默写成「没能力」。
std::vector<AuditNode> resolveAuditGraph(const std::filesystem::path &projectRoot,
                                         const std::filesystem::path &cacheRoot);

}  // namespace thesis
