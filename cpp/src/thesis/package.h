#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace thesis {

struct PackageGraph {
  std::filesystem::path root;
  std::filesystem::path entry;
  std::vector<std::filesystem::path> entries;
};

// Resolve a .ths file unchanged, or a package directory/manifest to a stable
// dependency-first list of package entry points.
PackageGraph resolvePackage(const std::filesystem::path &target);

/* ---------- 4.2 包管理 ----------
 *
 * 设计稿：specs/package-manager-design.md。这里只留结论。
 *
 * 三件事在这一层，和命令行的耦合是零：
 *   1. `thesis.toml` 的完整解析（老的最小解析器是它的一个投影，
 *      `resolvePackage` 一行都没改）；
 *   2. 内容哈希：解包后的规范化文件树 → sha256（口径见设计稿 §3）；
 *   3. `thesis.lock` 的读写。
 * `add` / `fetch` / `api-diff` / `docs` 各自的流程在 cli.cpp，因为它们要调度
 * 外部进程和临时目录；这里只放「必须只有一个实现」的那部分。
 */

/// `[dependencies]` 里一条依赖的形态。注册表形态只保留解析结果，不实现（T0464）。
enum class DependencySource {
  Path,     ///< 本地路径依赖：字符串写法或 `path = "…"`
  Git,      ///< `git` + `rev` + `hash`
  Registry  ///< 保留：`thesis.toml` 认得，但这一版不做
};

struct Dependency {
  DependencySource source = DependencySource::Path;
  /// `path` 形态的相对路径原文（`/` 分隔）。
  std::string path;
  std::string git;
  /// 40 位小写十六进制。
  std::string rev;
  /// `sha256:` + 64 位小写十六进制。
  std::string hash;
  /// 注册表形态的地址与版本；本版不实现，只为了让 `parseManifest` 能说清
  /// 「这个字段认得，但这一版不做」。
  std::string registry;
  std::string version;
};

/// 为什么 `deps` 是 vector 而不是 map：依赖的**书写顺序**要保留（`thesis add`
/// 追加到末尾，`docs` 按它出现），而排序只在两处发生 —— 哈希（§3.2）和
/// 锁文件（§2.1）。把「顺序」和「排序」分开，`writeManifest` 才不会把作者
/// 排好的顺序打乱。
struct Manifest {
  std::filesystem::path root;
  std::filesystem::path file;
  std::string name;
  /// 缺省 `"2027"`。唯一的取值就是它；别的值报 `T0464`。
  std::string edition = "2027";
  std::string version;
  std::filesystem::path entry;
  std::vector<std::pair<std::string, Dependency>> deps;

  const Dependency *find(const std::string &key) const;
};

/// 读一份 `thesis.toml`。任何不合法的字段都抛带位置和改法的 `ThesisError`。
Manifest parseManifest(const std::filesystem::path &file);

/* ---------- 内容哈希 ---------- */

/// 规范化前的「一个文件的逻辑身份」。
///
/// `path` 是 `/` 分隔的相对路径。`text` 为真表示按文本处理（行尾归一成
/// `\n`）；为假表示二进制，一个字节都不动。**判定依据是内容里有没有 NUL**，
/// 不看扩展名 —— 扩展名是约定，NUL 是事实（设计稿 §3.2 第 3 条）。
struct HashEntry {
  std::string path;
  std::string bytes;
  bool text = true;
};

/// 一棵文件树的逻辑清单（已排除 `.git` / `.thesis` / `thesis.lock` / `build` /
/// `node_modules`）。顺序**不重要** —— `manifestBytes` 会按路径字节序排序。
std::vector<HashEntry> readTreeEntries(const std::filesystem::path &root);

/// 规范化之后的 MANIFEST 字节流（设计稿 §3.2）：
///   每条：`路径 '\0' 十进制大小 '\0' 规范化内容 '\0'`，按路径字节序。
std::string manifestBytes(std::vector<HashEntry> entries);

/// `sha256:` + 64 位小写十六进制。
std::string contentHash(const std::vector<HashEntry> &entries);
std::string contentHashOfTree(const std::filesystem::path &root);

/// 十六进制的 sha256，不加 `sha256:` 前缀。`contentHashOfTree` 用它。
std::string sha256Hex(const std::string &bytes);

/// `sha256:abc…` → `abc…`；不是这个形状返回空串。
std::string stripHashPrefix(const std::string &hash);

/* ---------- 锁文件 ---------- */

struct LockEntry {
  std::string key;
  DependencySource source = DependencySource::Path;
  std::string url;   ///< git 地址
  std::string rev;
  std::string hash;
  std::string path;  ///< path 形态的相对路径
};

struct LockFile {
  int version = 1;
  std::string name;
  std::string edition = "2027";
  std::vector<LockEntry> deps;

  const LockEntry *find(const std::string &key) const;
};

/// 锁文件的**字节**。行尾只能是 `\n`，路径只用 `/`，依赖按键的字节序排列，
/// UTF-8 不带 BOM —— 四条约束都是为了让「同一份锁文件」在三个平台上是同一串
/// 字节（设计稿 §2.1）。写文件时必须二进制模式。
std::string lockFileText(const LockFile &lock);

/// 从**文本**读回锁文件。宽容地接受 `\r\n`（手工编辑过的锁文件不该报错），
/// 但绝不接受别的版本号或缺失的必填字段。
LockFile parseLockFile(const std::string &text, const std::string &file);

/// `file` 的文本；读不了抛 `ThesisError`。
std::string readTextFile(const std::filesystem::path &file);

/// 二进制写入，行尾由调用方负责（`lockFileText` / `manifestText` 已经定死）。
void writeTextFile(const std::filesystem::path &file, const std::string &text);

/* ---------- manifest 的生成 ---------- */

/// 把一份 `Manifest` 渲染回 `thesis.toml` 的字节。段内键顺序写死，
/// 依赖按 `deps` 的**书写顺序**（`add` 追加在末尾）。
std::string manifestText(const Manifest &manifest);

}  // namespace thesis
