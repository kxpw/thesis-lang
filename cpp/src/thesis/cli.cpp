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

namespace {

fs::path normalizedPath(fs::path path) { return path.lexically_normal(); }

/// 诊断的三种渲染形状。放在最前面是因为 `check` 也要按它选输出 ——
/// 它的失败发生在 `mainCli` 的 catch 之外(逐文件继续),得自己 render。
enum class ErrorFormat { Human, Short, Json };

/// 同一个 `ThesisError` 的三种渲染(定义在下面,`check` 先用)。
std::string render(const ThesisError &err, ErrorFormat format);

/* ---------- 颜色 ---------- */

struct Style {
  bool on = false;

  static Style detect() {
    Style s;
    if (std::getenv("NO_COLOR") != nullptr) return s;
#ifdef _WIN32
    s.on = _isatty(_fileno(stdout)) != 0;
#else
    s.on = isatty(fileno(stdout)) != 0;
#endif
    return s;
  }

  std::string paint(const char *code, const std::string &s) const {
    if (!on) return s;
    return "\x1b[" + std::string(code) + "m" + s + "\x1b[0m";
  }
  std::string red(const std::string &s) const { return paint("31", s); }
  std::string green(const std::string &s) const { return paint("32", s); }
  std::string dim(const std::string &s) const { return paint("2", s); }
  std::string bold(const std::string &s) const { return paint("1", s); }
};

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
  Compiled compiled = loadImports(graph.entries, graph.entry, graph.root);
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

/// 脚本 + 它的依赖解析结果。
struct ResolvedScript {
  fs::path file;                       ///< 脚本自己的绝对路径
  ScriptHeader header;                 ///< 头部里读出来的声明
  std::vector<fs::path> depEntries;    ///< 每个依赖的 src/main.ths（顺序同 header.deps）
  std::vector<std::string> depKeys;    ///< 对应的键名（= import 的别名）
};

/// 缓存根：从脚本所在目录往上找第一个已有的 `.thesis`；都没有就用脚本旁边的。
///
/// 为什么往上找而不是固定「脚本旁边」：一个脚本放在项目里时，它在 `tools/gen.ths`，
/// 而 `.thesis/` 在项目根 —— 用项目根那一份才有「同一个依赖只存一份」的效果。
/// 找不到就落在脚本旁边，这样从任意目录跑同一个脚本，缓存位置也一致（跟着脚本走）。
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

/// 一个依赖目录的入口（`src/main.ths`）。取不到就报 `T0474`。
///
/// 「不是包」这个错误必须单独一条诊断：git 取到了、哈希也对，但这个仓库根本不是
/// 一个 thesis 包 —— 这时候 `T0470`/`T0472` 都是错的方向（设计稿 §8）。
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

/// 把脚本头的每一条声明解释成一个磁盘上的包根目录。
///
/// 定义在 4.2 那一节里（`cacheDir` / `ScratchDir` / `fetchGitVerifyOnly` 都在那儿，
/// 而这一节在它们前面）。三段，每段一句：
///   1. 缓存里有 `<hash>/` → 重算哈希核对（`T0470`），命中；
///   2. 没命中且 `offline` → `T0471`；
///   3. 没命中 → 取件到临时目录、核对哈希、通过才落进缓存。
///
/// 第 3 段和 `cmdFetch` 的第 3 段是同一件事，共用 `fetchGitVerifyOnly`：脚本没有
/// 自己的取件语义，它只是换了个「声明从哪来」。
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

int cmdCheck(const std::vector<std::string> &targets, bool offline, const Style &st,
             std::ostream &out, ErrorFormat format) {
  size_t ok = 0;
  size_t warnings = 0;
  size_t failed = 0;

  for (const fs::path &file : filesFor(targets)) {
    // 脚本头的失败（T0473 / T0470 / T0471 / T0472 / T0474）逐文件继续：那样
    // `check examples/` 不会因为一个坏脚本头就一行输出都不给。
    //
    // 但**加载失败**照旧往外抛，不进这里的 catch。`golden_tests` 的快照钉的正是
    // 「一个坏文件 → 只往 stderr 报一条诊断，stdout 一个字都没有」
    // （`err-bad-arity.ths` 那一批 90 多条）；把 `load` 也吞进来会让 stdout 多出
    // 一行「1 个文件失败」，那一批快照全变。而且那条老行为本身是对的：
    // 「我根本没读到这份程序」和「这份程序的检查没过」不是一件事。
    Compiled compiled;
    if (isScript(file)) {
      try {
        compiled = loadTarget(file, offline);
      } catch (ThesisError &e) {
        failed += 1;
        std::cerr << render(e, format) << "\n";
        continue;
      }
    } else {
      compiled = load(file);
    }
    // 推断、发射、校验都跑一遍,只是不出码不链接。`check` 承诺的是「这份程序
    // 能编译」,所以它走的必须是 `test` 那条路径的全部前半段 —— 包括每条 example
    // 的调用:期望值打印不出来之类的问题只有发了驱动才会暴露。
    try {
      checkProgram(compiled);
    } catch (ThesisError &e) {
      failed += 1;
      std::cerr << render(e, format) << "\n";
      continue;
    }
    ok += 1;
    warnings += compiled.warnings.size();
    std::string suffix;
    if (!compiled.warnings.empty()) {
      suffix = st.dim("  (" + std::to_string(compiled.warnings.size()) + " 条警告)");
    }
    out << st.green("ok") << "    " << label(file) << suffix << "\n";
    for (const Warning &w : compiled.warnings) {
      // 人读一行，工具读 JSON；两种渲染来自同一个结构，不会对不上。
      if (format == ErrorFormat::Json) {
        out << w.formatJson() << "\n";
      } else {
        out << "      " << st.dim("warning:") << " " << w.message << "\n";
      }
    }
  }

  out << "\n";
  std::string tail;
  if (warnings > 0) tail = "，" + std::to_string(warnings) + " 条警告";
  if (failed > 0) {
    out << st.red(std::to_string(failed) + " 个文件失败") << "，" << ok << " 个文件通过" << tail
        << "\n";
    return 1;
  }
  out << ok << " 个文件通过" << tail << "\n";
  return 0;
}

/* ---------- test ---------- */

struct ExampleCase {
  std::string fnName;
  std::string callText;
  std::string intent;
};

std::vector<ExampleCase> describeExamples(const std::vector<ExampleSpec> &examples) {
  std::vector<ExampleCase> cases;
  for (const auto &example : examples) {
    const auto &function = *example.owner;
    cases.push_back({function.sourceName.empty() ? function.name : function.sourceName,
                     formatExpr(*example.call), function.intent.text});
  }
  return cases;
}

/// ROADMAP 3.1：`test --format=json` 的每一行。
///
/// 形状照 ROADMAP-DETAIL §3.1 给的样例：`kind` / `file` / `fn` / `line` / `call` /
/// `status` / `expected` / `actual` / `intent`，再加上诊断行也有的 `schema_version`。
/// 与 `check` 的差别只有一处：诊断走 stderr（stdout 留给程序输出），而逐例结果是
/// **这份命令的产物**，所以走 stdout，一行一条，行序就是执行序。
std::string exampleLineJson(const fs::path &file, const ExampleCase &c, const ExampleResult &r) {
  const bool ok = r.passed && r.memoryBalanced();
  std::string out = "{";
  out += "\"schema_version\":1,";
  out += "\"kind\":\"example\",";
  out += "\"file\":" + jsonQuote(file.generic_string()) + ",";
  out += "\"fn\":" + jsonQuote(c.fnName) + ",";
  out += "\"call\":" + jsonQuote(c.callText) + ",";
  out += "\"status\":" + jsonQuote(ok ? "pass" : "fail") + ",";
  out += "\"expected\":" + jsonQuote(r.expected) + ",";
  out += "\"actual\":" + jsonQuote(r.actual) + ",";
  out += "\"intent\":" + jsonQuote(c.intent);
  if (r.leakChecked) {
    out += ",\"leak\":{";
    out += "\"objects_before\":" + std::to_string(r.objectsBefore) + ",";
    out += "\"objects_after\":" + std::to_string(r.objectsAfter) + ",";
    out += "\"bytes_before\":" + std::to_string(r.bytesBefore) + ",";
    out += "\"bytes_after\":" + std::to_string(r.bytesAfter);
    out += "}";
  }
  out += "}";
  return out;
}

void checkProgram(Compiled &compiled) {
  checkBackend(compiled, collectExampleSpecs(compiled.program));
}

/// Compile all examples once. Typed equality runs inside the native test driver;
/// the independent report carries status and display values. stdout is program output.
void writeProgramOutput(std::ostream &out, const std::string &text) {
  out.flush();
#ifdef _WIN32
  const int previousMode = _setmode(_fileno(stdout), _O_BINARY);
#endif
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  out.flush();
#ifdef _WIN32
  if (previousMode != -1) _setmode(_fileno(stdout), previousMode);
#endif
}
int cmdTest(const std::vector<std::string> &targets, const Style &st, std::ostream &out,
            ErrorFormat format, bool leakCheck) {
  // 先确认工具链在。没装的话下面每条 example 都会「失败」,
  // 那是把人往错的方向带——真正的问题和这份程序无关。
  requireToolchain();

  size_t passed = 0;
  size_t failed = 0;
  size_t memoryChecked = 0;
  size_t memoryFailures = 0;

  // `--format=json`：一行一个 JSON 对象，**不打印**给人看的那套排版。
  // 诊断仍然走 stderr（和 `check` 一致），所以 stdout 上的每一行都是结果。
  const bool machine = format == ErrorFormat::Json;
  for (const fs::path &file : filesFor(targets)) {
    Compiled compiled = load(file);
    const auto examples = collectExampleSpecs(compiled.program);
    const auto cases = describeExamples(examples);
    if (cases.empty()) {
      // 没有 example 也要能编译:`check` 拒绝的程序,`test` 不能因为「没东西可跑」
      // 就悄悄放过去(ROADMAP.md 阶段 0 第 3 项)。
      try {
        checkProgram(compiled);
      } catch (ThesisError &e) {
        failed += 1;
        if (!machine) out << st.bold(label(file)) << "\n";
        std::cerr << render(e, format) << "\n";
        if (!machine) out << "\n";
      }
      continue;
    }

    if (!machine) out << st.bold(label(file)) << "\n";

    ExampleRun exec;
    try {
      exec = runExamples(compiled, examples, leakCheck);
    } catch (ThesisError &e) {
      // 编译不过：整个文件算失败，但要说清楚是哪个阶段出的问题
      for (const ExampleCase &c : cases) {
        failed += 1;
        if (machine) {
          ExampleResult none;
          out << exampleLineJson(file, c, none) << "\n";
        } else {
          out << "    " << st.red("FAIL") << "  " << c.callText << "\n";
        }
      }
      std::cerr << render(e, format) << "\n";
      if (!machine) out << "\n";
      continue;
    }

    std::string lastFn;
    bool hasLast = false;
    for (size_t i = 0; i < cases.size(); ++i) {
      const ExampleCase &c = cases[i];
      if (machine) {
        const auto &result = exec.results.at(i);
        if (result.leakChecked) {
          ++memoryChecked;
          if (!result.memoryBalanced()) ++memoryFailures;
        }
        if (result.passed && result.memoryBalanced()) ++passed;
        else ++failed;
        out << exampleLineJson(file, c, result) << "\n";
        continue;
      }
      if (!hasLast || lastFn != c.fnName) {
        out << "  " << st.dim("fn") << " " << c.fnName << "\n";
        lastFn = c.fnName;
        hasLast = true;
      }

      const auto &result = exec.results.at(i);
      if (result.leakChecked) {
        ++memoryChecked;
        if (!result.memoryBalanced()) ++memoryFailures;
      }
      if (result.passed && result.memoryBalanced()) {
        passed += 1;
        out << "    " << st.green("ok") << "    " << c.callText << " => " << result.expected << "\n";
      } else {
        failed += 1;
        out << "    " << st.red("FAIL") << "  " << c.callText << "\n";
        out << "          " << st.dim("intent") << " " << c.intent << "\n";
        out << "          " << st.dim("期望") << " " << result.expected << "\n";
        out << "          " << st.dim("实际") << " " << result.actual << "\n";
        if (!result.memoryBalanced()) {
          out << "          " << st.dim("内存对象") << " " << result.objectsBefore
              << " → " << result.objectsAfter << "\n";
          out << "          " << st.dim("内存字节") << " " << result.bytesBefore
              << " → " << result.bytesAfter << "\n";
        }
      }
    }
    if (machine) {
      // 程序自己的 stdout 在机器模式下也要给出去，但**不能混进结果行**：
      // 包成一条 `kind:"output"` 的记录，工具按 kind 分流。
      if (!exec.stdoutText.empty())
        out << "{\"schema_version\":1,\"kind\":\"output\",\"stream\":\"stdout\",\"file\":"
            << jsonQuote(file.generic_string()) << ",\"text\":" << jsonQuote(exec.stdoutText) << "}\n";
      if (!exec.stderrText.empty())
        out << "{\"schema_version\":1,\"kind\":\"output\",\"stream\":\"stderr\",\"file\":"
            << jsonQuote(file.generic_string()) << ",\"text\":" << jsonQuote(exec.stderrText) << "}\n";
      continue;
    }
    if (!exec.stdoutText.empty()) {
      out << "  " << st.dim("输出") << "\n";
      writeProgramOutput(out, exec.stdoutText);
      if (exec.stdoutText.back() != '\n') out << "\n";
    }
    if (!exec.stderrText.empty()) {
      out << "  " << st.dim("输出 (stderr)") << "\n";
      writeProgramOutput(out, exec.stderrText);
      if (exec.stderrText.back() != '\n') out << "\n";
    }
    out << "\n";
  }

  size_t total = passed + failed;
  if (machine) {
    // 机器模式的收尾也是一条记录，而不是一句中文。这样「跑完了吗」和
    // 「有几条通过」都能从同一路输出里读出来。
    out << "{\"schema_version\":1,\"kind\":\"summary\",\"total\":" << total
        << ",\"passed\":" << passed << ",\"failed\":" << failed;
    if (leakCheck) out << ",\"leak_checked\":" << memoryChecked
                       << ",\"leak_unbalanced\":" << memoryFailures;
    out << "}\n";
    return failed == 0 ? 0 : 1;
  }
  if (leakCheck)
    out << "内存检查：" << memoryChecked << " 个例子，" << memoryFailures << " 个不平衡\n";
  if (failed == 0) {
    out << st.green(std::to_string(total) + " 个例子通过") << "\n";
    return 0;
  }
  out << st.red(std::to_string(failed) + " 个失败") << " / " << total << " 个例子\n";
  return 1;
}

/* ---------- example workbench（ROADMAP 7.3） ---------- */

/// 整个文件读进内存。workbench 每一轮都要重新读 —— 用户可能刚从编辑器里保存。
std::string readWholeFile(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw ThesisError("读不了 " + path.string()).withFile(path.string());
  std::string text;
  input.seekg(0, std::ios::end);
  const std::streamoff size = input.tellg();
  if (size > 0) {
    text.resize(static_cast<size_t>(size));
    input.seekg(0, std::ios::beg);
    if (!input.read(text.data(), static_cast<std::streamsize>(size)))
      throw ThesisError("读不了 " + path.string()).withFile(path.string());
  }
  return text;
}

/// 原子替换：先写同目录的临时文件，再整体改名。
void replaceFileAtomically(const fs::path &path, const std::string &text) {
  fs::path temporary = path;
  temporary += ".workbench.tmp";
  {
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) throw ThesisError("写不了 " + temporary.string());
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!output) throw ThesisError("写不了 " + temporary.string());
  }
