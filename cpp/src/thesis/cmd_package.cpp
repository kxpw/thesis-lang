// 包命令：`add` / `fetch` / `scripts`，以及它们用到的 git 与版本解析。
//
// 从 `cli.cpp` 搬出来的（那个文件超出 1000 行预算）。这一片只碰 supply / package，
// 与编译前端没有交叠；跨文件用到的是 `cli_internal.h` 里的那几件共享件。
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "cli_internal.h"
#include "thesis/codes.h"
#include "thesis/format.h"
#include "thesis/host.h"
#include "thesis/toolchain.h"
#include "thesis/imports.h"
#include "thesis/package.h"
#include "thesis/semver.h"
#include "thesis/supply.h"

namespace thesis {

namespace fs = std::filesystem;

fs::path scriptCacheRoot(const fs::path &file) {
  std::error_code ec;
  fs::path at = fs::absolute(file, ec).lexically_normal();
  if (ec) throw ThesisError("无法解析路径 " + file.string() + ": " + ec.message());
  at = at.parent_path();
  for (int depth = 0; depth < 64; ++depth) {
    if (fs::is_directory(at / ".thesis", ec)) return at;
    if (!at.has_parent_path() || at.parent_path() == at) break;
    at = at.parent_path();
  }
  ec.clear();
  return fs::absolute(file, ec).lexically_normal().parent_path();
}


fs::path dependencyEntry(const fs::path &dir, const ScriptDependency &dep,
                         const std::string &scriptFile) {
  const fs::path entry = dir / "src" / "main.ths";
  std::error_code ec;
  if (!fs::is_regular_file(entry, ec)) {
    throw ThesisError("脚本声明的依赖 " + dep.key + " 不是一个 thesis 包，里面没有 src/main.ths")
        .withCode(DiagCode::ScriptDependencyMissing)
        .withFile(scriptFile)
        .at(dep.line, 1)
        .withHint("依赖的仓库根目录要有 src/main.ths；地址 " + dep.git +
                  " 可能指错了仓库，或者那个提交里还没有这个文件");
  }
  return entry;
}


thesis::ProcResult gitRun(const std::vector<std::string> &args, const fs::path &cwd,
                          const std::string &why) {
  // git 的参数里有 `-c core.autocrlf=false` 这种事：它们必须排在子命令**前面**，
  // 所以这里不重组，调用方写全。
  std::vector<std::string> full = args;
  if (!cwd.empty()) {
    // 有 cwd 时用 `-C` 而不是改进程自己的当前目录：改 cwd 是全局状态，失败时
    // 回不去，而 `add` 要在临时目录和项目目录之间来回。
    full.insert(full.begin(), {"-C", cwd.string()});
  }
  const thesis::ProcResult r = captureProcess("git", full);
  if (r.code != 0) {
    std::string cmd = "git";
    for (const std::string &a : full) cmd += " " + a;
    throw ThesisError(why + "（git 退出码 " + thesis::describeExitCode(r.code) + "）")
        .withCode(DiagCode::GitUnavailable)
        .withHint("退出码 127/9009 表示找不到 git；其余情况先在同一个目录下手动跑一遍：" + cmd +
                  (r.stderrText.empty() ? "" : "\n  git stderr: " + r.stderrText));
  }
  return r;
}

std::string gitText(const std::vector<std::string> &args, const fs::path &cwd,
                    const std::string &why) {
  std::string text = gitRun(args, cwd, why).stdoutText;
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
  return text;
}

/// 临时目录：`%TEMP%/thesis-pkg-<pid>-<n>`。析构时删掉 —— 失败也要删，
/// 否则「取件失败」会在磁盘上留一堆半截源码。
struct ScratchDir {
  fs::path path;
  ScratchDir() {
    static size_t counter = 0;
    std::error_code ec;
    for (int attempt = 0; attempt < 32; ++attempt) {
      path = fs::temp_directory_path(ec) /
             ("thesis-pkg-" + std::to_string(thesis::currentProcessId()) + "-" +
              std::to_string(counter++));
      if (ec) throw ThesisError("无法取临时目录: " + ec.message());
      if (fs::create_directory(path, ec)) return;
      if (ec) throw ThesisError("无法建立临时目录 " + path.string() + ": " + ec.message());
    }
    throw ThesisError("无法建立临时目录（32 次都撞名）");
  }
  ~ScratchDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  ScratchDir(const ScratchDir &) = delete;
  ScratchDir &operator=(const ScratchDir &) = delete;
};

/// 从一份 `thesis.toml` 往上找项目根（`thesis.toml` 所在的目录）。没写路径时
/// 用当前目录。

/// 内容寻址的缓存目录名：`sha256:abc…` → `abc…`。
fs::path cacheDir(const fs::path &root, const std::string &hash) {
  const std::string hex = stripHashPrefix(hash);
  if (hex.empty()) throw ThesisError("哈希格式不对: " + hash).withCode(DiagCode::LockFileInvalid);
  return root / ".thesis" / "packages" / hex;
}

/// 一个依赖键从 git 地址推出来的短名：最后一段，去掉 `.git`。
///
/// 为什么是短名而不是全名：设计稿 §5.1 —— 依赖表的键是**本项目的别名**，
/// 全名在值里（`git = "…"` 和锁文件的 `url`）。撞名时 `add` 会报错让人换一个。
std::string dependencyKey(const std::string &url) {
  std::string last = url;
  while (!last.empty() && (last.back() == '/' || last.back() == '\\')) last.pop_back();
  for (size_t i = last.size(); i > 0; --i) {
    const char c = last[i - 1];
    if (c == '/' || c == '\\' || c == ':') {
      last = last.substr(i);
      break;
    }
  }
  if (last.size() > 4 && last.compare(last.size() - 4, 4, ".git") == 0) last.resize(last.size() - 4);
  std::string key;
  for (const char c : last) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-';
    key.push_back(ok ? c : '_');
  }
  if (key.empty() || (key[0] >= '0' && key[0] <= '9')) key = "dep_" + key;
  return key;
}

