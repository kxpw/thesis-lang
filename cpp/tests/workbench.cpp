// ROADMAP 7.3 的验收测试：以 example 为中心的交互环境。
//
// 三件事分开测，因为它们坏起来是完全不同的坏法：
//   * 受影响集合（`affectedExamples`）—— 纯函数，给两段源码就要给一个确定的集合；
//   * 一键存 example（`insertExample`）—— 插的位置和行尾风格；
//   * 进程内跑 example（`runExamplesInProcess` / `probeCall`）—— **不经过链接器**
//     就能拿到真实结果。
//
// 最后一项是这个包的关键：`thesis test` 单文件 620–730 ms 里有六百多毫秒花在
// 出 `.obj` + clang 链接 + 起子进程上。这条测试跑得通，就说明那条路可以不走。
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "thesis/examples.h"
#include "thesis/run.h"
#include "thesis/toolchain.h"
#include "thesis/workbench.h"

namespace fs = std::filesystem;

namespace {

int failures = 0;
int cases = 0;
std::string label;
/// `thesis` 可执行文件路径（argv[1]）。没有就给空串，端到端用例跳过。
std::string thesisExe;

void require(bool condition, const std::string &message) {
  if (!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL %s: %s\n", label.c_str(), message.c_str());
  }
}

template <class F>
void test(const char *name, F body) {
  ++cases;
  label = name;
  try {
    body();
  } catch (const thesis::ThesisError &error) {
    require(false, "unexpected ThesisError: " + error.message);
  } catch (const std::exception &error) {
    require(false, std::string("unexpected exception: ") + error.what());
  }
}

/// 三函数样例：`shout` 调用 `greet`（用来验调用者闭包），`SUFFIX` 是顶层 const
/// （用来验「函数之外的字节变了」）。
std::string baseSource() {
  return
      "const SUFFIX: Text = \"!\"\n"
      "\n"
      "fn greet(name: Text) -> Text\n"
      "  intent \"返回一行问候。\"\n"
      "  example greet(\"world\") => \"hello, world\"\n"
      "  otherwise → \"hello, \" + name\n"
      "\n"
      "fn farewell(name: Text) -> Text\n"
      "  intent \"返回一行道别。\"\n"
      "  example farewell(\"world\") => \"bye, world\"\n"
      "  otherwise → \"bye, \" + name\n"
      "\n"
      "fn shout(name: Text) -> Text\n"
      "  intent \"问好并加感叹号；它调用 greet。\"\n"
      "  example shout(\"world\") => \"hello, world!\"\n"
      "  otherwise → greet(name) + SUFFIX\n";
}

std::string replaceOnce(std::string text, const std::string &from, const std::string &to) {
  const size_t at = text.find(from);
  if (at == std::string::npos) {
    ++failures;
    std::fprintf(stderr, "FAIL %s: 样例里找不到要替换的片段 %s\n", label.c_str(), from.c_str());
    return text;
  }
  return text.replace(at, from.size(), to);
}

thesis::Compiled frontend(const std::string &source, const std::string &file = "workbench.ths") {
  return thesis::compileFrontend(source, file);
}

std::vector<std::string> namesOf(const thesis::AffectedPlan &plan) { return plan.functions; }

/* ---------- 受影响集合 ---------- */

void plan_first_compile_runs_everything() {
  const std::string source = baseSource();
  thesis::Compiled compiled = frontend(source);
  const auto functions = thesis::workbenchFunctions(compiled);
  const auto plan = thesis::affectedExamples({}, functions, "", source);
  require(plan.first && plan.all, "第一次编译要全跑");
  require(plan.functions.size() == 3, "三个函数都要跑");
}

void plan_comment_only_change_runs_nothing() {
  const std::string before = baseSource();
  // 在 farewell 的函数体里插一行注释：行号全变了，但**语义**没变。
  const std::string after = replaceOnce(before, "  otherwise → \"bye, \" + name\n",
                                        "  # 一行注释，不该触发重跑\n  otherwise → \"bye, \" + name\n");
  thesis::Compiled beforeCompiled = frontend(before);
  thesis::Compiled afterCompiled = frontend(after);
  const auto plan = thesis::affectedExamples(thesis::workbenchFunctions(beforeCompiled),
                                             thesis::workbenchFunctions(afterCompiled), before, after);
  require(plan.empty(), "只加注释不算改动");
  require(!plan.globalChanged, "注释不是「函数之外的字节」");
}

void plan_function_body_change_is_narrow() {
  const std::string before = baseSource();
  const std::string after = replaceOnce(before, "\"bye, \" + name", "\"bye, \" + name + \"1\"");
  thesis::Compiled beforeCompiled = frontend(before);
  thesis::Compiled afterCompiled = frontend(after);
  const auto plan = thesis::affectedExamples(thesis::workbenchFunctions(beforeCompiled),
                                             thesis::workbenchFunctions(afterCompiled), before, after);
  require(!plan.all && !plan.globalChanged, "只改函数体不该全跑");
  require(namesOf(plan) == std::vector<std::string>{"farewell"}, "只跑 farewell 的 example");
}

void plan_caller_is_included() {
  const std::string before = baseSource();
  // 改 greet 的函数体：shout 的正文里出现 greet 这个名字，所以它也要重跑。
  const std::string after = replaceOnce(before, "\"hello, \" + name", "\"hi, \" + name");
  thesis::Compiled beforeCompiled = frontend(before);
  thesis::Compiled afterCompiled = frontend(after);
  const auto plan = thesis::affectedExamples(thesis::workbenchFunctions(beforeCompiled),
                                             thesis::workbenchFunctions(afterCompiled), before, after);
  require(!plan.all, "调用者闭包不是「全跑」");
  require(namesOf(plan) == (std::vector<std::string>{"greet", "shout"}),
          "greet 改了，调用它的 shout 也要重跑");
}

void plan_outside_change_runs_everything() {
  const std::string before = baseSource();
  const std::string after = replaceOnce(before, "const SUFFIX: Text = \"!\"", "const SUFFIX: Text = \"?\"");
  thesis::Compiled beforeCompiled = frontend(before);
  thesis::Compiled afterCompiled = frontend(after);
  const auto plan = thesis::affectedExamples(thesis::workbenchFunctions(beforeCompiled),
                                             thesis::workbenchFunctions(afterCompiled), before, after);
  require(plan.globalChanged && plan.all, "顶层 const 改了要全跑");
  require(plan.functions.size() == 3, "三个函数都要跑");
}

void plan_example_added_reruns_that_function() {
  const std::string before = baseSource();
  const std::string after = replaceOnce(before, "  example greet(\"world\") => \"hello, world\"\n",
                                        "  example greet(\"world\") => \"hello, world\"\n"
                                        "  example greet(\"thesis\") => \"hello, thesis\"\n");
  thesis::Compiled beforeCompiled = frontend(before);
  thesis::Compiled afterCompiled = frontend(after);
  const auto plan = thesis::affectedExamples(thesis::workbenchFunctions(beforeCompiled),
                                             thesis::workbenchFunctions(afterCompiled), before, after);
  require(!plan.all, "加一条 example 不该全跑");
  require(namesOf(plan) == (std::vector<std::string>{"greet", "shout"}),
          "新 example 要跑，调用者跟着跑");
}

void plan_removed_function_is_reported() {
  const std::string before = baseSource();
  // 删掉 farewell 整个函数。
  std::string after = before;
  const size_t start = after.find("fn farewell");
  const size_t end = after.find("fn shout");
  require(start != std::string::npos && end != std::string::npos, "样例里应有 farewell 与 shout");
  if (start != std::string::npos && end != std::string::npos) after.erase(start, end - start);
  thesis::Compiled beforeCompiled = frontend(before);
  thesis::Compiled afterCompiled = frontend(after);
  const auto plan = thesis::affectedExamples(thesis::workbenchFunctions(beforeCompiled),
                                             thesis::workbenchFunctions(afterCompiled), before, after);
  require(!plan.changed.empty(), "删掉的函数要出现在 changed 里");
}

/* ---------- 一键存 example ---------- */

void insert_after_intent() {
  const std::string source = baseSource();
  thesis::Compiled compiled = frontend(source);
  size_t line = 0;
  const std::string updated =
      thesis::insertExample(source, compiled, "greet", "greet(\"Bob\")", "\"hello, Bob\"", &line);
  require(line == 5, "插在 intent（第 4 行）的下一行");
  const std::vector<std::string> lines = thesis::splitLines(updated);
  require(lines.size() > 4, "插完还应该有第 5 行");
  if (lines.size() > 4) require(lines[4] == "  example greet(\"Bob\") => \"hello, Bob\"", "缩进照 intent 那一行");
}

void insert_parses_and_is_collected() {
  const std::string source = baseSource();
  thesis::Compiled compiled = frontend(source);
  const std::string updated =
      thesis::insertExample(source, compiled, "greet", "greet(\"Bob\")", "\"hello, Bob\"", nullptr);
  thesis::Compiled after = frontend(updated);
  const auto specs = thesis::collectExampleSpecs(after.program);
  require(specs.size() == 4, "四条 example（原来三条，加一条）");
  size_t greetExamples = 0;
  for (const thesis::ExampleSpec &spec : specs) {
    const std::string owner = spec.owner->sourceName.empty() ? spec.owner->name : spec.owner->sourceName;
    if (owner == "greet") ++greetExamples;
  }
  require(greetExamples == 2, "greet 名下两条");
}

void insert_twice_accumulates() {
  // 第二次插入照样落在 intent 之后，已有的那条往下挪一行。语言要求每个函数都写
  // intent，所以「没有 intent 时插在哪」这件事不存在，不需要测。
  const std::string source = baseSource();
  thesis::Compiled first = frontend(source);
  const std::string once =
      thesis::insertExample(source, first, "greet", "greet(\"Bob\")", "\"hello, Bob\"", nullptr);
  thesis::Compiled second = frontend(once);
  const std::string twice =
      thesis::insertExample(once, second, "greet", "greet(\"Ada\")", "\"hello, Ada\"", nullptr);
  thesis::Compiled after = frontend(twice);
  size_t greetExamples = 0;
  for (const thesis::ExampleSpec &spec : thesis::collectExampleSpecs(after.program)) {
    const std::string owner = spec.owner->sourceName.empty() ? spec.owner->name : spec.owner->sourceName;
    if (owner == "greet") ++greetExamples;
  }
  require(greetExamples == 3, "greet 名下三条（原来一条 + 加两条）");
}

void insert_keeps_crlf() {
  std::string source = baseSource();
  std::string crlf;
  for (char c : source) {
    if (c == '\n') crlf += '\r';
    crlf += c;
  }
  thesis::Compiled compiled = frontend(crlf);
  const std::string updated =
      thesis::insertExample(crlf, compiled, "greet", "greet(\"Bob\")", "\"hello, Bob\"", nullptr);
  require(updated.find("example greet(\"Bob\") => \"hello, Bob\"\r\n") != std::string::npos,
          "行尾风格跟随原文件（CRLF）");
}

void insert_unknown_function_is_an_error() {
  const std::string source = baseSource();
  thesis::Compiled compiled = frontend(source);
  bool caught = false;
  try {
    thesis::insertExample(source, compiled, "nope", "nope(1)", "0", nullptr);
  } catch (const thesis::ThesisError &error) {
    caught = true;
    require(error.message.find("找不到函数") != std::string::npos, "错误要说清找不到函数");
  }
  require(caught, "找不到函数要报错，不猜");
}

/* ---------- 进程内跑 example ---------- */

void run_in_process_reports_results() {
  thesis::Compiled compiled = frontend(baseSource());
  const auto specs = thesis::collectExampleSpecs(compiled.program);
  require(specs.size() == 3, "三条 example");
  const thesis::InProcessRun run = thesis::runExamplesInProcess(compiled, specs);
  require(run.results.size() == 3, "三条结果");
  for (const thesis::ExampleResult &result : run.results)
    require(result.passed, "样例里的 example 全过：" + result.actual);
  require(run.totalMs < 5000.0, "进程内跑一遍不该慢到 5 秒");
}

void run_in_process_reports_a_failure() {
  std::string source = baseSource();
  source = replaceOnce(source, "example farewell(\"world\") => \"bye, world\"",
                       "example farewell(\"world\") => \"nope\"");
  thesis::Compiled compiled = frontend(source);
  const auto specs = thesis::collectExampleSpecs(compiled.program);
  const thesis::InProcessRun run = thesis::runExamplesInProcess(compiled, specs);
  require(run.results.size() == 3, "三条结果");
  bool sawFailure = false;
  for (const thesis::ExampleResult &result : run.results) {
    if (result.passed) continue;
    sawFailure = true;
    require(result.actual.find("bye, world") != std::string::npos, "失败要给出实际值");
  }
  require(sawFailure, "期望值写错要被判失败");
}

/* ---------- 试一条调用 ---------- */

void probe_borrows_a_sibling_expectation() {
  thesis::Compiled compiled = frontend(baseSource());
  const thesis::ProbeResult probe = thesis::probeCall(compiled, "greet", "greet(\"Bob\")");
  require(probe.display == "\"hello, Bob\"", "拿到真实返回值的显示文本：" + probe.display);
  require(probe.typeName == "Text", "返回类型是 Text：" + probe.typeName);
}

void probe_synthesizes_a_placeholder_when_there_is_no_example() {
  // 一条 example 都没有的函数：按推断出的具体类型现造占位值（Int → 0）。
  const std::string source =
      "fn double(n: Int) -> Int\n"
      "  intent \"把输入乘二。\"\n"
      "  otherwise → n * 2\n";
  thesis::Compiled compiled = frontend(source);
  const thesis::ProbeResult probe = thesis::probeCall(compiled, "double", "double(21)");
  require(probe.display == "42", "真实返回值是 42：" + probe.display);
  require(probe.typeName == "Int", "返回类型是 Int：" + probe.typeName);
}

void probe_unknown_function_is_an_error() {
  thesis::Compiled compiled = frontend(baseSource());
  bool caught = false;
  try {
    thesis::probeCall(compiled, "nope", "nope(1)");
  } catch (const thesis::ThesisError &error) {
    caught = true;
    require(error.message.find("找不到函数") != std::string::npos, "错误要说清找不到函数");
  }
  require(caught, "找不到函数要报错");
}

/* ---------- 端到端：真跑 `thesis example add` + `thesis check` ---------- */

/// 这两条都不需要 clang：`example add` 走进程内 JIT，`check` 不出码。
/// 所以这个用例在没装 LLVM 的机器上也跑得动。
void cli_end_to_end_add_then_check() {
  if (thesisExe.empty()) {
    std::printf("（跳过端到端用例：没有给 thesis 可执行文件路径）\n");
    return;
  }
  std::error_code ec;
  const fs::path dir = fs::temp_directory_path() /
      ("thesis-workbench-cli-" + std::to_string(std::random_device{}()));
  require(fs::create_directory(dir, ec), "建临时目录");
  const fs::path file = dir / "greet.ths";
  {
    std::ofstream out(file, std::ios::binary);
    out << "fn greet(name: Text) -> Text\n"
           "\n"
           "  intent \"返回一行问候。\"\n"
           "  example greet(\"world\") => \"hello, world\"\n"
           "\n"
           "  otherwise → \"hello, \" + name\n";
  }

  const thesis::ProcResult added =
      thesis::captureProcess(thesisExe, {"example", "add", file.string(), "greet", "greet(\"Ada\")"});
  require(added.code == 0, "example add 成功：" + added.stderrText);

  // 期望值是**跑出来的**：「试出来的调用」那行里应该有真实返回值。
  require(added.stdoutText.find("\"hello, Ada\"") != std::string::npos,
          "example add 打印了试出来的返回值：" + added.stdoutText);
  {
    std::ifstream in(file, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    require(text.find("  example greet(\"Ada\") => \"hello, Ada\"") != std::string::npos,
            "新 example 写进了文件，且缩进是两格");
  }

  const thesis::ProcResult checked = thesis::captureProcess(thesisExe, {"check", file.string()});
  require(checked.code == 0, "落盘之后 check 通过：" + checked.stderrText);

  // 反例：显式给错的期望值，必须被拒绝，而且文件一个字节都不动。
  std::string before;
  {
    std::ifstream in(file, std::ios::binary);
    before.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  const thesis::ProcResult rejected =
      thesis::captureProcess(thesisExe, {"example", "add", file.string(), "greet", "greet(\"Zed\")",
                                         "\"definitely wrong\""});
  require(rejected.code != 0, "错的期望值要被拒绝");
  std::string after;
  {
    std::ifstream in(file, std::ios::binary);
    after.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  require(after == before, "被拒绝时文件没有改动");

  fs::remove_all(dir, ec);
}

}  // namespace

int main(int argc, char **argv) {
  if (argc > 1) thesisExe = argv[1];
  test("plan_first_compile_runs_everything", plan_first_compile_runs_everything);
  test("plan_comment_only_change_runs_nothing", plan_comment_only_change_runs_nothing);
  test("plan_function_body_change_is_narrow", plan_function_body_change_is_narrow);
  test("plan_caller_is_included", plan_caller_is_included);
  test("plan_outside_change_runs_everything", plan_outside_change_runs_everything);
  test("plan_example_added_reruns_that_function", plan_example_added_reruns_that_function);
  test("plan_removed_function_is_reported", plan_removed_function_is_reported);
  test("insert_after_intent", insert_after_intent);
  test("insert_parses_and_is_collected", insert_parses_and_is_collected);
  test("insert_twice_accumulates", insert_twice_accumulates);
  test("insert_keeps_crlf", insert_keeps_crlf);
  test("insert_unknown_function_is_an_error", insert_unknown_function_is_an_error);
  test("run_in_process_reports_results", run_in_process_reports_results);
  test("run_in_process_reports_a_failure", run_in_process_reports_a_failure);
  test("probe_borrows_a_sibling_expectation", probe_borrows_a_sibling_expectation);
  test("probe_synthesizes_a_placeholder_when_there_is_no_example",
       probe_synthesizes_a_placeholder_when_there_is_no_example);
  test("probe_unknown_function_is_an_error", probe_unknown_function_is_an_error);
  test("cli_end_to_end_add_then_check", cli_end_to_end_add_then_check);

  std::printf("workbench: %d 个用例，%d 个失败\n", cases, failures);
  return failures ? 1 : 0;
}