#ifdef _WIN32
  if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    std::error_code ignored;
    fs::remove(temporary, ignored);
    throw ThesisError("替换不了 " + path.string());
  }
#else
  std::error_code ec;
  fs::rename(temporary, path, ec);
  if (ec) {
    fs::remove(temporary, ec);
    throw ThesisError("替换不了 " + path.string());
  }
#endif
}

/// 函数在报告和源码里的名字（`sourceName` 是源码拼写，泛型特化用 `name`）。
std::string exampleOwnerName(const FnDecl &owner) {
  return owner.sourceName.empty() ? owner.name : owner.sourceName;
}

/// 摘要和「受影响集合」里的函数名口径必须**同一处**，否则 example 选不出来。
std::string planKey(const FnDecl &owner) {
  return owner.canonicalIdentity.empty() ? owner.name : owner.canonicalIdentity;
}

/// `thesis workbench <文件> [--poll=<毫秒>] [--once] [--json]`
///
/// 常驻进程：改文件 → 只重跑受影响的 example → 打印增量结果。
/// 不写 `.obj`、不起链接器（`runExamplesInProcess`）。
int cmdWorkbench(const std::vector<std::string> &args, const Style &st, std::ostream &out) {
  std::string file;
  long long pollMs = 20;
  bool once = false;
  bool json = false;
  for (const std::string &argument : args) {
    if (argument.rfind("--poll=", 0) == 0) {
      const std::string value = argument.substr(7);
      long long parsed = 0;
      const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
      if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || parsed < 1 ||
          parsed > 10000)
        throw ThesisError("--poll 要 1..10000 的毫秒数，给的是 " + value)
            .withHint("例子：thesis workbench examples/greet.ths --poll=50");
      pollMs = parsed;
      continue;
    }
    if (argument == "--once") {
      once = true;
      continue;
    }
    if (argument == "--json") {
      json = true;
      continue;
    }
    if (file.empty()) {
      file = argument;
      continue;
    }
    throw ThesisError("workbench 只跟一个文件，多出来的是 " + argument);
  }
  if (file.empty())
    throw ThesisError("workbench 要一个文件").withHint("例子：thesis workbench examples/greet.ths");

  const fs::path target = normalizedPath(fs::path(file));
  std::error_code ec;
  if (!fs::is_regular_file(target, ec))
    throw ThesisError("不是一个文件: " + file).withFile(file);

  std::string previousSource;
  std::vector<WorkbenchFunction> previousFunctions;
  std::string failedSource;  // 编译不过的那份：不再重复报同一个错
  size_t cycle = 0;
  for (;;) {
    // 便宜的闸门：修改时间 + 大小都没变就不读文件。
    const auto stamp = fs::last_write_time(target, ec);
    const auto bytes = fs::file_size(target, ec);
    (void)stamp;
    (void)bytes;

    const std::string source = readWholeFile(target);
    if (source == previousSource && !failedSource.empty() && source == failedSource) {
      if (once) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(pollMs));
      continue;
    }
    if (source == previousSource) {
      if (once) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(pollMs));
      continue;
    }

    // 「发现改动」的时间点就是起点：验收量的就是这一段到「新结果就绪」。
    const auto started = std::chrono::steady_clock::now();
    cycle += 1;
    Compiled compiled;
    std::vector<WorkbenchFunction> functions;
    AffectedPlan plan;
    std::vector<ExampleSpec> specs;
    InProcessRun run;
    try {
      compiled = compileFrontend(source, file);
      functions = workbenchFunctions(compiled);
      plan = affectedExamples(previousFunctions, functions, previousSource, source);
      for (const ExampleSpec &spec : collectExampleSpecs(compiled.program)) {
        if (plan.reruns(exampleOwnerName(*spec.owner))) specs.push_back(spec);
      }
      if (!specs.empty()) run = runExamplesInProcess(compiled, specs);
      else checkBackend(compiled, specs);
    } catch (ThesisError &error) {
      // 打了一半的源码不该把 workbench 打死：报诊断，继续等下一次保存。
      failedSource = source;
      out.flush();
      std::cerr << render(error, ErrorFormat::Human) << "\n";
      if (once) return 1;
      std::this_thread::sleep_for(std::chrono::milliseconds(pollMs));
      continue;
    }
    failedSource.clear();
    const double latencyMs = std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() - started).count();

    if (json) {
      std::string changed;
      for (const std::string &name : plan.changed) {
        if (!changed.empty()) changed += ",";
        changed += jsonQuote(name);
      }
      std::string ran;
      for (const ExampleSpec &spec : specs) {
        if (!ran.empty()) ran += ",";
        ran += "{\"fn\":" + jsonQuote(exampleOwnerName(*spec.owner)) +
               ",\"call\":" + jsonQuote(formatExpr(*spec.call)) + "}";
      }
      out << "{\"schema_version\":1,\"kind\":\"workbench\",\"cycle\":" << cycle
          << ",\"first\":" << (plan.first ? "true" : "false")
          << ",\"global_changed\":" << (plan.globalChanged ? "true" : "false")
          << ",\"changed\":[" << changed << "],\"examples\":[" << ran << "]"
          << ",\"latency_ms\":" << latencyMs << "}\n";
      out.flush();
    } else {
      std::string scope;
      if (plan.first) scope = "首次，全跑";
      else if (plan.globalChanged) scope = "函数之外的字节变了，全跑";
      else if (plan.empty()) scope = "没有受影响的 example";
      else scope = "只跑受影响的";
      out << st.bold("[workbench] 第 " + std::to_string(cycle) + " 轮") << "  " << st.dim(scope)
          << "  " << specs.size() << " 个 example  " << st.dim(std::to_string(static_cast<long long>(latencyMs)) + " ms")
          << "\n";
      std::string lastFn;
      bool hasLast = false;
      for (size_t index = 0; index < specs.size(); ++index) {
        const std::string owner = exampleOwnerName(*specs[index].owner);
        if (!hasLast || owner != lastFn) {
          out << "  " << st.dim("fn") << " " << owner << "\n";
          lastFn = owner;
          hasLast = true;
        }
        const auto &result = run.results.at(index);
        const std::string callText = formatExpr(*specs[index].call);
        if (result.passed && result.memoryBalanced()) {
          out << "    " << st.green("ok") << "    " << callText << " => " << result.expected << "\n";
        } else {
          out << "    " << st.red("FAIL") << "  " << callText << "\n";
          out << "          " << st.dim("期望") << " " << result.expected << "\n";
          out << "          " << st.dim("实际") << " " << result.actual << "\n";
        }
      }
      out.flush();
    }

    previousSource = source;
    previousFunctions = std::move(functions);
    if (once) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(pollMs));
  }
  return 0;
}

