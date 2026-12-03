#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "semver.h"

namespace thesis {

struct PackageGraph {
  std::filesystem::path root;
  std::filesystem::path entry;
  /// 依赖优先的包入口清单（拓扑序：被依赖的在前）。
  std::vector<std::filesystem::path> entries;
  /// 与 `entries` 一一对应的包根目录（`thesis.toml` 所在目录）。
  /// 6.8 按包增量构建用它把「声明属于哪个包」和「包源码有哪些文件」分开算：
  /// 入口文件只回答导出面，包根回答内容边界。
  std::vector<std::filesystem::path> roots;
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

/// `[dependencies]` 里一条依赖的形态。注册表形态只保留解析结果，不实现（T0468）。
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
  /// 缺省 `"2027"`。唯一的取值就是它；别的值报 `T0468`。
  std::string edition = "2027";
  std::string version;
  std::filesystem::path entry;
  std::vector<std::pair<std::string, Dependency>> deps;

  const Dependency *find(const std::string &key) const;
};

/// 读一份 `thesis.toml`。任何不合法的字段都抛带位置和改法的 `ThesisError`。
Manifest parseManifest(const std::filesystem::path &file);

/// 从 `target`（文件、目录或空）往上找第一个含 `thesis.toml` 的目录。
/// 找不到报 T0464 家族里那条「找不到 thesis.toml」。
std::filesystem::path projectRoot(const std::string &target);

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

/* ---------- 远程注册表索引（specs/registry-design.md） ----------
 *
 * 注册表就是一个**静态文件**：一次 HTTP（或 `file://`）GET，拿回一段 JSON。
 * 这里只做「JSON → 结构」与「结构里挑版本」，不碰网络、不碰 git、不写文件。
 * 取件与核对哈希归 `cmd_package.cpp`（复用形态 B 那条路，一个字节都不变）。
 *
 * 三条硬规则（设计稿 §1）：
 *   1. 每个版本都带 `rev` 与 `hash` —— 索引不给分支、不给 tag、不给「最新」；
 *   2. `versions` 的键必须是可解析的版本号，坏的**跳过并计数**，不让整个索引失效；
 *   3. `git` 可省略，省略时按「索引地址对应的仓库」推导（设计稿 §1.1）。
 */
struct RegistryVersion {
  SemVer version;
  std::string git;
  std::string rev;
  std::string hash;
};

struct RegistryIndex {
  std::string name;
  /// 按版本升序。坏的版本键被丢掉，数量记在 `skipped` 里。
  std::vector<RegistryVersion> versions;
  size_t skipped = 0;
  /// 磁盘上看到的全部版本键（含坏的），报错时列给作者看。
  std::vector<std::string> seenKeys;
};

/// 解析一段索引 JSON。`origin` 只用于错误消息（索引地址或文件名）。
///
/// 失败是硬错误：`versions` 不是对象、某个版本条目缺 `rev`/`hash`、字段类型不对。
/// 单个**版本键**解析不了不算失败（规则 2），只计数。
RegistryIndex parseRegistryIndex(const std::string &json, const std::string &origin);

/// 包全名 → 索引地址。
///
/// `github.com/kxpw/textkit` → `<默认注册表>/github.com/kxpw/textkit`；
/// 自带协议头（`https://` / `http://` / `file://`）的原样使用。
/// 默认注册表可被环境变量 `THESIS_REGISTRY` 覆盖（设计稿 §2）。
std::string registryUrlFor(const std::string &package);

/// 取一段索引字节。`file://` 直接读文件；`http://` 走一个最小的明文 GET；
/// `https://` **不支持**（这一层没有 TLS 客户端，见 specs/registry-design.md §6：
/// 认证与传输归传输层，CLI 不内建）。
std::string fetchTextResource(const std::string &url);

/// 把索引里选中的版本变成一条 git 依赖（形态 B），供 `thesis add` 写回。
std::string describeRegistryPick(const RegistryVersion &picked, const std::string &package);

/// 从索引里挑版本。没有满足的就抛 `ThesisError`，消息里列出索引里有的版本。
///
/// 与 `thesis add --version` 用同一个 `highestSatisfying`，所以「挑哪个」只有
/// 一份规则（设计稿 §3.1）。
///
/// `indexUrl` 是索引的地址：条目里没写 `git` 时，按设计稿 §1.1 从它推导仓库地址
/// （`https://<索引地址去掉注册表主机>/<包名>`）。
RegistryVersion selectFromIndex(const RegistryIndex &index, const std::string &range,
                                const std::string &package, const std::string &indexUrl);

/* ---------- manifest 的生成 ---------- */

/// 把一份 `Manifest` 渲染回 `thesis.toml` 的字节。段内键顺序写死，
/// 依赖按 `deps` 的**书写顺序**（`add` 追加在末尾）。
std::string manifestText(const Manifest &manifest);

/* ---------- 7.2 单文件脚本：文件头的依赖声明 ----------
 *
 * 设计稿：specs/single-file-script-design.md §3（语法）/ §5（缓存路径）。
 *
 * 为什么在 package.cpp 而不是 cli.cpp：这一层是**纯文本 → 结构**，不碰文件系统、
 * 不调度 git。于是 `thesis scripts`（只列出来）和 `thesis run`（真去取件）读到的是
 * 同一份解析结果，而解析规则能被单测直接钉住。
 *
 * 依赖声明是**注释**：
 *
 *     #!dep <git 地址> rev=<40 位小写十六进制> hash=sha256:<64 位小写十六进制> [as <键名>]
 *
 * 文件里一个字节的文法都没改（词法层对 `#` 就是吃到行尾）；而它排在一段「头部区」
 * 里 —— 从第一行起、到第一个不是注释也不是空行的行为止 —— 这让 `check` 能看见它
 * 而「写在文件头部」这句话仍然可判定（设计稿 §3.4）。
 */

/// 脚本头里的一条依赖。和 `Dependency` 分开：那边有三种形态（path / git / registry）
/// 和 TOML 的位置信息，这边只有一种形态（git + 钉死的 rev + hash），且没有
/// 「注册表」这个入口（设计稿 §7）。
struct ScriptDependency {
  /// 导入时用的别名。缺省由地址最后一段推出来（和 `thesis add` 的键同一口径）。
  std::string key;
  std::string git;
  std::string rev;
  std::string hash;
  /// 声明出现在第几行（1 起）。诊断指到这里，也用于「头部区」的判定。
  size_t line = 1;
  /// 键是 `as <键名>` 写出来的（而不是推出来的）。撞名时的提示要区别对待。
  bool explicitKey = false;
};

struct ScriptHeader {
  /// 按书写顺序。不排序 —— 诊断和 `thesis scripts` 的输出都按作者写的顺序。
  std::vector<ScriptDependency> deps;
  /// 头部区结束的行号（第一个非注释非空行的上一行）。空文件是 0。
  /// 只用于错误消息，不参与判定。
  size_t headerEndLine = 0;
};

/// 读一个 `.ths` 文件的头部区，返回里面的 `#!dep` 声明。
///
/// 三种失败都是 `T0473`：
///   1. 一行的形状不对（缺字段、值不合形状、未知键、地址为空或带空格）；
///   2. 同一个键声明了两次；
///   3. `#!dep` 出现在头部区之后（设计稿 §3.4：依赖清单得一眼看完）。
///
/// `text` 是文件的**字节**（允许 CRLF / BOM，和词法层的宽容程度一致）；
/// `file` 只用于诊断里的文件名。
ScriptHeader readScriptHeader(const std::string &text, const std::string &file);

/// 从 git 地址推一个依赖键：最后一段，去掉 `.git`，非标识符字符换成 `_`。
///
/// 和 `thesis add` 的 `dependencyKey` 是同一口径（那一份在 cli.cpp，因为它和
/// 「撞名时报什么」绑在一起；这一份要在纯文本层用，所以放在这里）。
std::string scriptDependencyKey(const std::string &url);

}  // namespace thesis