/// 包全名的最后一段，并清成合法标识符：`github.com/test/textkit` -> `textkit`。
///
/// 与 `dependencyKey` 分开：那个函数按「最后一段目录名」切，而包全名里的
/// `github.com` 带点、不带协议头，切出来的东西不可用（实测得到 `dep_`）。
std::string packageShortName(const std::string &package) {
  std::string last = package;
  while (!last.empty() && last.back() == '/') last.pop_back();
  const size_t slash = last.rfind('/');
  if (slash != std::string::npos) last = last.substr(slash + 1);
  std::string key;
  for (const char c : last) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-';
    key.push_back(ok ? c : '_');
  }
  if (key.empty() || (key[0] >= '0' && key[0] <= '9')) key = "dep_" + key;
  return key;
}

/// `--rev <提交>` / `--rev=<提交>` 的取值。没给返回空串（= HEAD）。
std::string takeRev(std::vector<std::string> &args) {
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--rev") {
      if (i + 1 >= args.size())
        throw ThesisError("--rev 后面要跟一个提交号").withHint("例子：thesis add <git 地址> --rev <40 位提交号>");
      const std::string value = args[i + 1];
      args.erase(args.begin() + i, args.begin() + i + 2);
      return value;
    }
    if (args[i].rfind("--rev=", 0) == 0) {
      const std::string value = args[i].substr(6);
      args.erase(args.begin() + i);
      return value;
    }
  }
  return {};
}

/// `--version <区间>`：从远端 tag 里挑一个满足区间的最高版本（ROADMAP 4.2 的
/// 「版本求解」第一步）。只做单包的选取；跨包约束要等注册表索引。
///
/// 返回 tag 名（例如 `v1.2.3`），由调用方交给 `resolveGitRev` 变成提交号。
std::string resolveVersionTag(const std::string &url, const std::string &range) {
  std::string problem;
  if (!validVersionRange(range, problem))
    throw ThesisError("版本区间不合法: " + range).withCode(DiagCode::ManifestField)
        .withHint(problem + "；例子：--version '^1.2' 或 --version '>=1.0 <2.0'");
  const std::string listed = gitText({"ls-remote", "--tags", url}, fs::path(),
                                     "取不到 " + url + " 的 tag 列表");
  std::vector<std::pair<SemVer, std::string>> found;
  std::vector<std::string> all;
  size_t at = 0;
  while (at < listed.size()) {
    const size_t end = listed.find('\n', at);
    const std::string line = listed.substr(at, end == std::string::npos ? std::string::npos : end - at);
    at = end == std::string::npos ? listed.size() : end + 1;
    const size_t tab = line.find('\t');
    if (tab == std::string::npos) continue;
    const std::string ref = line.substr(tab + 1);
    if (ref.rfind("refs/tags/", 0) != 0) continue;
    std::string name = ref.substr(std::string("refs/tags/").size());
    if (name.size() > 3 && name.compare(name.size() - 3, 3, "^{}") == 0) continue;  // 解引用行
    all.push_back(name);
    SemVer version;
    if (parseSemVer(name, version)) found.emplace_back(version, name);
  }
  const SemVer *best = nullptr;
  std::string bestTag;
  for (const auto &entry : found) {
    if (!versionSatisfies(entry.first, range)) continue;
    if (best == nullptr || compareSemVer(entry.first, *best) > 0) {
      best = &entry.first;
      bestTag = entry.second;
    }
  }
  if (best == nullptr) {
    std::string seen;
    for (const std::string &name : all) {
      if (!seen.empty()) seen += "、";
      seen += name;
      if (seen.size() > 160) { seen += "…"; break; }
    }
    throw ThesisError("在 " + url + " 上没有满足 " + range + " 的版本")
        .withCode(DiagCode::GitUnavailable)
        .withHint(seen.empty() ? "这个仓库没有任何 tag；用 --rev 钉一个提交，或者先打版本 tag"
                               : "现有的 tag：" + seen);
  }
  return bestTag;
}

/// 取一个 git 依赖到缓存目录。返回 `{解析到的提交, 内容哈希}`。
///
/// 三步，每一步失败都有独立的诊断：
///   1. `git ls-remote` 把 rev 解析成完整的 40 位提交号 —— 没这一步，`--rev main`
///      会写进锁文件，而分支会动，「钉死」就不成立；
///   2. `git clone --no-checkout` + `git checkout` 取那个提交（**不取工作区的
///      CRLF 版本**：checkout 之后我们按 §3 的规范化口径算哈希，行尾在算的时候
///      归一，所以 autocrlf 开不开都不影响结果）；
///   3. 算内容哈希。
struct FetchedDependency {
  std::string rev;
  std::string hash;
};