/// `thesis example add <文件> <函数> "<调用>" [<期望值>] [--dry-run]`
///
/// 试一次调用 → 拿到返回值 → 插到函数 intent 之后 → 写完即验（不过就不落盘）。
int cmdExampleAdd(const std::vector<std::string> &args, const Style &st, std::ostream &out) {
  std::vector<std::string> positional;
  bool dryRun = false;
  for (const std::string &argument : args) {
    if (argument == "--dry-run") {
      dryRun = true;
      continue;
    }
    if (argument.rfind("--", 0) == 0) throw ThesisError("未知选项 " + argument);
    positional.push_back(argument);
  }
  if (positional.size() < 3 || positional.size() > 4)
    throw ThesisError("用法：thesis example add <文件> <函数> \"<调用>\" [<期望值>]")
        .withHint("例：thesis example add examples/greet.ths greet \"greet(\\\"Ada\\\")\"");
  const std::string file = positional[0];
  const std::string functionName = positional[1];
  const std::string callText = positional[2];
  std::string expected = positional.size() == 4 ? positional[3] : std::string();

  const fs::path target = normalizedPath(fs::path(file));
  std::error_code ec;
  if (!fs::is_regular_file(target, ec)) throw ThesisError("不是一个文件: " + file).withFile(file);
  const std::string source = readWholeFile(target);

  Compiled compiled = compileFrontend(source, file);
  if (expected.empty()) {
    // §4.1：跑一次拿到返回值，显示文本就是写进源码的期望值。
    const ProbeResult probe = probeCall(compiled, functionName, callText);
    expected = probe.display;
    out << st.dim("试出来的调用") << " " << callText << " => " << expected << "\n";
    out << st.dim("返回类型") << " " << probe.typeName << "\n";
  }

  // **先跑一遍，过了才落盘。**
  //
  // 这里编译两次、各只做一次类型推断，是**故意的**：在同一份 AST 上先跑
  // `checkBackend` 再跑 example，第二次推断看不到已经定型的 example 节点
  // （实测报 `example missing concrete types`）。两次全新编译各 ≈12 ms，
  // 换来的是「落盘之后 `check` 一定过、这条 example 一定过」这两个独立保证。
  size_t line = 0;
  const std::string updated = insertExample(source, compiled, functionName, callText, expected, &line);

  {
    // 第一遍：真的跑一次这条新 example。它同时说明这份源码编译得出来。
    Compiled runnable = compileFrontend(updated, file);
    // `insertExample` 把新 example 插在 intent 下一行，所以它是该函数的**第一条**。
    // 不按调用文本去找：源码里的写法（空格、类型实参）未必和命令行里写的一模一样。
    //
    // `specs` 必须是**具名**的：range-for 遍历临时 vector 时保存下来的指针对
    // 临时对象析构后就是悬垂指针（实测 0xC0000005）。
    const std::vector<ExampleSpec> specs = collectExampleSpecs(runnable.program);
    const ExampleSpec *added = nullptr;
    for (const ExampleSpec &spec : specs) {
      if (exampleOwnerName(*spec.owner) != functionName) continue;
      added = &spec;
      break;
    }
    if (added == nullptr)
      throw ThesisError("新 example 没有进到程序里（这是 bug，不是你的程序的问题）");
    const ExampleSpec only = *added;
    const InProcessRun check = runExamplesInProcess(runnable, {only});
    if (check.results.size() != 1 || !check.results.front().passed)
      throw ThesisError("新 example 没有通过，文件没有改动")
          .withFile(file)
          .withHint(check.results.empty() ? std::string()
                                          : "实际值: " + check.results.front().actual);
  }

  {
    // 第二遍（全新 AST）：`check` 的后半段。落盘之后用户会跑 `thesis check`，
    // 保证它一定过。
    Compiled rechecked = compileFrontend(updated, file);
    checkBackend(rechecked, collectExampleSpecs(rechecked.program));
  }

  if (dryRun) {
    out << st.dim("（--dry-run，没有写文件）") << " 第 " << line << " 行会是：" << "\n";
    out << "  example " << callText << " => " << expected << "\n";
    return 0;
  }
  replaceFileAtomically(target, updated);

  out << st.green("added") << "  " << label(target) << " 第 " << line << " 行："
      << "example " << callText << " => " << expected << "\n";
  return 0;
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
fs::path projectRoot(const std::string &target) {
  std::error_code ec;
  fs::path at = target.empty() ? fs::current_path(ec) : fs::path(target);
  if (ec) throw ThesisError("无法取当前目录: " + ec.message());
  at = fs::absolute(at, ec).lexically_normal();
  if (ec) throw ThesisError("无法解析路径 " + target + ": " + ec.message());
  if (fs::is_regular_file(at, ec)) at = at.parent_path();
  for (int depth = 0; depth < 64; ++depth) {
    if (fs::is_regular_file(at / "thesis.toml", ec)) return at;
    if (!at.has_parent_path() || at.parent_path() == at) break;
    at = at.parent_path();
  }
  throw ThesisError("找不到 thesis.toml：" + (target.empty() ? std::string("当前目录") : target))
      .withCode(DiagCode::ManifestField)
      .withHint("在项目根目录跑，或者给一个含 thesis.toml 的路径");
}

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
  if (!rev.empty() && !versionRange.empty())
    throw ThesisError("--rev 和 --version 只能给一个")
        .withHint("--rev 钉一个提交，--version 从 tag 里挑最高版本；两者互斥");
  if (args.size() != 1)
    throw ThesisError("用法: thesis add <git 地址> [--rev <提交> | --version <区间>]")
        .withHint("例子：thesis add https://github.com/kxpw/thesis-json --version '^1.2'");
  std::string url = args[0];
  // Windows 路径当 git 地址时先转成正斜杠：`C:\Users\x\dep` 写进 thesis.toml
  // 之后 `\U` 会被当成转义（写文件那一侧也会转义，但**存下来的形式**里不该
  // 有反斜杠 —— 一份 `thesis.toml` 在三个平台上应该是同一个样子）。
  for (char &c : url) {
    if (c == '\\') c = '/';
  }
  if (url.empty() || url.find(' ') != std::string::npos)
    throw ThesisError("git 地址不合法: " + url).withCode(DiagCode::GitUnavailable);

  const fs::path root = projectRoot("");
  Manifest manifest = parseManifest(root / "thesis.toml");
  const std::string key = dependencyKey(url);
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
  const std::string pinned = versionRange.empty() ? rev : resolveVersionTag(url, versionRange);
  const std::string resolvedRev = resolveGitRev(url, pinned);
  const FetchedDependency fetched = fetchGitVerifyOnly(url, resolvedRev, scratchTarget);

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
struct PublicApi {
  std::map<std::string, std::string> functions;
  std::vector<std::string> order;  ///< 源码顺序，只给输出用
};

/// 读一份包入口的公开面。`pub` 一个都没有时，按旧模块的约定**全部导出**
/// （LANGUAGE.md §3.5「可见性按文件确定」）。

PublicApi readPublicApi(const Program &program) {
  PublicApi api;
  const bool anyPub = hasAnyPublic(program);
  for (const Decl &d : program.decls) {
    const bool exported = (d.kind == Decl::Fn || d.kind == Decl::Enum || d.kind == Decl::Const) &&
                          (anyPub ? d.isPublic : true);
    if (!exported) continue;
    std::string signature;
    if (d.kind == Decl::Fn) {
      if (!d.fn.genericOrigin.empty()) continue;  // 特化出来的副本不是声明
      signature = functionSignature(d.fn, d.isPublic);
      api.functions[d.fn.name] = signature;
    } else if (d.kind == Decl::Enum) {
      signature = "enum " + d.en.name + " { ";
      for (size_t i = 0; i < d.en.variants.size(); ++i) {
        if (i) signature += ", ";
        signature += d.en.variants[i].name;
        if (!d.en.variants[i].params.empty()) {
          signature += "(";
          for (size_t k = 0; k < d.en.variants[i].params.size(); ++k) {
            if (k) signature += ", ";
            signature += typeRefText(d.en.variants[i].params[k].ty);
          }
          signature += ")";
        }
      }
      signature += " }";
      api.functions["enum " + d.en.name] = signature;
    } else {
      signature = "const " + d.co.name;
      if (d.co.hasAnno) signature += ": " + typeRefText(d.co.anno);
      api.functions["const " + d.co.name] = signature;
    }
    api.order.push_back(signature);
  }
  return api;
}

/// 一条要重跑的旧 example。
struct DiffExample {
  std::string function;
  std::string call;
  std::string expected;
  std::string intent;
  bool compiled = true;
  bool passed = false;
  std::string actual;
};

/// 一条结论（设计稿 §6.4）。人读和机器读都从它渲染，两边不可能对不上。
struct DiffFinding {
  enum Kind { Added, Removed, Changed, ExampleFailed } kind = Added;
  std::string name;
  std::string before;
  std::string after;
  DiffExample example;
};

const char *findingKindName(DiffFinding::Kind kind) {
  switch (kind) {
    case DiffFinding::Added: return "added";
    case DiffFinding::Removed: return "removed";
    case DiffFinding::Changed: return "changed";
    case DiffFinding::ExampleFailed: return "example";
  }
  return "added";
}

/// 旧版本的 example 在新版本上的判定（设计稿 §6.3）。
///
/// **怎么跑**：`example` 的语法规定它必须调用**它所在的那个函数**
/// （`T0207` ExampleWrongCallee），所以不能另写一个壳函数挂上去。这里走的路是：
///
///   1. 取新版本入口的源码文本；
///   2. 对旧版本里**每一条** example，如果它调用的函数在新版本里还在，就把
///      「那一行 `example … => …`」按名字挂到新版本里同名函数的 `intent` 后面
///      —— 也就是**扩展**那个函数自己的例子清单，而不是伪造调用；
///   3. 合成一份临时 `.ths`，`loadImports` + `runExamples` 跑它，只读回来
///      属于旧例子那些行的结果。
///
/// 为什么改文本而不是改 AST：新版本入口是**依赖的源码**，只能读；而
/// `package.cpp` 的依赖边界不允许把文件写到包目录里。临时文件放在包目录**之外**，
/// 由 `loadImports` 之外的入口表带进来，是唯一一条不动任何边界的手续。
///
/// 已知局限（写进 PHASE-4.2）：函数被删、或者签名变得让旧调用的实参类型对不上时，
/// 旧 example 根本编译不过。那种情况归到「删函数 / 改签名」那一类结论里，
/// 不在这里重复报一次。
void runOldExamplesOnNew(const fs::path &newEntry, const std::vector<DiffExample> &examplesIn,
                         std::vector<DiffExample> &examplesOut) {
  examplesOut = examplesIn;
  if (examplesOut.empty()) return;
  const std::string text = readTextFile(newEntry);
  std::vector<std::string> lines;
  {
    size_t row = 0;
    while (row <= text.size()) {
      const size_t nl = text.find('\n', row);
      const size_t end = nl == std::string::npos ? text.size() : nl;
      std::string line = text.substr(row, end - row);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      lines.push_back(line);
      if (nl == std::string::npos) break;
      row = nl + 1;
    }
  }

  // 每一行属于哪个函数：一个函数从它的 `fn` 行开始，到下一个**顶格**的非空行结束。
  std::vector<std::string> owner(lines.size());
  std::string current;
  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string &line = lines[i];
    if (line.empty() || line[0] == ' ' || line[0] == '\t' || line[0] == '#') {
      owner[i] = current;
      continue;
    }
    current.clear();
    const size_t fnAt = line.rfind("fn ", 0) == 0 ? 0 : (line.rfind("pub fn ", 0) == 0 ? 4 : std::string::npos);
    if (fnAt != std::string::npos) {
      size_t at = fnAt + 3;
      while (at < line.size() && line[at] == ' ') ++at;
      const size_t begin = at;
      while (at < line.size() && ((line[at] >= 'a' && line[at] <= 'z') || (line[at] >= 'A' && line[at] <= 'Z') ||
                                  (line[at] >= '0' && line[at] <= '9') || line[at] == '_'))
        ++at;
      current = line.substr(begin, at - begin);
    }
    owner[i] = current;
  }

  // 每个函数「最后一条 example（或 intent）所在行」—— 插在它后面，格式不变。
  std::map<std::string, size_t> insertAfter;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (owner[i].empty()) continue;
    const std::string &line = lines[i];
    const size_t at = line.find_first_not_of(" \t");
    if (at == std::string::npos) continue;
    if (line.compare(at, 7, "example") == 0 || line.compare(at, 6, "intent") == 0) insertAfter[owner[i]] = i;
  }

  std::vector<size_t> slots;  // 哪些旧例子真的挂上去了，以及挂在哪一步
  std::vector<std::string> appended(lines.size(), std::string());
  // 每个函数追加了几条 —— 结果要靠它把「新版本自己的例子」跳过去。
  std::map<std::string, size_t> appendedPerOwner;
  size_t slot = 0;
  for (const DiffExample &example : examplesIn) {
    const size_t paren = example.call.find('(');
    const std::string callee = paren == std::string::npos ? example.call : example.call.substr(0, paren);
    auto where = insertAfter.find(callee);
    if (where == insertAfter.end()) {
      examplesOut[slot].compiled = false;  // 函数没了 —— 归到「删函数」那一类
      ++slot;
      continue;
    }
    appended[where->second] += "  example " + example.call + " => " + example.expected + "\n";
    ++appendedPerOwner[callee];
    slots.push_back(slot);
    ++slot;
  }
  if (slots.empty()) return;

  std::string source;
  for (size_t i = 0; i < lines.size(); ++i) {
    source += lines[i];
    source += "\n";
    if (!appended[i].empty()) source += appended[i];
  }

  std::error_code ec;
  const fs::path beside = newEntry.parent_path() / ".thesis-api-diff.ths";
  // **只把合成的这一份当入口**：它已经含有新版本入口的全部源码（我们只是往几个
  // 函数体里插了几行 example）。再加上原来的入口会让每个声明出现两次
  // （T0301「名字重复定义」）。它放在新版本入口**同级**，`import` 的相对路径
  // 才和原文件一致；用完立刻删掉，失败也删。
  writeTextFile(beside, source);
  // 先**单独**把文本过一遍前端：`check` 那一层（词法 / 语法 / 规则）的报错在
  // 这里就能拿到，「旧例子在新版本上编译不过」是它的一个正常结论，不是异常。
  //
  // 为什么不在 `loadImports` 外面包一层 try：`loadImports` 在 `imports.cpp`
  // 里跨了多层调用，MSVC `/MT` 下把它的诊断接出来意味着一个跨模块的异常边界，
  // 而这里要的只是一个布尔结论。`compileFrontend` 是同一套前端，报的错也一模一样。
  bool loaded = false;
  Compiled compiled;
  // `compileFrontend` 只做词法 / 语法 / 规则；**example 的实参类型**要等类型推断
  // 才查出来，而那一步在 `loadImports` 之后。所以这里照 `check` 的做法把后半段
  // 也跑一遍：`checkProgram` 就是「这份程序能编译吗」的答案。
  try {
    Compiled probe = compileFrontend(source, beside.generic_string());
    checkProgram(probe);
    loaded = true;
  } catch (const ThesisError &) {
    loaded = false;
  }
  if (loaded) {
    try {
      compiled = loadImports({beside}, beside);
    } catch (const ThesisError &) {
      loaded = false;
    }
  }
  fs::remove(beside, ec);
  if (!loaded) {
    for (DiffExample &entry : examplesOut) entry.compiled = false;
    return;
  }
  const auto specs = collectExampleSpecs(compiled.program);
  ExampleRun run = runExamples(compiled, specs, false);
  // 按「第几条 example 属于哪个函数」把结果对回去：specs 的顺序就是
  // `collectExampleSpecs` 的顺序（按 decl 顺序、每个 owner 的 examples 顺序），
  // 和我们在文本里追加的顺序一致。
  std::map<std::string, std::vector<size_t>> byOwner;
  for (size_t i = 0; i < specs.size(); ++i) byOwner[specs[i].owner->name].push_back(i);
  std::map<std::string, size_t> used;
  for (const size_t s : slots) {
    const DiffExample &example = examplesIn[s];
    const size_t paren = example.call.find('(');
    const std::string callee = paren == std::string::npos ? example.call : example.call.substr(0, paren);
    const auto found = byOwner.find(callee);
    if (found == byOwner.end()) continue;
    const std::vector<size_t> &list = found->second;
    // 新版本自己的例子排在前，旧例子是追加在后面的 —— 跳过前者。
    const size_t added = appendedPerOwner[callee];
    const size_t skip = list.size() > added ? list.size() - added : 0;
    const size_t index = skip + used[callee]++;
    if (index >= list.size()) continue;
    const ExampleResult &result = run.results.at(list[index]);
    examplesOut[s].passed = result.passed;
    examplesOut[s].actual = result.actual;
  }
}

