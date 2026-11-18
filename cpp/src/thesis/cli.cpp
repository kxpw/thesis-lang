#include "thesis/cli.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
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
#include "thesis/codes.h"
#include "thesis/format.h"
#include "thesis/host.h"
#include "thesis/imports.h"
#include "thesis/out.h"
#include "thesis/package.h"
#include "thesis/run.h"
#include "thesis/source_format.h"
#include "thesis/toolchain.h"
#include "thesis/types.h"
#include "thesis/utf8.h"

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
  Compiled compiled = loadImports(graph.entries, graph.entry);
  // 编译缓存（7.1）的输入清单：包入口；`cacheKeyFor` 再把每个入口的传递
  // import 展开。放在这里是因为只有 `load` 看得见包解析的结果。
  compiled.inputFiles = graph.entries;
  return compiled;
}

/* ---------- check ---------- */

/// 定义在 `collectExamples` 后面:它要先收集每条 example 的调用。
void checkProgram(Compiled &compiled);

int cmdCheck(const std::vector<std::string> &targets, const Style &st, std::ostream &out,
             ErrorFormat format) {
  size_t ok = 0;
  size_t warnings = 0;
  size_t failed = 0;

  for (const fs::path &file : filesFor(targets)) {
    Compiled compiled = load(file);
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

int cmdBuild(const std::string &target, const Style &st, std::ostream &out) {
  PackageGraph graph = resolvePackage(fs::path(target));
  if (graph.entries.size() == 1 && fs::path(target).extension() == ".ths")
    throw ThesisError("build 需要 thesis.toml 项目");
  Compiled compiled = load(graph.root);
  std::filesystem::path built = buildExecutable(compiled);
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
  discardBuild(built.string(), 0);
  out << st.green("built") << "    " << output.string() << "\n";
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

int cmdRun(const std::string &file, const std::vector<std::string> &programArgs, const Style &st,
           std::ostream &out, bool aot) {
  Compiled compiled = load(fs::path(file));
  for (const Warning &w : compiled.warnings) {
    out << st.dim("warning:") << " " << w.message << "\n";
  }
  out.flush();

  // 默认走**进程内 JIT**：不起链接器、不起 clang、不起子进程（ROADMAP 7.1）。
  // `--build` / `--aot` 回到原来那条「链成真二进制再起子进程」的路——给要分发
  // 产物、或者要看真实进程行为的场景留一个出口。
  if (!aot) return runInJit(compiled, programArgs);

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
  for (const std::string &a : argv) {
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
    // `--jit-host` 是命令本身,不是选项:它必须原样留着给 runCli 分派到宿主模式。
    if (a == kJitHostCommand) {
      rest.push_back(a);
      continue;
    }
    // `cache --stats` / `cache --clear` 的开关跟着命令走，不是全局选项。
    if ((a == "--stats" || a == "--clear") && !rest.empty() && rest[0] == "cache") {
      rest.push_back(a);
      continue;
    }
    // `run --aot|--build` 同理：它属于 run，不是全局选项。
    if ((a == "--aot" || a == "--build") && !rest.empty() && rest[0] == "run") {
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
    "  build    构建项目到 build/\n"
    "  run      编译并执行 main（进程内 JIT，不经链接器），文件后的参数转发给程序\n"
    "  cache    编译缓存：--stats 看状态，--clear 清空\n"
    "  emit     打印生成的 LLVM IR\n"
    "  tokens   打印 token 流（调试）\n"
    "  ast      打印 AST（调试）\n"
    "  format   格式化单个文件到 stdout（--check 只检查）\n"
    "  codes    列出全部诊断码\n"
    "  explain  讲清一条诊断码（thesis explain T0101）\n"
    "\n"
    "选项:\n"
    "  --error-format=human|short|json   诊断怎么打印（默认 human）\n"
    "  --format=human|short|json         同上（ROADMAP 3.1 的机器接口名字）\n"
    "  --leak-check                      test 逐例检查对象数和字节数回到基线\n"
    "  --aot / --build                   run 回到 AOT：链成真二进制再起子进程\n"
    "\n"
    "例子:\n"
    "  thesis test examples/\n"
    "  thesis run  examples/main.ths\n"
    "  thesis run  --aot examples/main.ths     # 走 AOT，要真二进制时用\n"
    "  thesis emit examples/greet.ths\n"
    "  thesis check --error-format=json examples/bad.ths";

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
  if (cmd == "codes") return cmdCodes(out);

  std::vector<std::string> args(argv.begin() + 1, argv.end());
  if (args.empty()) {
    std::cerr << kUsage << "\n";
    return 1;
  }

  if (cmd == "format") return cmdFormat(args, out);
  if (cmd == "check") return cmdCheck(args, st, out, errorFormat);
  if (cmd == "test") return cmdTest(args, st, out, errorFormat, leakCheck);
  if (cmd == "build") return cmdBuild(args[0], st, out);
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
    return cmdRun(args[0], std::vector<std::string>(args.begin() + 1, args.end()), st, out, aot);
  }
  if (cmd == "tokens") return cmdTokens(args[0], st, out);
  if (cmd == "ast") return cmdAst(args[0], out);
  if (cmd == "emit") return cmdEmit(args[0], out);
  if (cmd == "explain") return cmdExplain(args[0], out);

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