/// 把「用户给的东西」解析成一个完整的 40 位提交号。空串 = HEAD。
///
/// **这一步不能省**：`--rev main` 是个会动的 ref，把它原样写进锁文件，「钉在提交上」
/// 就不成立了。所以凡是分支名、tag、短 SHA 一律先经 `ls-remote` 变成完整 SHA
/// （设计稿 §2.2）。
std::string resolveGitRev(const std::string &url, const std::string &wantedRev) {
  std::string rev = wantedRev;
  if (rev.empty()) {
    const std::string listed = gitText({"ls-remote", url, "HEAD"}, fs::path(),
                                       "取不到 " + url + " 的 HEAD（仓库是空的？）");
    const size_t tab = listed.find_first_of(" \t");
    rev = tab == std::string::npos ? listed : listed.substr(0, tab);
  } else if (!(rev.size() == 40 && std::all_of(rev.begin(), rev.end(), [](char c) {
                 return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
               }))) {
    const std::string listed = gitText({"ls-remote", url, rev}, fs::path(),
                                       "在 " + url + " 上找不到 " + rev);
    const size_t tab = listed.find_first_of(" \t");
    rev = tab == std::string::npos ? listed : listed.substr(0, tab);
  }
  if (!(rev.size() == 40 && std::all_of(rev.begin(), rev.end(), [](char c) {
          return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        })))
    throw ThesisError("git 返回的提交号不是 40 位十六进制: \"" + rev + "\"")
        .withCode(DiagCode::GitUnavailable)
        .withHint("仓库可能是空的（还没有提交），或者地址指向的不是一个 git 仓库");
  return rev;
}

/// 取件到 `destination` 并算内容哈希。
///
/// **不直接落进缓存**：调用方（`add` / `fetch`）都是先取到一个临时目录、核对过哈希
/// 之后才搬进 `.thesis/packages/<hash>/`。缓存目录一旦存在就是「这些字节可信」，
/// 不能先写进去再校验（设计稿 §4.2）。
///
/// `rev` 必须是已经解析好的完整 40 位提交号 —— 解析那一步在 `resolveGitRev`，
/// 单独放是为了让 `add` 能在**取件之前**就把会动的 ref 定死。
FetchedDependency fetchGitVerifyOnly(const std::string &url, const std::string &rev,
                                     const fs::path &destination) {
  ScratchDir scratch;
  const fs::path work = scratch.path / "repo";
  // `--depth 1` 不行：按提交取的时候浅克隆可能拿不到那个对象。仓库一般很小，
  // 全取一次比「取不到再重试」简单；`--no-checkout` 省掉检出，`core.autocrlf`
  // 因此根本来不及参与（行尾在算哈希时才归一，见 package.cpp）。
  gitRun({"clone", "--quiet", "--no-checkout", "--config", "core.autocrlf=false", url,
          work.string()},
         fs::path(), "取不下 " + url);
  gitRun({"-c", "core.autocrlf=false", "checkout", "--quiet", "--detach", rev}, work,
         "取不到 " + url + " 的提交 " + rev);
  // 取到的必须就是要求的那个提交：clone 之后 `checkout --detach <sha>` 在对象
  // 缺失时会失败（上面已拦），但显式核一次才能区分「取到了别的」和「什么都没取到」。
  const std::string head = gitText({"rev-parse", "HEAD"}, work, "读不到 HEAD");
  if (head != rev)
    throw ThesisError("取到的提交和要的不一样：" + rev + " → " + head).withCode(DiagCode::GitUnavailable);

  // 把工作树搬到 destination。`copy_options::recursive` 会跟着 `.git` 一起拷，
  // 所以显式排除它 —— `.git` 不是包的源码（设计稿 §3.2 第 1 条）。
  std::error_code ec;
  fs::create_directories(destination, ec);
  if (ec) throw ThesisError("无法建立目录 " + destination.string() + ": " + ec.message());
  for (const fs::directory_entry &entry : fs::directory_iterator(work, ec)) {
    if (ec) break;
    if (entry.path().filename() == ".git") continue;
    fs::copy(entry.path(), destination / entry.path().filename(),
             fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) throw ThesisError("拷贝到缓存失败: " + entry.path().string() + ": " + ec.message());
  }
  if (ec) throw ThesisError("读取取件目录失败: " + ec.message());
  return {rev, contentHashOfTree(destination)};
}