int cmdApiDiff(const std::vector<std::string> &args, const Style &st, std::ostream &out,
               ErrorFormat format) {
  if (args.size() != 2)
    throw ThesisError("用法: thesis api-diff <旧> <新>").withHint("两个参数都是包的目录或 thesis.toml");
  const bool machine = format == ErrorFormat::Json;
  const auto loadEntry = [](const std::string &target) {
    PackageGraph graph = resolvePackage(target);
    return graph.entry;
  };
  const fs::path oldEntry = loadEntry(args[0]);
  const fs::path newEntry = loadEntry(args[1]);
  const auto readApi = [](const fs::path &entry) {
    const std::string text = readTextFile(entry);
    Compiled compiled = compileFrontend(text, entry.generic_string());
    return compiled.program;
  };
  const Program oldProgram = readApi(oldEntry);
  const Program newProgram = readApi(newEntry);
  const PublicApi before = readPublicApi(oldProgram);
  const PublicApi after = readPublicApi(newProgram);

  std::vector<DiffFinding> findings;
  for (const auto &pair : before.functions) {
    auto it = after.functions.find(pair.first);
    if (it == after.functions.end()) {
      DiffFinding f;
      f.kind = DiffFinding::Removed;
      f.name = pair.first;
      f.before = pair.second;
      findings.push_back(f);
      continue;
    }
    if (it->second != pair.second) {
      DiffFinding f;
      f.kind = DiffFinding::Changed;
      f.name = pair.first;
      f.before = pair.second;
      f.after = it->second;
      findings.push_back(f);
    }
  }
  for (const auto &pair : after.functions) {
    if (before.functions.count(pair.first) != 0) continue;
    DiffFinding f;
    f.kind = DiffFinding::Added;
    f.name = pair.first;
    f.after = pair.second;
    findings.push_back(f);
  }

  // 旧版本的 example：用新版本的实现跑。
  std::vector<DiffExample> oldExamples;
  for (const Decl &d : oldProgram.decls) {
    if (d.kind != Decl::Fn || !d.fn.genericOrigin.empty()) continue;
    for (const Example &example : d.fn.examples) {
      DiffExample e;
      e.function = d.fn.name;
      e.call = formatExpr(example.call);
      e.expected = formatExpr(example.expected);
      e.intent = d.fn.intent.text;
      oldExamples.push_back(e);
    }
  }
  std::vector<DiffExample> results;
  bool examplesRan = false;
  if (!oldExamples.empty()) {
    // 「旧 example 在新版本上跑」要真的**执行**，所以需要 clang。没有的话
    // 不要假装判过：输出里明说跳过了，退出码按签名结论算。
    bool haveClang = false;
    try {
      Toolchain::find();
      haveClang = true;
    } catch (const ThesisError &) {
      haveClang = false;
    }
    if (haveClang) {
      std::vector<DiffExample> evaluated;
      runOldExamplesOnNew(newEntry, oldExamples, evaluated);
      examplesRan = true;
      for (DiffExample &e : evaluated) {
        if (e.compiled && !e.passed) {
          DiffFinding f;
          f.kind = DiffFinding::ExampleFailed;
          f.name = e.function;
          f.example = e;
          findings.push_back(f);
        }
      }
      results = evaluated;
    }
  }

  size_t breaking = 0, compatible = 0;
  for (const DiffFinding &f : findings) {
    if (f.kind == DiffFinding::Added) ++compatible;
    else ++breaking;
  }

  if (machine) {
    for (const DiffFinding &f : findings) {
      switch (f.kind) {
        case DiffFinding::Added:
        case DiffFinding::Removed:
        case DiffFinding::Changed:
          // `jsonQuote` 自己带引号，所以拼接时不要再补一层。
          out << "{\"schema_version\":1,\"kind\":\"change\",\"change\":\"" << findingKindName(f.kind)
              << "\",\"symbol\":" << jsonQuote(f.name) << ",\"signature\":"
              << jsonQuote(f.kind == DiffFinding::Removed ? f.before : f.after);
          if (f.kind == DiffFinding::Changed) out << ",\"previous\":" << jsonQuote(f.before);
          out << "}\n";
          break;
        case DiffFinding::ExampleFailed:
          out << "{\"schema_version\":1,\"kind\":\"example\",\"function\":" << jsonQuote(f.name)
              << ",\"call\":" << jsonQuote(f.example.call) << ",\"expected\":"
              << jsonQuote(f.example.expected) << ",\"actual\":" << jsonQuote(f.example.actual)
              << ",\"status\":\"fail\",\"intent\":" << jsonQuote(f.example.intent) << "}\n";
          break;
      }
    }
    out << "{\"schema_version\":1,\"kind\":\"summary\",\"breaking\":" << breaking
        << ",\"compatible\":" << compatible << ",\"examples_rerun\":" << (examplesRan ? results.size() : 0)
        << "}\n";
  } else {
    for (const DiffFinding &f : findings) {
      switch (f.kind) {
        case DiffFinding::Added:
          out << st.green("added") << "     " << f.after << "\n";
          break;
        case DiffFinding::Removed:
          out << st.red("removed") << "   " << f.before << "\n";
          break;
        case DiffFinding::Changed:
          out << st.red("changed") << "   " << f.after << "\n";
          out << "          " << st.dim("旧") << "  " << f.before << "\n";
          break;
        case DiffFinding::ExampleFailed:
          out << st.red("example") << "   旧版本的一条例子在新版本上不通过：" << f.example.call << " => "
              << f.example.expected << "\n";
          out << "          " << st.dim("实际") << " " << f.example.actual << "\n";
          out << "          " << st.dim("intent") << " " << f.example.intent << "\n";
          break;
      }
    }
    if (!examplesRan && !oldExamples.empty())
      out << st.dim("（没找到 clang：跳过了旧 example 的重跑，行为变更没有判定）") << "\n";
    if (breaking == 0)
      out << "\n" << st.green("没有破坏性变更") << "（非破坏性 " << compatible << " 处）\n";
    else
      out << "\n" << st.red("破坏性 " + std::to_string(breaking) + " 处") << "，非破坏性 " << compatible
          << " 处\n";
  }
  return breaking == 0 ? 0 : 1;
}

