#include "thesis/cli.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

#include "thesis/ast_json.h"
#include "cli_internal.h"
#include "thesis/debug_info.h"
#include "thesis/codes.h"
#include "thesis/format.h"
#include "thesis/host.h"
#include "thesis/imports.h"
#include "thesis/out.h"
#include "thesis/package.h"
#include "thesis/run.h"
#include "thesis/semver.h"
#include "thesis/source_format.h"
#include "thesis/supply.h"
#include "thesis/toolchain.h"
#include "thesis/types.h"
#include "thesis/utf8.h"
#include "thesis/workbench.h"

namespace fs = std::filesystem;

namespace thesis {


fs::path normalizedPath(fs::path path) { return path.lexically_normal(); }

/// 诊断的三种渲染形状。放在最前面是因为 `check` 也要按它选输出 ——
/// 它的失败发生在 `mainCli` 的 catch 之外(逐文件继续),得自己 render。

/* ---------- 工具 ---------- */

/// 递归收集 `.ths` 文件，目录内容按名字排序。
void filesIn(const fs::path &target, std::vector<fs::path> &out, size_t depth = 0) {
  if (depth >= 64 || out.size() >= 4096) throw ThesisError("目录扫描超过限制（深度 64，文件数 4096）");
#ifdef _WIN32
  const DWORD attributes = GetFileAttributesW(target.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
    throw ThesisError("目录扫描不接受重解析点: " + target.string());
#endif
  std::error_code ec;
  if (fs::is_symlink(target, ec)) throw ThesisError("目录扫描不接受符号链接: " + target.string());
  ec.clear();
  bool isDir = fs::is_directory(target, ec);
  if (ec) throw ThesisError("读不了 " + target.string() + ": " + ec.message()).withFile(target.string());
  if (isDir) {
    std::vector<std::string> names;
    for (const fs::directory_entry &e : fs::directory_iterator(target, ec)) {
      if (ec) break;
      if (names.size() >= 4096) throw ThesisError("目录条目超过限制 4096");
      names.push_back(e.path().filename().string());
    }
    if (ec) {
      throw ThesisError("读不了 " + target.string() + ": " + ec.message()).withFile(target.string());
    }
    std::sort(names.begin(), names.end());
    for (const std::string &name : names) filesIn(target / name, out, depth + 1);
  } else if (target.extension() == ".ths") {
    out.push_back(target);
  }
}

std::vector<fs::path> filesFor(const std::vector<std::string> &targets) {
  std::vector<fs::path> all;
  for (const std::string &t : targets) {
    const fs::path path = normalizedPath(fs::path(t));
    std::error_code ec;
    if (path.filename() == "thesis.toml" ||
        (fs::is_directory(path, ec) && fs::is_regular_file(path / "thesis.toml", ec)))
      all.push_back(path);
    else filesIn(path, all);
  }
  return all;
}

/// 打印时用的相对路径（和 `path.relative(process.cwd(), file)` 一样简短）。
///
/// 只有真的在当前目录下才剥前缀；`../examples/x.ths` 这种保持原样。
/// Windows 上按 `\` 连接，和旧版输出对齐。
std::string label(const fs::path &file) {
  fs::path shown = file;
  std::error_code ec;
  fs::path cwd = fs::current_path(ec);
  if (!ec) {
    auto base = cwd.begin();
    auto cur = file.begin();
    bool allMatched = true;
    for (; base != cwd.end(); ++base, ++cur) {
      if (cur == file.end() || *base != *cur) {
        allMatched = false;
        break;
      }
    }
    if (allMatched && cur != file.end()) {
      shown = fs::path();
      for (; cur != file.end(); ++cur) shown /= *cur;
    }
  }
  std::string text = shown.string();
#ifdef _WIN32
  std::replace(text.begin(), text.end(), '/', '\\');
#endif
  return text;
}

Compiled load(const fs::path &target) {
  PackageGraph graph = resolvePackage(target);
  // 依赖包的根也算「允许导入的范围」：它们与入口包不在同一棵树里，但
  // `import` 仍写相对路径。见 `imports.h` 的 `sharedRoots`。
  Compiled compiled = loadImports(graph.entries, graph.entry, graph.root, graph.roots);
  // 编译缓存（7.1）的输入清单：包入口；`cacheKeyFor` 再把每个入口的传递
  // import 展开。放在这里是因为只有 `load` 看得见包解析的结果。
  compiled.inputFiles = graph.entries;
  return compiled;
}

/* ---------- 7.2 单文件脚本 ----------
 *
 * 设计稿：specs/single-file-script-design.md。这里只留结论。
 *
 * 一个 `.ths` 文件的头部可以写依赖（`#!dep …`，见 package.cpp 的
 * `readScriptHeader`）。这一节把那些声明变成**可导入的模块**：
 *
 *   声明 → 缓存目录（内容寻址）→ 依赖的 src/main.ths → 一个别名
 *
 * 缓存用 4.2 的 `.thesis/packages/<hash>/`，取件用 4.2 的 `fetchGitVerifyOnly`，
 * 哈希不符报 4.2 的 `T0470`，离线和 4.2 的 `T0471` 同义。7.2 没有另起一套
 * 取件路径 —— 它只是把「读哪个文件里的声明」换成了脚本头。
 */

std::vector<fs::path> fetchScriptDependencies(const ResolvedScript &script, bool offline);

/// 读脚本、解释依赖。`offline` 为真时不联网。
ResolvedScript resolveScript(const fs::path &file, bool offline) {
  std::error_code ec;
  const fs::path abs = fs::absolute(file, ec).lexically_normal();
  if (ec) throw ThesisError("无法解析路径 " + file.string() + ": " + ec.message());
  std::ifstream in(abs, std::ios::binary);
  if (!in) throw ThesisError("读不了文件:打开 " + abs.string() + " 失败").withFile(abs.string());
  std::ostringstream buffer;
  buffer << in.rdbuf();
  ResolvedScript script;
  script.file = abs;
  script.header = readScriptHeader(buffer.str(), label(abs));
  const std::vector<fs::path> roots = fetchScriptDependencies(script, offline);
  for (size_t i = 0; i < script.header.deps.size(); ++i) {
    const ScriptDependency &dep = script.header.deps[i];
    script.depEntries.push_back(dependencyEntry(roots[i], dep, label(abs)));
    script.depKeys.push_back(dep.key);
  }
  return script;
}

/// 这个 `.ths` 文件有没有依赖声明？没有就完全走老路径（一个字节都不变）。
///
/// 为什么先问一句而不是「读头部 → 空就照旧」：`#!dep` 只有在头部区里才有效，
/// 而**绝大多数** `.ths`（examples/、fixtures/）根本没有这一行。先扫一遍
/// 能让它们连一次头部解析都不付。
///
/// **扫全文，不是只扫头部。** 这一点是踩出来的：只扫头部时，一个写在 `fn` 之后
/// 的 `#!dep` 会让这里返回 false，于是 `loadTarget` 走老路径，而设计稿 §3.4
/// 承诺「头部之外的 `#!dep` 报 T0473」—— 那条诊断永远到不了。粗筛的条件必须是
/// 「文件里有没有 `#!dep`」，而不是「头部里有没有」：**筛宽了只会多解析一次，
/// 筛窄了会漏诊断。**
///
/// 代价是一次全文读。但 `load` 本来就要读这个文件，而且这里只做一次子串查找。
bool hasScriptDependencies(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return false;
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str().find("#!dep") != std::string::npos;
}

/* ---------- check ---------- */

/// 定义在 `collectExamples` 后面:它要先收集每条 example 的调用。
void checkProgram(Compiled &compiled);

/// 这个目标是不是「带脚本头的单文件」。
bool isScript(const fs::path &file) {
  return file.extension() == ".ths" && hasScriptDependencies(file);
}

/// 读一个目标（单文件或包目录），按需解释脚本头。
///
/// 为什么 `check` 也要取件：脚本里的 `#!dep` 决定了它有哪些名字。不取件，一个
/// 完全正确的脚本会因为 `half` 未定义而失败 —— 那是把人往错方向带的诊断。
/// `--offline` 让这一步只碰磁盘（`resolveScript` 里判）。
Compiled loadTarget(const fs::path &file, bool offline) {
  if (!isScript(file)) return load(file);
  const ResolvedScript script = resolveScript(file, offline);
  // 依赖先入表（`entries` 里排在脚本前面），脚本自己是 entry。这正是
  // `loadImports` 对 `thesis.toml` 项目做的事：非 entry 的包**不带名字前缀**地
  // 导出，所以依赖的公开名字在脚本里直接可用（设计稿 §5.1）。
  std::vector<fs::path> entries = script.depEntries;
  entries.push_back(script.file);
  // 单文件脚本没有 `thesis.toml`：项目根就是它所在的目录，于是产物里嵌的是
  // 文件名 —— 换个 checkout 路径生成的 IR / 产物仍然逐字节相同。
  return loadImports(entries, script.file, script.file.parent_path());
}

int cmdBuild(const std::string &target, bool staticLink, bool stats, const Style &st,
             std::ostream &out) {
  PackageGraph graph = resolvePackage(fs::path(target));
  if (graph.entries.size() == 1 && fs::path(target).extension() == ".ths")
    throw ThesisError("build 需要 thesis.toml 项目");
  Compiled compiled = load(graph.root);

  // 6.8：多包项目按包构建（未变包跳过 IR 生成和出码）。单包项目继续走整程序
  // 单模块那条路 —— 一个模块里 internal 链接的性能最好，拆开没有收益。
  // `--static`（6.6）两条路都支持：包构建把链接模式带进缓存键。
  std::string built;
  std::vector<PackageBuildInfo> packages;
  if (graph.entries.size() > 1) {
    PackageBuildResult result = buildExecutablePackages(compiled, graph, staticLink);
    built = std::move(result.exe);
    packages = std::move(result.packages);
  } else {
    // 单包：缓存粒度就是整个程序（和 7.1 的 exe 缓存同一套键）。
    PackageBuildInfo info;
    info.root = graph.root;
    info.entry = graph.entry.string();
    if (cacheEnabled()) {
      info.key = cacheKeyFor(compiled, staticLink ? "exe-static" : "exe", false);
      info.hit = !cacheLookup(info.key).empty();
    }
    built = buildExecutable(compiled, staticLink);
    packages.push_back(info);
  }

  std::filesystem::path destination = graph.root / "build";
  std::error_code ec;
  fs::create_directories(destination, ec);
  if (ec) throw ThesisError("无法创建构建目录 " + destination.string() + ":" + ec.message());
  fs::path output = destination / graph.root.filename();
#ifdef _WIN32
  output += ".exe";
#endif
  fs::copy_file(built, output, fs::copy_options::overwrite_existing, ec);
  if (ec) throw ThesisError("无法写入构建产物 " + output.string() + ":" + ec.message());
  // P0-4：调试构建的 PDB 要和 exe 放在一起。exe 是在临时目录里链出来的，
  // 链接器把 PDB 写在它旁边；不搬走的话，它随临时目录一起被删掉，断点就没东西可读。
  if (debugInfoEnabled()) {
    fs::path pdb = fs::path(built);
    pdb.replace_extension(".pdb");
    if (fs::exists(pdb)) {
      fs::path target = output;
      target.replace_extension(".pdb");
      fs::copy_file(pdb, target, fs::copy_options::overwrite_existing, ec);
    }
  }
  discardBuild(built, 0);

  if (stats) {
    // 先按名字对齐，再逐包一行。名字是包根目录名（`thesis.toml` 旁边那个）。
    size_t width = 0;
    for (const PackageBuildInfo &info : packages) {
      const size_t size = info.root.filename().string().size();
      if (size > width) width = size;
    }
    size_t hits = 0;
    for (const PackageBuildInfo &info : packages) {
      std::string name = info.root.filename().string();
      if (name.empty()) name = "?";
      if (info.hit) ++hits;
      out << "  " << st.dim("包") << "   " << name
          << std::string(width - name.size(), ' ') << "  "
          << (info.hit ? st.green("命中") : st.bold("未命中")) << "\n";
    }
    out << "  " << st.dim("命中") << " " << hits << "/" << packages.size() << " 个包";
    if (!cacheEnabled()) out << "（THESIS_CACHE=off：全部按未命中处理）";
    out << "\n";
  }
  out << st.green("built") << "    " << output.string() << "\n";
  if (staticLink) out << st.dim("         静态 CRT 链接（不依赖 VC++ 运行库）") << "\n";
  return 0;
}

/* ---------- cache ---------- */

/// `thesis cache --stats`：报缓存目录、条目数、总字节数和开关状态。
/// `thesis cache --clear`：清空缓存目录（下次运行自动重建）。
int cmdCache(const std::vector<std::string> &args, const Style &st, std::ostream &out) {
  if (args.size() != 1 || (args[0] != "--stats" && args[0] != "--clear"))
    throw ThesisError("用法: thesis cache --stats | --clear");

  const fs::path dir = cacheDirectory();
  if (args[0] == "--clear") {
    cacheClear();
    out << st.green("已清空") << " " << dir.string() << "\n";
    return 0;
  }

  const CacheStats stats = cacheStats();
  out << st.bold("缓存") << " " << dir.string() << "\n";
  out << "  " << st.dim("状态") << "   " << (cacheEnabled() ? "启用" : "已关闭（THESIS_CACHE=off）")
      << "\n";
  out << "  " << st.dim("条目") << "   " << stats.entries << "\n";
  out << "  " << st.dim("字节") << "   " << stats.bytes << "\n";
  return 0;
}

/* ---------- run ---------- */

/// 程序里有没有 `extern fn`（4.1）。有的话 **`run` 必须走 AOT**：
/// JIT 只认识 `jit.cpp` 里那张符号表，C 库的符号不在里面——`library "z"` 这种
/// 链接期才能解析的东西，进程内 JIT 没有地方去解析。这不是缺陷，是两条路的
/// 分工：JIT 给「改一行就跑」的脚本，AOT 给「要连外部代码」的程序。
/// 所以这里**自动**退回 AOT，而不是让用户先撞一次「JIT 找不到符号」。
bool hasExternalDecls(const Program &program) {
  for (const Decl &d : program.decls)
    if (d.kind == Decl::External) return true;
  return false;
}

int cmdRun(const std::string &file, bool offline, const std::vector<std::string> &programArgs,
           const Style &st, std::ostream &out, const std::string &arg0, bool aot) {
  // `arg0` 留给将来（JIT 路径拿它当 argv[0] 的代替品）；现在两条路都不需要它。
  (void)arg0;
  // `loadTarget` 认脚本头的依赖声明（7.2）：`offline` 时只用缓存里已有的依赖。
  Compiled compiled = loadTarget(fs::path(file), offline);
  for (const Warning &w : compiled.warnings) {
    out << st.dim("warning:") << " " << w.message << "\n";
  }
  out.flush();

  // 默认走**进程内 JIT**：不起链接器、不起 clang、不起子进程（ROADMAP 7.1）。
  // `--build` / `--aot` 回到原来那条「链成真二进制再起子进程」的路——给要分发
  // 产物、或者要看真实进程行为的场景留一个出口。
  // 声明了 `extern fn` 的程序自动走 AOT（见 `hasExternalDecls`）。
  if (!aot && !hasExternalDecls(compiled.program)) return runInJit(compiled, programArgs);

  requireToolchain();
  const std::string exe = buildExecutable(compiled);
  // `thesis run <文件> [程序参数…]`：文件之后的位置参数原样交给被构建的程序
  // （ROADMAP 2.2 标准①要靠它才跑得起来）。
  const int64_t code = inheritProcess(exe, programArgs);
  discardBuild(exe, code);
  // 命令行退出码要回到 int:用低 8 位以外的没有意义,直接截。
  return static_cast<int>(code);
}

/* ---------- 调试 ---------- */

int cmdTokens(const std::string &file, const Style &st, std::ostream &out) {
  Compiled compiled = load(fs::path(file));
  for (const Token &t : compiled.tokens) {
    if (t.kind == TokenKind::Newline) {
      out << st.dim("NEWLINE") << "\n";
      continue;
    }
    std::string value;
    switch (t.vk) {
      case ValueKind::None: break;
      case ValueKind::Int: value = std::to_string(t.intValue); break;
      case ValueKind::Symbol: value = debugQuote(t.strValue); break;
      case ValueKind::Text: value = jsonQuote(t.strValue); break;
    }
    // 类型名和值之间固定 9 列宽（padEnd(8) + 1 个空格）。
    std::string padded(t.kindName());
    if (padded.size() < 8) padded += std::string(8 - padded.size(), ' ');
    out << padded << " " << value << "  " << st.dim("@" + std::to_string(t.line) + ":" +
                                                      std::to_string(t.col)) << "\n";
  }
  return 0;
}

int cmdAst(const std::string &file, std::ostream &out) {
  Compiled compiled = load(fs::path(file));
  out << programToJson(compiled.program) << "\n";
  return 0;
}

/// 打印前端生成的 LLVM IR。
///
/// 这是排查后端问题时最有用的命令——比看汇编近得多,又能看出所有类型和
/// 基本块是不是对的。不需要 clang 也能用:这一段只建模块,不落盘、不链接。
int cmdEmit(const std::string &file, std::ostream &out) {
  Compiled compiled = load(fs::path(file));
  out << compileIR(compiled);
  return 0;
}

/* ---------- 码表 ---------- */

/// 列出全部诊断码。发现不了的东西就没法用——`explain` 需要一个入口。
int cmdCodes(std::ostream &out) {
  for (size_t i = 0; i < diagCodeCount(); ++i) {
    DiagCode code = diagCodeAt(i);
    // 编号补足 8 列,标题从第 9 列开始;和 tokens 那种定宽对齐同一个路子。
    std::string id = codeId(code);
    id += std::string(8 - id.size(), ' ');
    out << id << codeTitle(code) << "\n";
  }
  out << "\n" << diagCodeCount() << " 条诊断码；thesis explain T0101 看某一条的说明\n";
  return 0;
}

int cmdExplain(const std::string &id, std::ostream &out) {
  DiagCode code = codeFromId(id);
  if (code == DiagCode::None) {
    throw ThesisError("没有 " + id + " 这个诊断码").withHint("thesis codes 列出全部码表");
  }
  out << id << "  " << codeTitle(code) << "\n\n" << stdoutText().displayable(codeExplain(code))
      << "\n";
  return 0;
}

/* ---------- format ---------- */

int cmdFormat(const std::vector<std::string> &args, std::ostream &out) {
  const bool check = !args.empty() && args[0] == "--check";
  if (args.size() != (check ? 2u : 1u) || args.back() == "--check")
    throw ThesisError("用法: thesis format [--check] <文件>");
  const std::string &file = args.back();
  std::error_code ec;
  if (!fs::is_regular_file(fs::path(file), ec))
    throw ThesisError("不是可读的普通文件: " + file).withFile(file);
  std::ifstream in(fs::path(file), std::ios::binary);
  if (!in) throw ThesisError("读不了 " + file).withFile(file);
  std::ostringstream buf;
  buf << in.rdbuf();
  if (in.bad()) throw ThesisError("读取失败: " + file).withFile(file);
  const std::string source = buf.str();
  const std::string formatted = formatSource(source, file);
  // 排版必须是不动点:再排一次还是它自己。否则 `--check` 永远报差异,
  // 调用方写回文件也永远收敛不了 —— 这是一条便宜的不变量,值得每次断言。
  if (formatSource(formatted, file) != formatted)
    throw ThesisError("formatter 不是幂等的: " + file).withFile(file);
  if (check) return formatted == source ? 0 : 1;
#ifdef _WIN32
  // Prevent CRT newline translation from changing CRLF inside raw literals.
  out.flush();
  const int mode = _setmode(_fileno(stdout), _O_BINARY);
  if (mode == -1) throw ThesisError("无法设置 formatter 输出模式");
#endif
  out.write(formatted.data(), static_cast<std::streamsize>(formatted.size()));
  out.flush();
#ifdef _WIN32
  _setmode(_fileno(stdout), mode);
#endif
  if (!out) throw ThesisError("formatter 输出失败");
  return 0;
}

/* ---------- 4.2 包管理 ---------- */

/// 这一节的全部流程都在**进程内**驱动 git：`thesis add` / `fetch` 自己不实现任何
/// 网络协议，只调 `git`（`ls-remote` 解析提交、`clone` 取内容）。设计稿
/// specs/package-manager-design.md §4 / §8 写了为什么不自己做：认证、镜像、
/// 凭据存储各是另一件事的量，而 git 已经把它们做好了。

/// 跑一条 git 命令并**捕获**输出；非 0 退出码转成 `T0472`。`cwd` 为空表示
/// 用当前目录。
std::vector<std::string> stripFlags(const std::vector<std::string> &argv, ErrorFormat &format,
                                     bool &leakCheck) {
  // ROADMAP 3.1 把机器接口写成 `check --format=json`，而既有名字是
  // `--error-format=json`。两个都收：写工具的人不该猜哪个才对。
  const std::string prefix = "--error-format=";
  const std::string shortPrefix = "--format=";
  std::vector<std::string> rest;
  for (size_t i = 0; i < argv.size(); ++i) {
    const std::string &a = argv[i];
    // `--` 之后原样交给子命令：`thesis run 工具 -- group --key r f.csv`。
    // 不切这一刀，程序自己的 `--key` 会被这一层当成未知选项（2.2 的待定缺口）。
    if (a == "--") {
      for (size_t j = i + 1; j < argv.size(); ++j) rest.push_back(argv[j]);
      break;
    }
    if (a.rfind(prefix, 0) == 0 || a.rfind(shortPrefix, 0) == 0) {
      const bool shortForm = a.rfind(shortPrefix, 0) == 0;
      const std::string value = a.substr((shortForm ? shortPrefix : prefix).size());
      if (value == "human") format = ErrorFormat::Human;
      else if (value == "short") format = ErrorFormat::Short;
      else if (value == "json") format = ErrorFormat::Json;
      else
        throw ThesisError(std::string(shortForm ? "--format" : "--error-format") +
                              " 只认 human / short / json，给的是 " + value)
            .withHint("例子：thesis check --format=json a.ths");
      continue;
    }
    if (a == "--leak-check") {
      leakCheck = true;
      continue;
    }
    // `-g` / `--debug`（4.6）：和 `THESIS_DEBUG_INFO=1` 等价。就地生效，
    // 因为发射器和链接器都只读 `debugInfoEnabled()`。
    if (a == "-g" || a == "--debug") {
      setDebugInfoEnabled(true);
      continue;
    }
    // `--offline` 落到子命令自己的参数解析里（`cmdFetch` / `cmdAdd` 各自认；
    // 7.2 起 `run` / `check` 也认，见 `runCli`）。这里只是**放行**，不然会被当成
    // 未知选项 —— `run` 的文件之后可能还有程序参数，而 `--offline` 在那之后
    // 是**程序**的选项，不该被这一层吃掉。
    if (a == "--offline") {
      rest.push_back(a);
      continue;
    }
    // 7.3 的 workbench / example add 自己的选项，同样只是**放行**：真解析在
    // cmdWorkbench / cmdExampleAdd 里。
    if (a.rfind("--poll=", 0) == 0) {
      rest.push_back(a);
      continue;
    }
    if (a == "--once" || a == "--json" || a == "--dry-run") {
      rest.push_back(a);
      continue;
    }
    // `--rev <提交>` 同理（只有 `thesis add` 认）。
    // 只能按 `--rev=` 写：`stripFlags` 是**先**把所有 `--` 开头的都过一遍的，
    // 那时还看不出谁是 `--rev` 的值 —— 放行裸 `--rev` 会让下一个位置参数
    // 被当成未知选项。所以 `add` 里两种写法都收，命令行只留一种。
    if (a.rfind("--rev=", 0) == 0) {
      rest.push_back(a);
      continue;
    }
    // `docs` 的两个选项也走同一条路：`--output-format=<…>` 和 `--out=<文件>` /
    // `--out <文件>`。`--out` 的取值不能以 `--` 开头，所以裸写法是安全的。
    if (a.rfind("--output-format=", 0) == 0) {
      rest.push_back(a);
      continue;
    }
    if (a == "--out" || a == "--output-format") {
      rest.push_back(a);
      continue;
    }
    if (a.rfind("--out=", 0) == 0) {
      rest.push_back(a);
      continue;
    }
    // `--jit-host` 是命令本身,不是选项:它必须原样留着给 runCli 分派到宿主模式。
    if (a == kJitHostCommand) {
      rest.push_back(a);
      continue;
    }
    // `cache --stats` / `cache --clear` 的开关跟着命令走，不是全局选项；
    // `build --stats`（6.8）同理。
    if ((a == "--stats" || a == "--clear") && !rest.empty() && rest[0] == "cache") {
      rest.push_back(a);
      continue;
    }
    // `build --static`（ROADMAP 6.6）/ `build --stats`（6.8）同理：它们属于 build，
    // 不是全局选项。
    if ((a == "--static" || a == "--stats") && !rest.empty() && rest[0] == "build") {
      rest.push_back(a);
      continue;
    }
    // `run --aot|--build` 同理：它属于 run，不是全局选项。
    if ((a == "--aot" || a == "--build") && !rest.empty() && rest[0] == "run") {
      rest.push_back(a);
      continue;
    }
    // `--version` 是**第一个**参数时是命令本身（2.8），不是全局选项：
    // 放行给 `runCli`，由它打印版本并返回 0。
    if (a == "--version" && rest.empty()) {
      rest.push_back(a);
      continue;
    }
    // `thesis add … --version <区间>`（4.2 版本求解）：属于 add，不是全局选项。
    if (!rest.empty() && rest[0] == "add" &&
        (a == "--version" || a.rfind("--version=", 0) == 0)) {
      rest.push_back(a);
      continue;
    }
    // `thesis add … --registry <包全名>`：属于 add，不是全局选项
    // （specs/registry-design.md §5）。
    if (!rest.empty() && rest[0] == "add" &&
        (a == "--registry" || a.rfind("--registry=", 0) == 0)) {
      rest.push_back(a);
      continue;
    }
    if (a.rfind("--", 0) == 0 && a != "--help" &&
        !(a == "--check" && !rest.empty() && rest[0] == "format")) {
      throw ThesisError("未知选项 " + a).withHint("thesis --help 看全部选项");
    }
    rest.push_back(a);
  }
  if (leakCheck && (rest.empty() || (rest[0] != "test" && rest[0] != "--help" && rest[0] != "-h")))
    throw ThesisError("--leak-check 只能用于 thesis test").withHint("例子：thesis test --leak-check examples/");
  return rest;
}

/// 同一个 `ThesisError` 的三种渲染。
///
/// 三者读的是同一组字段，所以「人看到的」和「工具看到的」不可能对不上——
/// 这也是为什么错误码可以后加：加在结构上，而不是加在某一种文案里。
std::string renderImpl(const ThesisError &err, ErrorFormat format) {
  switch (format) {
    case ErrorFormat::Short: return err.formatShort();
    case ErrorFormat::Json: return err.formatJson();
    case ErrorFormat::Human: break;
  }
  return err.format();
}

const char *const kUsage =
    "用法: thesis <命令> [选项] <文件或目录>\n"
    "\n"
    "  check    只做检查（词法 / 语法 / 规则）\n"
    "  test     跑文件里所有的 example（需要 LLVM）\n"
    "  build    构建项目到 build/（--static 静态 CRT；--stats 每包命中情况）\n"
    "  run      编译并执行 main（进程内 JIT，不经链接器），文件后的参数转发给程序\n"
    "  cache    编译缓存：--stats 看状态，--clear 清空\n"
    "  emit     打印生成的 LLVM IR\n"
    "  tokens   打印 token 流（调试）\n"
    "  ast      打印 AST（调试）\n"
    "  format   格式化单个文件到 stdout（--check 只检查）\n"
    "  codes    列出全部诊断码\n"
    "  new      建一个新包：thesis.toml + 一个能跑能测的 src/main.ths\n"
    "           thesis new <目录>\n"
    "  --version  打印版本（安装器与脚本用它判断是否要升级）\n"
    "  explain  讲清一条诊断码（thesis explain T0101）\n"
    "\n"
    "交互（ROADMAP 7.3，见 cpp/docs/workbench.md）:\n"
    "  workbench 监听一个文件：改了函数体就只重跑**受影响的** example，打印增量结果\n"
    "           thesis workbench <文件> [--poll=<毫秒>] [--once] [--json]\n"
    "  example add  试出来的调用一键存成 example（跑一次拿到返回值，插到 intent 之后）\n"
    "           thesis example add <文件> <函数> \"<调用>\" [<期望值>] [--dry-run]\n"
    "\n"
    "包（thesis.toml / thesis.lock，见 cpp/docs/packages.md）:\n"
    "  add      加一个 git 依赖：解析到提交、算内容哈希、写进 thesis.toml 和锁文件\n"
    "           thesis add <git 地址> [--rev <提交>]\n"
    "  fetch    按锁文件取依赖、逐个核对哈希（--offline 只用缓存）\n"
    "  api-diff 比较两个版本的公开签名与 example（退出码 1 = 有破坏性变更）\n"
    "           thesis api-diff <旧> <新>\n"
    "  docs     由公开函数的 intent 和 example 生成包页面（不需要另写文档）\n"
    "           thesis docs [<包路径>] [--output-format=markdown|html] [--out <文件>]\n"
    "  audit    列出每个包从公开签名里能拿到的能力（直接 + 传递依赖）\n"
    "           thesis audit [<包路径>] [--format=json]\n"
    "\n"
    "单文件脚本（依赖写在文件头 #!dep，见 cpp/docs/scripts.md）:\n"
    "  run      文件头的 #!dep 里的依赖按内容哈希取用/命中缓存，再跑 main\n"
    "           thesis run [--offline] <脚本.ths> [程序参数…]\n"
    "  scripts  只列脚本头的依赖和缓存命中情况，不编译、不取件\n"
    "           thesis scripts <文件或目录>\n"
    "\n"
    "选项:\n"
    "  --error-format=human|short|json   诊断怎么打印（默认 human）\n"
    "  --format=human|short|json         同上（ROADMAP 3.1 的机器接口名字）\n"
    "  --leak-check                      test 逐例检查对象数和字节数回到基线\n"
"  --offline                         fetch / run / check 只用磁盘上已有的依赖\n"
    "                                    （add 和 scripts 不接受）\n"
    "  --aot / --build                   run 回到 AOT：链成真二进制再起子进程\n"
    "  --static                          build 用静态 CRT 链接（产物不依赖 VC++ 运行库）\n"
    "  -g / --debug                      build / test / run --aot 生成调试信息（行号 + PDB）\n"
    "\n"
    "例子:\n"
    "  thesis test examples/\n"
    "  thesis run  examples/main.ths\n"
"  thesis run  --aot examples/main.ths     # 走 AOT，要真二进制时用\n"
    "  thesis run  --offline tool.ths\n"
    "  thesis scripts tool.ths\n"
    "  thesis emit examples/greet.ths\n"
    "  thesis check --error-format=json examples/bad.ths\n"
    "  thesis add https://github.com/kxpw/thesis-json\n"
    "  thesis fetch --offline\n"
    "  thesis api-diff ../v1 ../v2\n"
    "  thesis docs --output-format=markdown --out API.md\n"
    "  thesis audit --format=json";


/// `cli_internal.h` 的那一份：`cmd_docs.cpp` 也要按同一种格式渲染诊断。
std::string render(const ThesisError &err, ErrorFormat format) {
  return renderImpl(err, format);
}

namespace {

int runCli(const std::vector<std::string> &argv, std::ostream &out, ErrorFormat errorFormat,
           bool leakCheck) {
  Style st = Style::detect();

  if (argv.empty()) {
    out << kUsage << "\n";
    return 0;
  }
  const std::string &cmd = argv[0];
  // 宿主模式:同一个二进制,另一条入口。它不解析任何命令行选项。
  if (cmd == kJitHostCommand) throw ThesisError("JIT host disabled pending IPC authentication and stream fixes");
  if (cmd == "-h" || cmd == "--help") {
    out << kUsage << "\n";
    return 0;
  }
  // 2.8：安装器与用户要问的第一件事。版本身份只来自 CMake（`project(VERSION)`），
  // 不在源码里再写一个字面量 —— 两处会漂。
  if (cmd == "-V" || cmd == "--version" || cmd == "version") {
    out << "thesis " << THESIS_VERSION << "\n";
    return 0;
  }
  if (cmd == "codes") return cmdCodes(out);

  std::vector<std::string> args(argv.begin() + 1, argv.end());
  // 4.2 的 `fetch` / `docs` 没有位置参数也能跑（用当前目录的 thesis.toml），
  // 所以「没有参数就打印用法」这条只管别的命令。
  const bool acceptsNoArgs = cmd == "fetch" || cmd == "docs" || cmd == "audit";
  if (args.empty() && !acceptsNoArgs) {
    std::cerr << kUsage << "\n";
    return 1;
  }

  if (cmd == "new") return cmdNew(args, out);
  if (cmd == "format") return cmdFormat(args, out);
  // `--offline` 在 run / check / scripts 上是一个**选项**，在 fetch / add 上由那两条
  // 命令各自解析（stripFlags 只是放行，见下）。这里在分派前摘掉：
  //
  //   * `run` 只认**文件之前**的那一个 —— 文件之后的参数要原样交给被构建的程序
  //     （ROADMAP 2.2 标准①），把 `--offline` 从那里吃掉就等于改程序看到的东西。
  //   * `check` / `scripts` 没有程序参数，任意位置都收。
  bool offline = false;
  if (cmd == "run") {
    while (!args.empty() && args.front() == "--offline") {
      offline = true;
      args.erase(args.begin());
    }
    if (args.empty()) {
      std::cerr << kUsage << "\n";
      return 1;
    }
  } else if (cmd == "check" || cmd == "scripts") {
    for (size_t i = 0; i < args.size();) {
      if (args[i] != "--offline") {
        ++i;
        continue;
      }
      offline = true;
      args.erase(args.begin() + i);
    }
    if (args.empty()) {
      std::cerr << kUsage << "\n";
      return 1;
    }
  }

  if (cmd == "check") return cmdCheck(args, offline, st, out, errorFormat);
  if (cmd == "test") return cmdTest(args, st, out, errorFormat, leakCheck);
  // 7.3：交互。两条都是「批处理」，不读表达式、不维持求值状态。
  if (cmd == "workbench") return cmdWorkbench(args, st, out);
  if (cmd == "example") {
    // 7.3 目前只有 `add` 一个子命令；形状留在这里，后面的子命令往这条路上加。
    if (args.empty() || args[0] != "add")
      throw ThesisError("example 只有 add 一个子命令")
          .withHint("例子：thesis example add <文件> <函数> \"<调用>\"");
    return cmdExampleAdd(std::vector<std::string>(args.begin() + 1, args.end()), st, out);
  }
  if (cmd == "build") {
    // `build [--static] [--stats] <项目目录>`：开关位置不限，但只认一个位置参数——
    // 多出来的参数以前被静默忽略，`thesis build app --static` 会悄悄丢掉静态链接。
    bool staticLink = false;
    bool stats = false;
    std::vector<std::string> positional;
    for (const std::string &a : args) {
      if (a == "--static") {
        staticLink = true;
        continue;
      }
      if (a == "--stats") {
        stats = true;
        continue;
      }
      positional.push_back(a);
    }
    if (positional.size() != 1)
      throw ThesisError("用法: thesis build [--static] [--stats] <项目目录>")
          .withHint("build 只接受一个项目目录；--static / --stats 可以写在目录前后");
    return cmdBuild(positional[0], staticLink, stats, st, out);
  }
  if (cmd == "cache") return cmdCache(args, st, out);
  if (cmd == "run") {
    // `run [--aot|--build] <文件> [程序参数…]`：开关必须在文件**之前**，文件
    // 之后的一律是程序参数（ROADMAP 2.2 的转发约定）。
    bool aot = false;
    if (args[0] == "--aot" || args[0] == "--build") {
      aot = true;
      args.erase(args.begin());
      if (args.empty()) {
        std::cerr << kUsage << "\n";
        return 1;
      }
    }
    return cmdRun(args[0], offline, std::vector<std::string>(args.begin() + 1, args.end()), st, out,
                  args[0], aot);
  }
  if (cmd == "scripts") {
    // `scripts` 只读头部、不取件，所以 `--offline` 没有意义。明确拒绝比静默忽略好：
    // 一个「看起来会改变的开关」被忽略，会让人以为自己验的是离线路径。
    if (offline)
      throw ThesisError("thesis scripts 不接受 --offline")
          .withHint("scripts 本来就不联网：它只读脚本头、看缓存里有没有那个内容哈希。"
                    "要验证离线能不能跑，用 thesis run --offline <脚本>");
    return cmdScripts(args, st, out, errorFormat);
  }
  if (cmd == "tokens") return cmdTokens(args[0], st, out);
  if (cmd == "ast") return cmdAst(args[0], out);
  if (cmd == "emit") return cmdEmit(args[0], out);
  if (cmd == "explain") return cmdExplain(args[0], out);
  // 4.2：四个包命令。`add` / `fetch` / `docs` 的第一个位置参数**可以**省略
  // （用当前目录），所以这里不能像上面那样先要求 args 非空。
  if (cmd == "add") return cmdAdd(args, st, out);
  if (cmd == "fetch") return cmdFetch(args, st, out);
  if (cmd == "api-diff") return cmdApiDiff(args, st, out, errorFormat);
  if (cmd == "docs") return cmdDocs(args, st, out);
  if (cmd == "audit") return cmdAudit(args, st, out, errorFormat);

  std::cerr << "未知命令 " << cmd << "\n\n" << kUsage << "\n";
  return 1;
}

}  // namespace

/* ---------- 入口 ---------- */

int mainCli(const std::vector<std::string> &argv) {
  stdoutText().attach(std::cout);
  std::ostream &out = std::cout;
  ErrorFormat format = ErrorFormat::Human;
  bool leakCheck = false;
  try {
    // 先摘选项再调用:实参的求值顺序没有规定,写在同一个调用里时 MSVC 会先把
    // `format` 按值拷走(还是 Human),`check` 逐文件报错就永远不认 --error-format。
    const std::vector<std::string> rest = stripFlags(argv, format, leakCheck);
    int code = runCli(rest, out, format, leakCheck);
    out.flush();
    stdoutText().flush();
    return code;
  } catch (ThesisError &err) {
    Style st = Style::detect();
    out.flush();
    // 机器读的格式不能带颜色：转义序列会混进 JSON 字符串里。
    std::string text = render(err, format);
    std::cerr << (format == ErrorFormat::Human ? st.red(text) : text) << "\n";
    return 1;
  } catch (std::exception &err) {
    // 走到这里说明是内部不一致（LLVM 抛的东西、越界……）。
    // 给一行诊断，不要甩一屏 backtrace 给使用者。
    out.flush();
    std::cerr << "内部错误：" << err.what() << "（这是 bug，不是你的程序的问题）\n";
    return 1;
  }
}

/// 主线程的栈在 Windows 上只有 1 MB，而语法分析和求值都是递归的：
/// 一轮深嵌套的表达式在 debug 构建里能吃掉好几 KB 一层。
///
/// 所以整个程序跑在显式指定栈大小的线程上，让「嵌套太深」这件事
/// 只由语言自己的深度上限决定，而不是由操作系统的默认值决定。
int cliExitCode(int argc, char **argv, unsigned stackBytes) {
  std::vector<std::string> args;
  args.reserve(static_cast<size_t>(argc > 0 ? argc - 1 : 0));
  for (int i = 1; i < argc; ++i) args.push_back(std::string(argv[i]));

#ifdef _WIN32
  struct Pack {
    std::vector<std::string> *argv;
    int code;
  } pack{&args, 1};

  uintptr_t handle = _beginthreadex(
      nullptr, stackBytes,
      [](void *p) -> unsigned {
        auto *pack = static_cast<Pack *>(p);
        pack->code = mainCli(*pack->argv);
        return static_cast<unsigned>(pack->code);
      },
      &pack, 0, nullptr);
  if (handle == 0) {
    std::cerr << "无法创建主线程\n";
    return 1;
  }
  WaitForSingleObject(reinterpret_cast<HANDLE>(handle), INFINITE);
  CloseHandle(reinterpret_cast<HANDLE>(handle));
  return pack.code;
#else
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, stackBytes);
  struct Pack {
    std::vector<std::string> *argv;
    int code;
  } pack{&args, 1};
  pthread_t thread;
  if (pthread_create(&thread, &attr,
                     [](void *p) -> void * {
                       auto *pack = static_cast<Pack *>(p);
                       pack->code = mainCli(*pack->argv);
                       return nullptr;
                     },
                     &pack) != 0) {
    std::cerr << "无法创建主线程\n";
    return 1;
  }
  pthread_attr_destroy(&attr);
  pthread_join(thread, nullptr);
  return pack.code;
#endif
}

}  // namespace thesis