/// 7.2：把脚本头的每一条声明解释成一个磁盘上的包根目录。
///
/// 放在这一节（而不是上面的 7.2 那一节）的原因是它只用到 4.2 的三样东西：
/// `cacheDir` / `ScratchDir` / `fetchGitVerifyOnly`。把它留在这里，脚本路径和
/// `cmdFetch` 的取件路径就是**同一段代码**——「第二次运行不联网」和「fetch 重复跑
/// 不联网」不会是两条各自演化的逻辑。
///
/// 三段：
///   1. 缓存里有 `<hash>/` → 重算一遍内容哈希核对（`T0470`），命中；
///   2. 没命中且 `offline` → `T0471`，**不偷偷联网**；
///   3. 没命中 → 取到临时目录、核对、通过才落进缓存（先核对后落盘）。
std::vector<fs::path> fetchScriptDependencies(const ResolvedScript &script, bool offline) {
  std::vector<fs::path> roots;
  const fs::path cacheRoot = scriptCacheRoot(script.file);
  for (const ScriptDependency &dep : script.header.deps) {
    const fs::path dir = cacheDir(cacheRoot, dep.hash);
    std::error_code ec;
    if (fs::is_directory(dir, ec)) {
      // 命中也重新算一遍：缓存目录被改过、磁盘坏了，只有这一步能发现。
      const std::string actual = contentHashOfTree(dir);
      if (actual != dep.hash) {
        throw ThesisError("缓存里的依赖和脚本头声明的哈希不符：" + dep.key)
            .withCode(DiagCode::HashMismatch)
            .withFile(dir.generic_string())
            .at(dep.line, 1)
            .withHint("脚本头 " + dep.hash + "，磁盘上 " + actual + "；删掉 " + dir.generic_string() +
                      " 再联网跑一次 thesis run");
      }
      roots.push_back(dir);
      continue;
    }
    if (offline) {
      throw ThesisError("离线，且缓存里没有脚本声明的依赖 " + dep.key)
          .withCode(DiagCode::OfflineCacheMiss)
          .withFile(script.file.string())
          .at(dep.line, 1)
          .withHint("离线只用已经在磁盘上的东西：联网跑一次 thesis run，或者在一个项目目录里 "
                    "thesis add " + dep.git + " 把源码取进 .thesis/packages/");
    }
    // 先取到**临时**目录核对，通过了才落进缓存 —— 缓存目录一旦存在就是
    // 「这些字节可信」（4.2 设计稿 §4.2 的原话，脚本沿用）。
    ScratchDir scratch;
    const fs::path landing = scratch.path / "landing";
    const FetchedDependency got = fetchGitVerifyOnly(dep.git, dep.rev, landing);
    if (got.hash != dep.hash) {
      throw ThesisError("取到的依赖和脚本头声明的哈希不符：" + dep.key)
          .withCode(DiagCode::HashMismatch)
          .withFile(dep.git)
          .at(dep.line, 1)
          .withHint("脚本头 " + dep.hash + "，取到的是 " + got.hash +
                    "；来源被改写，或者脚本头的 rev / hash 抄错了");
    }
    fs::create_directories(dir.parent_path(), ec);
    if (ec) throw ThesisError("无法建立缓存目录 " + dir.parent_path().string() + ": " + ec.message());
    fs::remove_all(dir, ec);
    ec.clear();
    fs::rename(landing, dir, ec);
    if (ec) {
      ec.clear();
      fs::copy(landing, dir, fs::copy_options::recursive, ec);
      if (ec) throw ThesisError("无法写入缓存 " + dir.string() + ": " + ec.message());
    }
    roots.push_back(dir);
  }
  return roots;
}

/* ---------- scripts（7.2） ---------- */

/// `thesis scripts <文件或目录>`
///
/// 只回答一个问题：**这个脚本要什么依赖，它们现在在不在磁盘上。**
/// 不编译、不取件、不联网 —— 所以 `--offline` 在这里没有意义（给了就报错，不静默忽略）。
///
/// 为什么这条命令值得存在：`run` 会顺带把整份程序编一遍，而「我的依赖取到了吗」
/// 是一个便宜得多的问题。CI 里它是 `run` 之前的一步；出问题时它区分
/// 「依赖没取到」和「代码编不过」。
int cmdScripts(const std::vector<std::string> &targets, const Style &st, std::ostream &out,
               ErrorFormat format) {
  size_t withDeps = 0, total = 0, missing = 0;
  for (const fs::path &file : filesFor(targets)) {
    ++total;
    if (file.extension() != ".ths" || !hasScriptDependencies(file)) continue;
    ++withDeps;
    // 只读头部：不调 `resolveScript`（那会取件）。解析失败照样逐文件继续。
    ScriptHeader header;
    std::string shown = label(file);
    try {
      std::ifstream in(file, std::ios::binary);
      if (!in) throw ThesisError("读不了文件:打开 " + file.string() + " 失败").withFile(shown);
      std::ostringstream buffer;
      buffer << in.rdbuf();
      header = readScriptHeader(buffer.str(), shown);
    } catch (ThesisError &e) {
      out << st.red("bad") << "   " << shown << "\n";
      std::cerr << render(e, format) << "\n";
      continue;
    }
    std::error_code ec;
    const fs::path cacheRoot = scriptCacheRoot(file);
    out << st.green("ok") << "    " << shown << "\n";
    for (const ScriptDependency &dep : header.deps) {
      const fs::path dir = cacheDir(cacheRoot, dep.hash);
      const bool cached = fs::is_directory(dir, ec);
      if (!cached) ++missing;
      out << "      " << (cached ? st.green("缓存") : st.red("缺失")) << "  " << dep.key << "  "
          << st.dim(dep.rev.substr(0, 12) + "…") << "\n";
      out << "            " << st.dim(dep.git) << "\n";
      out << "            " << st.dim(dep.hash) << "\n";
    }
  }
  if (withDeps == 0) {
    out << (total == 0 ? std::string("没有 .ths 文件") : std::string("没有脚本头依赖")) << "\n";
    return 0;
  }
  out << "\n" << withDeps << " 个脚本：" << (missing == 0 ? "依赖都在缓存里" : std::to_string(missing) + " 个依赖不在缓存里") << "\n";
  // 缺失不算失败：`scripts` 是查询，不是校验。要失败用 `run --offline`。
  return 0;
}