/* ---------- 包页面 ---------- */

std::string escapeHtml(const std::string &text) {
  std::string out;
  for (const char c : text) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out.push_back(c);
    }
  }
  return out;
}

/// `thesis docs [<包路径>] [--output-format=markdown|html] [--out <文件>]`
///
/// 页面的每一段都来自源码（设计稿 §7）：公开 `fn` 的 `intent` 是正文，
/// 它的 `example` 是代码块；公开 `enum` / `const` 各占一行。**不需要另写文档。**
///
/// 为什么是 `--output-format` 而不是更顺手的 `--format`：`--format` 已经是
/// **诊断**的渲染格式（`--format=human|short|json`，ROADMAP 3.1 的机器接口），
/// 而 `stripFlags` 在分派到子命令**之前**就把它摘走了。两个不同的东西共用一个
/// 选项名，读的人迟早会写出 `thesis docs --format=json`。
int cmdDocs(const std::vector<std::string> &argvIn, const Style &st, std::ostream &out) {
  std::vector<std::string> args = argvIn;
  std::string formatName = "markdown";
  std::string outPath;
  for (size_t i = 0; i < args.size();) {
    const std::string &a = args[i];
    if (a.rfind("--output-format=", 0) == 0) {
      formatName = a.substr(16);
      args.erase(args.begin() + i);
      continue;
    }
    if (a == "--output-format") {
      if (i + 1 >= args.size()) throw ThesisError("--output-format 后面要跟 markdown 或 html");
      formatName = args[i + 1];
      args.erase(args.begin() + i, args.begin() + i + 2);
      continue;
    }
    if (a.rfind("--out=", 0) == 0) {
      outPath = a.substr(6);
      args.erase(args.begin() + i);
      continue;
    }
    if (a == "--out") {
      if (i + 1 >= args.size()) throw ThesisError("--out 后面要跟一个文件路径");
      outPath = args[i + 1];
      args.erase(args.begin() + i, args.begin() + i + 2);
      continue;
    }
    ++i;
  }
  if (args.size() > 1)
    throw ThesisError("用法: thesis docs [<包路径>] [--output-format=markdown|html] [--out <文件>]");
  if (formatName != "markdown" && formatName != "md" && formatName != "html")
    throw ThesisError("docs 只认 --output-format=markdown 或 --output-format=html，给的是 " + formatName);
  const bool html = formatName == "html";

  const fs::path root = projectRoot(args.empty() ? "" : args[0]);
  const Manifest manifest = parseManifest(root / "thesis.toml");
  PackageGraph graph = resolvePackage(root);
  const std::string text = readTextFile(graph.entry);
  Compiled compiled = compileFrontend(text, graph.entry.generic_string());
  const PublicApi api = readPublicApi(compiled.program);

  std::string page;
  if (html) {
    page += "<!doctype html>\n<html lang=\"zh\">\n<head>\n<meta charset=\"utf-8\">\n<title>";
    page += escapeHtml(manifest.name);
    page += "</title>\n</head>\n<body>\n<h1>" + escapeHtml(manifest.name) + "</h1>\n";
    page += "<p>edition " + escapeHtml(manifest.edition);
    if (!manifest.version.empty()) page += " · version " + escapeHtml(manifest.version);
    page += "</p>\n";
  } else {
    page += "# " + manifest.name + "\n\n";
    page += "edition " + manifest.edition;
    if (!manifest.version.empty()) page += " · version " + manifest.version;
    page += "\n";
  }

  // 顺序按源码出现顺序：作者已经排过版了，生成器不重排（设计稿 §7）。
  const bool anyPub = hasAnyPublic(compiled.program);
  for (const Decl &d : compiled.program.decls) {
    const bool exported = (d.kind == Decl::Fn || d.kind == Decl::Enum || d.kind == Decl::Const) &&
                          (anyPub ? d.isPublic : true);
    if (!exported) continue;
    if (d.kind == Decl::Fn) {
      if (!d.fn.genericOrigin.empty()) continue;
      const std::string signature = functionSignature(d.fn, d.isPublic);
      if (html) {
        page += "<h2><code>" + escapeHtml(signature) + "</code></h2>\n";
        page += "<p>" + escapeHtml(d.fn.hasIntent ? d.fn.intent.text : "（没有 intent）") + "</p>\n";
        if (!d.fn.examples.empty()) {
          page += "<pre><code>";
          for (const Example &example : d.fn.examples)
            page += escapeHtml("example " + formatExpr(example.call) + " => " + formatExpr(example.expected) + "\n");
          page += "</code></pre>\n";
        }
      } else {
        page += "\n## " + signature + "\n\n";
        page += (d.fn.hasIntent ? d.fn.intent.text : "（没有 intent）") + "\n\n";
        if (!d.fn.examples.empty()) {
          page += "```thesis\n";
          for (const Example &example : d.fn.examples)
            page += "example " + formatExpr(example.call) + " => " + formatExpr(example.expected) + "\n";
          page += "```\n\n";
        }
      }
    } else if (d.kind == Decl::Enum) {
      std::string variants;
      for (size_t i = 0; i < d.en.variants.size(); ++i) {
        if (i) variants += ", ";
        variants += d.en.variants[i].name;
        if (!d.en.variants[i].params.empty()) {
          variants += "(";
          for (size_t k = 0; k < d.en.variants[i].params.size(); ++k) {
            if (k) variants += ", ";
            variants += typeRefText(d.en.variants[i].params[k].ty);
          }
          variants += ")";
        }
      }
      if (html)
        page += "<h2><code>enum " + escapeHtml(d.en.name) + "</code></h2>\n<p>" + escapeHtml(variants) +
                "</p>\n";
      else
        page += "\n## enum " + d.en.name + "\n\n" + variants + "\n";
    } else if (d.kind == Decl::Const) {
      std::string line = "const " + d.co.name;
      if (d.co.hasAnno) line += ": " + typeRefText(d.co.anno);
      if (html) page += "<p><code>" + escapeHtml(line) + "</code></p>\n";
      else page += "\n" + line + "\n";
    }
  }
  if (html) page += "</body>\n</html>\n";

  if (outPath.empty()) {
    out << page;
    return 0;
  }
  writeTextFile(fs::path(outPath), page);
  out << st.green("生成") << "  " << outPath << "  （" << page.size() << " 字节）\n";
  return 0;
}

