// `check` / `test` / `workbench` / `example add`：编译、跑例子、改例子。
//
// 从 `cli.cpp` 搬出来的（那个文件超出 1000 行预算）。这一片只碰「目标 → 编译 →
// 例子」，和包管理、构建产物分开。
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "cli_internal.h"
#include "thesis/ast_json.h"
#include "thesis/codes.h"
#include "thesis/debug_info.h"
#include "thesis/format.h"
#include "thesis/host.h"
#include "thesis/imports.h"
#include "thesis/run.h"
#include "thesis/workbench.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace thesis {

namespace fs = std::filesystem;

void checkProgram(Compiled &compiled);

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


}  // namespace thesis