/// 从一份**磁盘上的包目录**读公开能力。失败不抛：升级提示是附加信息，
/// 旧版本编译不过 / 缺 manifest 时应该说「无法比较」，而不是让 `add` 失败。
struct ScannedCapabilities {
  bool ok = false;
  std::string problem;
  CapabilitySet caps;
};

ScannedCapabilities scanPackageCapabilities(const fs::path &root) {
  ScannedCapabilities result;
  try {
    const Manifest manifest = parseManifest(root / "thesis.toml");
    const std::string text = readTextFile(manifest.entry);
    Compiled compiled = compileFrontend(text, manifest.entry.generic_string());
    result.caps = collectCapabilities(compiled.program);
    result.ok = true;
  } catch (const ThesisError &e) {
    result.problem = e.message;
    if (!e.file.empty() && e.file != "<input>") result.problem += "（" + e.file + "）";
  } catch (const std::exception &e) {
    result.problem = e.what();
  }
  return result;
}

std::string joinedCapabilities(const CapabilitySet &caps) {
  const std::vector<std::string> names = capabilityNames(caps);
  std::string out;
  for (size_t i = 0; i < names.size(); ++i) {
    if (i) out += ", ";
    out += names[i];
  }
  return out.empty() ? std::string("没有") : out;
}