/* ---------- 供应链（5.5） ---------- */

/// 一个能力集合的 JSON 数组：`[{"name":"Fs","required_by":[{…}]}]`。
/// 顺序走 `capabilityNames`（固定能力顺序），证据按源码出现顺序。
std::string capabilitySetJson(const CapabilitySet &caps) {
  std::string out = "[";
  bool firstCap = true;
  for (const std::string &name : capabilityNames(caps)) {
    if (!firstCap) out += ",";
    firstCap = false;
    out += "{\"name\":" + jsonQuote(name) + ",\"required_by\":[";
    bool firstUse = true;
    for (const CapabilityUse &use : caps.uses) {
      if (use.capability != name) continue;
      if (!firstUse) out += ",";
      firstUse = false;
      out += "{\"symbol\":" + jsonQuote(use.symbol) + ",\"signature\":" + jsonQuote(use.signature) + "}";
    }
    out += "]}";
  }
  out += "]";
  return out;
}

/// 人读的能力块：每个能力一行，同一能力的后续证据对齐在下面。
void printCapabilityBlock(const CapabilitySet &caps, const Style &st, std::ostream &out) {
  if (caps.empty()) {
    out << "  " << st.dim("（没有公开能力）") << "\n";
    return;
  }
  for (const std::string &name : capabilityNames(caps)) {
    bool first = true;
    for (const CapabilityUse &use : caps.uses) {
      if (use.capability != name) continue;
      out << "  " << (first ? st.bold(name) : std::string(name.size(), ' ')) << "  ← " << use.signature
          << "\n";
      first = false;
    }
  }
}