/// `thesis add <git 地址> [--rev=<提交>]`
///
/// 解析到一个提交 → 算内容哈希 → 写进 `thesis.toml` 和 `thesis.lock`。
/// **顺带把依赖取进缓存** —— 否则 `add` 之后还要人再跑一次 `fetch`，而
/// 「刚 resolve 过的东西凭什么要再取一遍」。
int cmdAdd(const std::vector<std::string> &argvIn, const Style &st, std::ostream &out) {
  std::vector<std::string> args = argvIn;
  // `add` 的全部工作就是**取一次新依赖**，所以 `--offline` 在这里没有意义。
  // 明确拒绝比静默忽略好：`thesis add --offline <地址>` 看起来像一个合法的
  // 组合，静默忽略会让人以为「加了、而且没联网」。
  if (std::find(args.begin(), args.end(), "--offline") != args.end())
    throw ThesisError("thesis add 不接受 --offline")
        .withCode(DiagCode::OfflineCacheMiss)
        .withHint("add 的工作就是取一次新依赖；离线时没有东西可加。"
                  "要用已有的缓存构建，跑 thesis fetch --offline");
  const std::string rev = takeRev(args);
  std::string versionRange;
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--version" || args[i].rfind("--version=", 0) == 0) {
      if (args[i] == "--version") {
        if (i + 1 >= args.size())
          throw ThesisError("--version 后面要跟一个版本区间").withHint("例子：--version '^1.2'");
        versionRange = args[i + 1];
        args.erase(args.begin() + i, args.begin() + i + 2);
      } else {
        versionRange = args[i].substr(10);
        args.erase(args.begin() + i);
      }
      break;
    }
  }
  // `--registry <包全名>`：从注册表索引里挑版本（specs/registry-design.md §5）。
  // 与 <git 地址> 互斥 —— 一个是「我知道仓库」，一个是「我知道名字」。
  std::string registryPackage;
  // 索引里声明的包名，用于推依赖键；索引没写时退回命令行给的名字。
  std::string registryKey;
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--registry" || args[i].rfind("--registry=", 0) == 0) {
      if (args[i] == "--registry") {
        if (i + 1 >= args.size())
          throw ThesisError("--registry 后面要跟一个包全名")
              .withHint("例子：--registry github.com/kxpw/textkit --version '^1.2'");
        registryPackage = args[i + 1];
        args.erase(args.begin() + i, args.begin() + i + 2);
      } else {
        registryPackage = args[i].substr(11);
        args.erase(args.begin() + i);
      }
      break;
    }
  }
  if (!registryPackage.empty() && versionRange.empty())
    throw ThesisError("--registry 必须配一个 --version 区间")
        .withCode(DiagCode::ManifestField)
        .withHint("例子：thesis add --registry github.com/kxpw/textkit --version '^1.2'；"
                  "没有区间就不知道该挑哪个版本");
  if (!rev.empty() && !versionRange.empty())
    throw ThesisError("--rev 和 --version 只能给一个")
        .withHint("--rev 钉一个提交，--version 从 tag 里挑最高版本；两者互斥");
  if (!registryPackage.empty()) {
    if (!args.empty())
      throw ThesisError("--registry 和 <git 地址> 只能给一个")
          .withCode(DiagCode::ManifestField)
          .withHint("--registry 给包名、由索引找到仓库；<git 地址> 直接给仓库");
  } else if (args.size() != 1) {
    throw ThesisError("用法: thesis add <git 地址> [--rev <提交> | --version <区间>]")
        .withHint("例子：thesis add https://github.com/kxpw/thesis-json --version '^1.2'");
  }
  std::string url = registryPackage.empty() ? args[0] : std::string();
  // Windows 路径当 git 地址时先转成正斜杠：`C:\Users\x\dep` 写进 thesis.toml
  // 之后 `\U` 会被当成转义（写文件那一侧也会转义，但**存下来的形式**里不该
  // 有反斜杠 —— 一份 `thesis.toml` 在三个平台上应该是同一个样子）。
  for (char &c : url) {
    if (c == '\\') c = '/';
  }
  std::string pinned;
  std::string expectedHash;
  if (!registryPackage.empty()) {
    const std::string indexUrl = registryUrlFor(registryPackage);
    const std::string json = fetchTextResource(indexUrl);
    const RegistryIndex index = parseRegistryIndex(json, indexUrl);
    const RegistryVersion picked = selectFromIndex(index, versionRange, registryPackage, indexUrl);
    url = picked.git;
    pinned = picked.rev;
    expectedHash = picked.hash;
    registryKey = index.name.empty() ? registryPackage : index.name;
    // 索引是不可信输入：它给的 git 地址也要过与命令行同一个检查。
    for (char &c : url) {
      if (c == '\\') c = '/';
    }
    if (url.empty() || url.find(' ') != std::string::npos)
      throw ThesisError("索引里 " + registryPackage + " 的 git 地址不合法: " + url)
          .withCode(DiagCode::ManifestField);
  } else {
    pinned = versionRange.empty() ? rev : resolveVersionTag(url, versionRange);
  }

  // 索引给的 git 地址在解析块里已经验过；命令行给的在这里验。
  if (url.empty() || url.find(' ') != std::string::npos)
    throw ThesisError("git 地址不合法: " + url).withCode(DiagCode::GitUnavailable);

  const fs::path root = projectRoot("");
  Manifest manifest = parseManifest(root / "thesis.toml");
  // `--registry` 时键取**索引里的包名**最后一段（`github.com/kxpw/textkit` →
  // `textkit`）。不能拿索引文件名去推 —— 那是 `index.json`，会写出 `index_json`。
  const std::string key = registryKey.empty() ? dependencyKey(url) : packageShortName(registryKey);
  const Dependency *existing = manifest.find(key);
  if (existing != nullptr) {
    if (existing->source != DependencySource::Git || existing->git != url)
      throw ThesisError("依赖名 " + key + " 已经被另一个依赖占了")
          .withCode(DiagCode::ManifestField)
          .withHint("两个依赖不能同名；换一个仓库名，或者手动改 " + (root / "thesis.toml").string() + " 里的键");
  }
  // 升级同一依赖时要比较能力。旧 hash 必须在覆盖缓存 / 写文件**之前**记下来：
  // 后面 `manifest.deps` 会被改写，指针不再指向旧值。
  const bool upgrade = existing != nullptr;
  const std::string oldHash = upgrade ? existing->hash : std::string();

  const fs::path scratchTarget = root / ".thesis" / "packages" / ".incoming";
  std::error_code ec;
  fs::remove_all(scratchTarget, ec);
  // 先把 rev 解析成完整提交号：`--rev main` 这种 ref 名必须先变成 SHA，
  // 否则写进锁文件的是会动的东西，「钉死」就不成立（设计稿 §2.2）。
  // `--version` 只决定「挑哪个 tag」；之后仍然走「ref → 提交号」同一条路，
  // 所以写进 thesis.toml 的永远是钉死的提交号，不是会动的 tag 名。
  // 注册表形态（specs/registry-design.md §5）：先按包名取索引、挑版本，拿到
  // git/rev/hash 之后**走完形态 B 的同一条路** —— 取件、核对、写回都是一个字节
  // 不变的东西。索引只是「发现」，不是构建时的依赖来源。
  const std::string resolvedRev = resolveGitRev(url, pinned);
  const FetchedDependency fetched = fetchGitVerifyOnly(url, resolvedRev, scratchTarget);

  // 索引是**不可信输入**：哈希是作者对自己那份字节的承诺，这里只负责核对
  // （设计稿 §4）。不符就停，不降级、不警告后继续。
  if (!expectedHash.empty() && fetched.hash != expectedHash)
    throw ThesisError("注册表里 " + registryPackage + " 的内容哈希不符")
        .withCode(DiagCode::ManifestField)
        .withHint("索引说 " + expectedHash + "，取到的是 " + fetched.hash +
                  "；换一个镜像（THESIS_REGISTRY），或者用 --rev 直接钉提交");

  // ---- 5.5 升级提示：在覆盖缓存 / 写文件之前比一次能力 ----
  //
  // 比较范围是被更新的**这个依赖自己**的公开面（设计稿 §6.4）；旧版本从内容寻址
  // 缓存里读，旧版本不在缓存里就明确说「无法比较」，不静默当成「没有新增」。
  const bool sameVersion = upgrade && oldHash == fetched.hash;
  ScannedCapabilities oldScan, newScan;
  bool oldMissing = false;
  std::string oldCompareProblem;
  if (upgrade && !sameVersion) {
    newScan = scanPackageCapabilities(scratchTarget);
    const fs::path oldDir = cacheDir(root, oldHash);
    if (!fs::is_directory(oldDir, ec)) {
      oldMissing = true;
    } else {
      try {
        // 缓存目录被人动过时，里面的签名不是旧版本那一份 —— 宁可说无法比较。
        const std::string actual = contentHashOfTree(oldDir);
        if (actual != oldHash)
          oldCompareProblem = "缓存内容和旧哈希不符（磁盘上是 " + actual + "）";
        else
          oldScan = scanPackageCapabilities(oldDir);
      } catch (const ThesisError &e) {
        oldCompareProblem = e.message;
      }
    }
  }

  const fs::path finalDir = cacheDir(root, fetched.hash);
  fs::remove_all(finalDir, ec);
  ec.clear();
  fs::rename(scratchTarget, finalDir, ec);
  if (ec) {
    // 跨设备（`%TEMP%` 和项目不在一个卷上）时 rename 会失败：退成拷贝。
    ec.clear();
    fs::copy(scratchTarget, finalDir, fs::copy_options::recursive, ec);
    fs::remove_all(scratchTarget, ec);
    if (ec) throw ThesisError("无法写入缓存 " + finalDir.string() + ": " + ec.message());
  }

  Dependency dep;
  dep.source = DependencySource::Git;
  dep.git = url;
  dep.rev = fetched.rev;
  dep.hash = fetched.hash;
  if (manifest.find(key) != nullptr) {
    for (auto &d : manifest.deps) {
      if (d.first == key) d.second = dep;
    }
  } else {
    manifest.deps.emplace_back(key, dep);
  }
  writeTextFile(root / "thesis.toml", manifestText(manifest));

  LockFile lock;
  lock.version = 1;
  lock.name = manifest.name;
  lock.edition = manifest.edition;
  if (fs::is_regular_file(root / "thesis.lock", ec)) {
    const LockFile previous = parseLockFile(readTextFile(root / "thesis.lock"), (root / "thesis.lock").string());
    lock.deps = previous.deps;
  }
  bool replaced = false;
  for (LockEntry &entry : lock.deps) {
    if (entry.key != key) continue;
    entry.source = DependencySource::Git;
    entry.url = url;
    entry.rev = fetched.rev;
    entry.hash = fetched.hash;
    replaced = true;
  }
  if (!replaced) {
    LockEntry entry;
    entry.key = key;
    entry.source = DependencySource::Git;
    entry.url = url;
    entry.rev = fetched.rev;
    entry.hash = fetched.hash;
    lock.deps.push_back(entry);
  }
  writeTextFile(root / "thesis.lock", lockFileText(lock));

  out << st.green("添加") << "  " << key << "\n";
  out << "  " << st.dim("git") << "  " << url << "\n";
  out << "  " << st.dim("rev") << "  " << fetched.rev << "\n";
  out << "  " << st.dim("hash") << " " << fetched.hash << "\n";
  out << "  写进 thesis.toml 和 thesis.lock；源码在 " << fs::relative(finalDir, root).generic_string() << "\n";

  if (upgrade && !sameVersion) {
    if (oldMissing) {
      // 「旧版本不在缓存里」是一个真实的空白，不能当成「能力没有新增」。
      out << "\n" << st.red("无法比较旧版本能力") << "：缓存里没有旧版本 " << oldHash.substr(0, 16)
          << "…（不阻断）\n";
      out << "  " << st.dim("先取到旧版本再 add，或者直接跑 thesis audit 看当前这张图。") << "\n";
    } else if (!oldCompareProblem.empty() || !oldScan.ok) {
      out << "\n" << st.red("无法比较旧版本能力") << "："
          << (oldCompareProblem.empty() ? oldScan.problem : oldCompareProblem) << "（不阻断）\n";
    } else if (!newScan.ok) {
      out << "\n" << st.red("无法比较能力") << "：新版本读不出公开签名："
          << newScan.problem << "（不阻断）\n";
    } else {
      const std::vector<std::string> oldNames = capabilityNames(oldScan.caps);
      const std::vector<std::string> newNames = capabilityNames(newScan.caps);
      std::vector<std::string> added;
      for (const std::string &name : newNames) {
        if (std::find(oldNames.begin(), oldNames.end(), name) == oldNames.end()) added.push_back(name);
      }
      if (added.empty()) {
        out << "\n能力集合：没有新增（旧：" << joinedCapabilities(oldScan.caps) << "；新："
            << joinedCapabilities(newScan.caps) << "）\n";
      } else {
        // 不阻断：供应链审阅是人的决定，工具只把新增的授权和证据摆出来。
        out << "\n" << st.bold("能力变化") << "  " << key << "：" << st.red("新增能力")
            << "（提示，不阻断）\n";
        for (const std::string &name : added) {
          bool first = true;
          for (const CapabilityUse &use : newScan.caps.uses) {
            if (use.capability != name) continue;
            out << "  " << (first ? st.bold(name) : std::string(name.size(), ' ')) << "  ← "
                << use.signature << "\n";
            first = false;
          }
        }
      }
    }
  }
  return 0;
}

/// `thesis fetch [--offline]`
///
/// 按锁文件取依赖，逐个核对哈希；哈希不符**拒绝**（`T0470`），不是警告。
/// 已经是本地路径依赖的项不动 —— 它们是工作区里的东西，没有哈希可核。
int cmdFetch(const std::vector<std::string> &argvIn, const Style &st, std::ostream &out) {
  bool offline = false;
  for (const std::string &a : argvIn) {
    if (a == "--offline") {
      offline = true;
      continue;
    }
    throw ThesisError("fetch 不认识参数 " + a).withHint("用法: thesis fetch [--offline]");
  }
  const fs::path root = projectRoot("");
  const fs::path lockPath = root / "thesis.lock";
  std::error_code ec;
  if (!fs::is_regular_file(lockPath, ec))
    throw ThesisError("项目里没有 thesis.lock：" + lockPath.string())
        .withCode(DiagCode::LockFileInvalid)
        .withHint("先跑一次 thesis add <git 地址>");
  LockFile lock = parseLockFile(readTextFile(lockPath), lockPath.string());
  const Manifest manifest = parseManifest(root / "thesis.toml");

  size_t cached = 0, fetchedCount = 0;
  for (const LockEntry &entry : lock.deps) {
    if (entry.source != DependencySource::Git) continue;
    const fs::path dir = cacheDir(root, entry.hash);
    if (fs::is_directory(dir, ec)) {
      // 缓存在，但是不是**这份字节**？重新算一遍 —— 缓存目录被人动过、
      // 或者磁盘坏了，都只有这一步能发现。这一条是验收②在本地的落点。
      const std::string actual = contentHashOfTree(dir);
      if (actual != entry.hash) {
        throw ThesisError("缓存里的依赖和锁文件的哈希不符：" + entry.key)
            .withCode(DiagCode::HashMismatch)
            .withFile((dir / "").generic_string())
            .withHint("锁文件 " + entry.hash + "，磁盘上 " + actual +
                      "；删掉 " + dir.generic_string() + " 重新 thesis fetch");
      }
      ++cached;
      out << st.green("缓存") << "  " << entry.key << "  " << entry.hash << "\n";
      continue;
    }
    if (offline) {
      throw ThesisError("离线，且缓存里没有 " + entry.key)
          .withCode(DiagCode::OfflineCacheMiss)
          .withFile(dir.generic_string())
          .withHint("离线只用已经在磁盘上的东西：联网跑一次 thesis fetch");
    }
    // 先取到**临时**目录核对，通过了才落进缓存 —— 缓存目录一旦存在就是
    // 「这些字节是可信的」，不能先写进去再校验。
    ScratchDir scratch;
    const fs::path landing = scratch.path / "landing";
    const FetchedDependency got = fetchGitVerifyOnly(entry.url, entry.rev, landing);
    if (got.hash != entry.hash) {
      throw ThesisError("取到的依赖和锁文件的哈希不符：" + entry.key)
          .withCode(DiagCode::HashMismatch)
          .withFile(entry.url)
          .withHint("锁文件 " + entry.hash + "，取到的是 " + got.hash +
                    "；来源被改写，或者 thesis.lock 过期了");
    }
    fs::create_directories(dir.parent_path(), ec);
    if (ec) throw ThesisError("无法建立缓存目录 " + dir.parent_path().string() + ": " + ec.message());
    fs::remove_all(dir, ec);
    ec.clear();
    fs::rename(landing, dir, ec);
    if (ec) {
      ec.clear();
      fs::copy(landing, dir, fs::copy_options::recursive, ec);
      if (ec) throw ThesisError("无法写入缓存 " + dir.string() + ": " + ec.message());
    }
    ++fetchedCount;
    out << st.green("取到") << "  " << entry.key << "  " << entry.rev << "\n";
  }
  // 锁文件和 thesis.toml 必须说同一件事：一边有 git 依赖、另一边没有，说明
  // 有人只改了其中一个文件。这不是「取件失败」，是两份文件不一致。
  for (const auto &pair : manifest.deps) {
    if (pair.second.source != DependencySource::Git) continue;
    const LockEntry *locked = lock.find(pair.first);
    if (locked == nullptr)
      throw ThesisError("thesis.toml 里的 git 依赖 " + pair.first + " 不在 thesis.lock 里")
          .withCode(DiagCode::LockFileInvalid)
          .withHint("跑一次 thesis add " + pair.second.git + " 重新生成锁文件");
    if (locked->source != DependencySource::Git || locked->hash != pair.second.hash ||
        locked->rev != pair.second.rev)
      throw ThesisError("thesis.toml 和 thesis.lock 对 " + pair.first + " 说的不一样")
          .withCode(DiagCode::LockFileInvalid)
          .withHint("thesis.toml 写的是 rev " + pair.second.rev + " / hash " + pair.second.hash +
                    "，锁文件写的是 rev " + locked->rev + " / hash " + locked->hash);
  }
  out << "\n" << (cached + fetchedCount) << " 个 git 依赖：" << cached << " 个命中缓存，"
      << fetchedCount << " 个新取\n";
  return 0;
}

/* ---------- api-diff ---------- */

/// 一个**公开签名**：渲染成一行稳定文本就是它的身份（设计稿 §6.1）。
/* ---------- 诊断输出格式 ---------- */

/// 从 argv 里摘掉选项，返回剩下的位置参数。
///
/// Error format takes an explicit value; leak-check is a test-only boolean flag.

}  // namespace thesis