/// `thesis audit [<包路径>] [--format=json]`
///
/// 只回答一个问题：**这张包图里的每个包，从公开签名上能拿到哪些能力。**
/// 能力是形参类型（specs/capability-design.md §1），所以公开签名里的能力形参
/// 就是「这个包能从外部拿到什么」；没有能力形参的函数由编译器保证是纯的。
int cmdAudit(const std::vector<std::string> &args, const Style &st, std::ostream &out,
             ErrorFormat format) {
  if (args.size() > 1)
    throw ThesisError("用法: thesis audit [<包路径>] [--format=json]")
        .withHint("例子：thesis audit . 或 thesis audit ../lib --format=json");
  const bool machine = format == ErrorFormat::Json;
  const fs::path root = projectRoot(args.empty() ? "" : args[0]);
  const std::vector<AuditNode> nodes = resolveAuditGraph(root, root);
  std::vector<CapabilitySet> capabilities;
  capabilities.reserve(nodes.size());
  for (const AuditNode &node : nodes) {
    const std::string text = readTextFile(node.entry);
    Compiled compiled = compileFrontend(text, node.entry.generic_string());
    capabilities.push_back(collectCapabilities(compiled.program));
  }

  // 整张图的并集：能力名走固定顺序，去重。
  CapabilitySet total;
  for (const CapabilitySet &caps : capabilities) {
    for (const CapabilityUse &use : caps.uses) {
      const bool seen = std::any_of(total.uses.begin(), total.uses.end(), [&](const CapabilityUse &u) {
        return u.capability == use.capability;
      });
      if (!seen) total.uses.push_back(use);
    }
  }
  const std::vector<std::string> totalNames = capabilityNames(total);

  if (machine) {
    const AuditNode &rootNode = nodes.front();
    out << "{\"schema_version\":1,\"root\":{\"name\":" << jsonQuote(rootNode.name)
        << ",\"edition\":" << jsonQuote(rootNode.edition)
        << ",\"entry\":"
        << jsonQuote(fs::relative(rootNode.entry, rootNode.rootPath).generic_string())
        << ",\"location\":" << jsonQuote(rootNode.location)
        << ",\"capabilities\":" << capabilitySetJson(capabilities.front()) << "},\"dependencies\":[";
    for (size_t i = 1; i < nodes.size(); ++i) {
      if (i > 1) out << ",";
      const AuditNode &node = nodes[i];
      out << "{\"key\":" << jsonQuote(node.key) << ",\"name\":" << jsonQuote(node.name)
          << ",\"source\":" << jsonQuote(node.source)
          << ",\"direct\":" << (node.direct ? "true" : "false")
          << ",\"location\":" << jsonQuote(node.location);
      if (node.source == "git")
        out << ",\"rev\":" << jsonQuote(node.rev) << ",\"hash\":" << jsonQuote(node.hash);
      out << ",\"capabilities\":" << capabilitySetJson(capabilities[i]) << "}";
    }
    out << "],\"total_capabilities\":[";
    for (size_t i = 0; i < totalNames.size(); ++i) {
      if (i) out << ",";
      out << jsonQuote(totalNames[i]);
    }
    out << "]}\n";
    return 0;
  }

  const AuditNode &rootNode = nodes.front();
  out << st.bold("root") << "  " << rootNode.name << "  " << st.dim(rootNode.location) << "\n";
  printCapabilityBlock(capabilities.front(), st, out);
  for (size_t i = 1; i < nodes.size(); ++i) {
    const AuditNode &node = nodes[i];
    std::string detail = node.name + " · " + node.source;
    if (node.source == "git") detail += " · rev " + node.rev.substr(0, 12) + "…";
    detail += " · " + node.location;
    out << "\n" << (node.direct ? "直接依赖" : "传递依赖") << "  " << node.key << "  ("
        << st.dim(detail) << ")\n";
    printCapabilityBlock(capabilities[i], st, out);
  }
  out << "\n合计 " << totalNames.size() << " 项能力：";
  if (totalNames.empty()) {
    out << "没有\n";
  } else {
    for (size_t i = 0; i < totalNames.size(); ++i) {
      if (i) out << ", ";
      out << totalNames[i];
    }
    out << "\n";
  }
  return 0;
}

/* ---------- 诊断输出格式 ---------- */

/// 从 argv 里摘掉选项，返回剩下的位置参数。
///
/// Error format takes an explicit value; leak-check is a test-only boolean flag.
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
std::string render(const ThesisError &err, ErrorFormat format) {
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
