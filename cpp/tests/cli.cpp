// 端到端:直接跑编译出来的 `thesis` 可执行文件。
//
// 这一层测的是「命令行契约」——退出码、stdout、错误诊断长什么样。
// 单元测试测的是内部函数,两者不重复。
//
// 重要:`test` 和 `run` 需要链接器(clang),所以这类用例统一走 `llvmBin()`;
// 没装就**跳过**而不是失败——环境问题不该让代码看起来错了。
// 真正验证代码生成的地方是 `tests/golden.cpp` 那批 fixtures。

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <random>
#include <string>
#include <vector>

#include "support/platform_examples.h"
#include "thesis/toolchain.h"

namespace fs = std::filesystem;

namespace {

using thesis::ProcResult;
using thesis::captureProcess;

std::string g_exe;

struct Run {
  std::string stdoutText;
  std::string stderrText;
  int code = -1;
};

std::string normalize(std::string s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') {
      out.push_back('\n');
      ++i;
      continue;
    }
    out.push_back(s[i]);
  }
  return out;
}

Run runWith(const std::string &bin, const std::vector<std::string> &args) {
  std::vector<std::string> full;
  full.push_back(g_exe);
  for (const std::string &a : args) full.push_back(a);
  ProcResult r = captureProcess(full[0], std::vector<std::string>(full.begin() + 1, full.end()));
  Run out;
  out.stdoutText = normalize(r.stdoutText);
  out.stderrText = normalize(r.stderrText);
  out.code = r.code;
  (void)bin;
  return out;
}

/// 不需要 LLVM 的命令(check / emit / ast / tokens)。
Run run(const std::vector<std::string> &args) { return runWith("", args); }

bool contains(const std::string &hay, const std::string &needle) {
  return hay.find(needle) != std::string::npos;
}

int g_failures = 0;
const char *g_case = "";

void report(const std::string &what) {
  ++g_failures;
  std::printf("  FAIL %s\n    %s\n", g_case, what.c_str());
}

/// 找到可用的 LLVM 目录。空串表示「clang 在 PATH 里」;
/// nullopt 语义用 hasClang=false 表达,调用方跳过。
bool llvmBin(std::string &bin) {
  const char *env = std::getenv("THESIS_LLVM_BIN");
  if (env != nullptr) {
    std::string name = std::string(env) + "/clang";
#ifdef _WIN32
    name += ".exe";
#endif
    FILE *probe = fopen(name.c_str(), "rb");
    if (probe != nullptr) {
      fclose(probe);
      bin = env;
      return true;
    }
  }
  const char *finder =
#ifdef _WIN32
      "where";
#else
      "which";
#endif
  ProcResult r = captureProcess(finder, {"clang"});
  if (r.code == 0) {
    bin.clear();
    return true;
  }
  return false;
}

/* ---------- 用例 ---------- */

void test_command_runs_every_example() {
  g_case = "test_command_runs_every_example";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM(设 THESIS_LLVM_BIN 或把 clang 放进 PATH)\n");
    return;
  }
  // `examples/` 里有两个 Windows 专有的示例（`library "msvcrt"` / `_strdup`）。
  // POSIX 上把它们换成等价写法（`library "c"` / `strdup`）暂存到临时目录，再
  // 整目录跑：「整个 examples 目录一次跑通」这条回归在 Linux 上也成立，而不是
  // 靠跳过。Windows 上 stageExamples 原样返回 "../examples"，不复制不改写。
  const fs::path staged = fs::temp_directory_path() /
      ("thesis-cli-examples-" + std::to_string(thesis::currentProcessId()));
  const std::string examples = thesis_test::stageExamples("../examples", staged) + "/";
  Run r = runWith(bin, {"test", examples});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  // 计数随样例一起长大,所以只钉「全部通过」这件事,不钉具体数字。
  if (!contains(r.stdoutText, "个例子通过")) report("stdout 缺少总数:\n" + r.stdoutText);
  if (contains(r.stdoutText, "处失败")) report("stdout 里有失败:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "fn greet")) report("stdout 缺少 fn greet:\n" + r.stdoutText);
  // Typed examples retain named error values; display no longer depends on enum indices.
  if (!contains(r.stdoutText, "ok    half(3) => Err(DivideError.Odd)"))
    report("stdout 缺少 half(3):\n" + r.stdoutText);
  // 列表基础能力走正式 examples 回归，不扩充 golden fixture 契约。
  if (!contains(r.stdoutText, "ok    sum_items([2, 3, 5]) => 10")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    sum_items([]) => 0")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    lists() => 43")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    empty_list() => 7")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    list_boundaries() => true")) report("stdout:\n" + r.stdoutText);
  // 带字段的变体能一路走到代码生成，并按活动字段比较。
  if (!contains(r.stdoutText, "ok    describe(Request.Stop) => \"stop\""))
    report("stdout 缺少 describe(Request.Stop):\n" + r.stdoutText);
  std::error_code stagedEc;
  fs::remove_all(staged, stagedEc);
}

void run_command_executes_main() {
  g_case = "run_command_executes_main";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  Run r = runWith(bin, {"run", "../examples/main.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  std::string want = "warning: fn main 没有 example —— 例子就是这个函数的规格\nhello, from thesis\n";
  if (r.stdoutText != want) report("stdout 不等:\n  实际:" + r.stdoutText + "\n  期望:" + want);
}

void options_and_results_run_end_to_end() {
  g_case = "options_and_results_run_end_to_end";
  Run examples = run({"test", "../examples/option.ths"});
  if (examples.code != 0) report(examples.stderrText + examples.stdoutText);
  for (const std::string &expected : {"option_values() => 14", "closure_option(0) => 30",
       "closure_option(5) => 36", "result_add(0) => Err(Failure.Missing)",
       "result_add(4) => Ok(7)", "result_sum(1, 0) => Err(Failure.Missing)", "result_or(0) => 0", "typed_payload() => \"hello\"", "nested_values() => 5",
       "optional_bool(false) => Some(false)", "optional_text(\"hello\") => Some(\"hello\")",
       "optional_list([1, 2]) => Some([1, 2])", "optional_list([]) => Some([])",
       "optional_enum(Failure.Missing) => Some(Failure.Missing)", "optional_nested() => Some(Some(3))",
       "capture_globals() => \"globaltext\"", "closure_result(0) => Err(Failure.Missing)",
       "closure_result(4) => Ok(7)", "different_payload(0) => None",
       "expression_cfg(3) => Some(4)",
       "capture_payloads(Some([2, 3]), \"hello\", true, Failure.Missing) => 2"})
    if (!contains(examples.stdoutText, expected)) report("missing " + expected + "\n" + examples.stdoutText);
  Run program = run({"run", "../examples/option.ths"});
  if (program.code != 0) report(program.stderrText);
  if (!contains(program.stdoutText, "finished\n")) report(program.stdoutText);
}

/// ROADMAP.md 阶段 0:2026-11-11 审计里实测出来的问题,逐条钉住。
///
/// 两半。前一半是「以前会读到已释放内存的程序现在算对了」(`examples/escape.ths`);
/// 后一半是「以前 check 放过、test 才炸(或者干脆后端校验失败)的程序,现在 check
/// 就拒绝,而且每一条都带诊断码、`--error-format=json` 给的是 JSON」。
void phase0_audit_regressions() {
  g_case = "phase0_audit_regressions";
  Run escape = run({"test", "../examples/escape.ths"});
  if (escape.code != 0) report(escape.stderrText + escape.stdoutText);
  for (const std::string &expected : {"ok    closure_outlives_frame(1) => 3",
       "ok    closure_keeps_text(1) => \"hello, world\"", "ok    closure_keeps_set(1) => 1",
       "ok    closure_survives_reassign(1) => 1", "ok    closure_keeps_list(5) => 6",
       "ok    list_keeps_set(1) => 1", "ok    option_keeps_list(1) => 3"})
    if (!contains(escape.stdoutText, expected)) report("missing " + expected + "\n" + escape.stdoutText);

  const std::vector<std::pair<std::string, std::string>> rejected = {
      {"phase0/err-const-call.ths", "T0414"},
      {"phase0/err-question-mark.ths", "T0202"},    {"phase0/err-generic-arity.ths", "T0451"},
      {"phase0/err-result-match-missing.ths", "T0431"},
      // 阶段 1 第 1 项:Result 的错误类型必须具名;半成品不能留到发射。
      {"phase1/err-result-unnamed-error.ths", "T0402"}, {"phase1/err-result-same-types.ths", "T0402"},
      {"phase1/err-result-partial.ths", "T0403"},       {"phase1/err-result-wrong-branch.ths", "T0414"}};
  for (const auto &c : rejected) {
    const std::string file = "fixtures/" + c.first;
    Run json = run({"check", "--error-format=json", file});
    if (json.code == 0) report(c.first + ": check 应该拒绝它");
    if (!contains(json.stderrText, "{\"level\":\"error\",\"code\":\"" + c.second + "\""))
      report(c.first + ": 期望 JSON 诊断带码 " + c.second + "，实际 stderr:\n" + json.stderrText);
    if (contains(json.stderrText, "后端 bug")) report(c.first + ": 前端漏检，落到了后端校验");
    Run shortForm = run({"check", "--error-format=short", file});
    if (!contains(shortForm.stderrText, "error[" + c.second + "]"))
      report(c.first + ": short 格式没有带码:\n" + shortForm.stderrText);
    // check 和 test 拒绝的是同一批程序。
    Run tested = run({"test", file});
    if (tested.code == 0) report(c.first + ": check 拒绝了，test 却通过了");
  }
}

void structural_equality_acceptance() {
  g_case = "structural_equality_acceptance";
  for (const std::string &file : {"fixtures/phase0/err-list-eq.ths",
       "fixtures/phase0/err-result-eq.ths", "../examples/equality.ths"}) {
    const Run checked = run({"check", file});
    if (checked.code != 0) report(file + ": " + checked.stderrText);
    const Run tested = run({"test", file});
    if (tested.code != 0 || !contains(tested.stdoutText, "个例子通过"))
      report(file + ": " + tested.stderrText + tested.stdoutText);
    if (file == "../examples/equality.ths")
      for (const std::string &expected : {"same(Shape.Circle(1), Shape.Circle(2)) => false",
           "equality_context() => true", "nested_maps() => true", "composite_keys() => true",
           "composite_sets() => true", "collection_context() => true",
           "maps_keep_closure_values() => 7", "composite_set_snapshot() => true",
           "constant_equality() => true", "enum_collection_keys() => true"})
        if (!contains(tested.stdoutText, expected)) report("missing " + expected + "\n" + tested.stdoutText);
  }
  const std::vector<std::pair<std::string, std::string>> rejected = {
      {"closure", "T0411"}, {"list-closure", "T0411"}, {"option-closure", "T0411"},
      {"result-closure", "T0411"}, {"hidden-closure", "T0411"},
      {"nested-hidden-closure", "T0411"}, {"map-value-closure", "T0411"},
      {"map-key-closure", "T0411"}, {"set-closure", "T0411"}, {"forward-map-key", "T0411"},
      {"enum-only-map-key", "T0411"},
      {"unknown-none", "T0411"}, {"unknown-list", "T0403"}, {"unknown-result", "T0411"},
      {"mismatch", "T0411"}, {"ordering", "T0411"},
      {"nonscalar-stack", "T0414"}};
  const std::vector<std::pair<std::string, std::string>> removedCollections = {
      {"unknown-map", "T0403"}, {"other-collection", "T0409"}};
  for (const auto &test : removedCollections) {
    const std::string file = "fixtures/phase1/err-equality-" + test.first + ".ths";
    for (const std::string &command : {"check", "test"}) {
      const Run json = run({command, "--error-format=json", file});
      if (json.code == 0 || !contains(json.stderrText, "\"code\":\"" + test.second + "\""))
        report(file + ": wrong JSON diagnostic\n" + json.stderrText);
    }
  }
  for (const auto &test : rejected) {
    const std::string file = "fixtures/phase1/err-equality-" + test.first + ".ths";
    for (const std::string &command : {"check", "test"}) {
      const Run human = run({command, file});
      if (human.code == 0 || contains(human.stderrText, "后端 bug"))
        report(file + ": frontend did not reject " + command + "\n" + human.stderrText);
      if (contains(test.first, "closure") || test.first == "forward-map-key" ||
          test.first == "enum-only-map-key")
        if (!contains(human.stderrText, "Fn")) report(file + ": missing incomparable component\n" + human.stderrText);
      const Run json = run({command, "--error-format=json", file});
      if (json.code == 0 || !contains(json.stderrText, "\"code\":\"" + test.second + "\""))
        report(file + ": wrong JSON diagnostic\n" + json.stderrText);
      const Run shortForm = run({command, "--error-format=short", file});
      if (shortForm.code == 0 || !contains(shortForm.stderrText, "error[" + test.second + "]"))
        report(file + ": wrong short diagnostic\n" + shortForm.stderrText);
    }
  }
}

void record_projection_acceptance() {
  g_case = "record_projection_acceptance";
  const std::string positive = "../examples/records.ths";
  const Run checked = run({"check", positive});
  if (checked.code != 0) report("record check failed:\n" + checked.stderrText + checked.stdoutText);
  const Run tested = run({"test", "--leak-check", positive});
  if (tested.code != 0 || !contains(tested.stdoutText, "\n10 个例子通过\n") ||
      !contains(tested.stdoutText, "内存检查：10 个例子，0 个不平衡"))
    report("record examples or ownership failed:\n" + tested.stderrText + tested.stdoutText);
  for (const std::string &expected : {"temporary_name() => \"42\"", "temporary_tags() => \"3\"",
       "temporary_callback() => 12", "list_record_name() => \"8\"", "map_record_name() => \"7\"",
       "result_record_name() => \"9\"", "constant_record_fields() => true"})
    if (!contains(tested.stdoutText, expected)) report("missing " + expected + "\n" + tested.stdoutText);

  struct RejectedRecord { const char *name; const char *code; const char *message; };
  const RejectedRecord rejected[] = {
      {"multi-parameter", "T0438", "这个枚举有 2 个变体"},
      {"multi-payload", "T0438", "这个枚举有 2 个变体"},
      {"missing", "T0438", "没有字段"},
      {"assign", "T0425", "赋值左边要是一个名字"},
      {"scalar", "T0438", "没有字段"},
      {"generic-multi", "T0438", "这个枚举有 2 个变体"}};
  for (const auto &test : rejected) {
    const std::string file = "fixtures/phase1/err-record-" + std::string(test.name) + ".ths";
    for (const std::string &command : {"check", "test"}) {
      for (const std::string &format : {"human", "json", "short"}) {
        const Run result = run({command, "--error-format=" + format, file});
        const std::string context = file + " " + command + "/" + format;
        const std::string output = result.stderrText + result.stdoutText;
        if (result.code == 0 || contains(output, "后端 bug") || contains(output, "后端bug"))
          report(context + ": frontend did not reject cleanly\n" + output);
        if (!contains(result.stderrText, test.message))
          report(context + ": missing projection diagnostic reason\n" + result.stderrText);
        // Human output intentionally omits diagnostic IDs; JSON/short preserve them.
        if (format == "json" && !contains(result.stderrText, "\"code\":\"" + std::string(test.code) + "\""))
          report(context + ": wrong JSON diagnostic code\n" + result.stderrText);
        if (format == "short" && !contains(result.stderrText, "error[" + std::string(test.code) + "]"))
          report(context + ": wrong short diagnostic code\n" + result.stderrText);
      }
    }
  }
  const Run explain = run({"explain", "T0438"});
  if (explain.code != 0 || !contains(explain.stdoutText, "恰好一个变体") ||
      !contains(explain.stdoutText, "match"))
    report("record projection explain contract failed:\n" + explain.stderrText + explain.stdoutText);
}

void recursive_type_acceptance() {
  g_case = "recursive_type_acceptance";
  for (const std::string &file : {"../examples/recursive.ths", "fixtures/phase1/ok-recursive-deep.ths",
                                   "fixtures/phase0/err-recursive-enum.ths",
                                   "fixtures/phase1/err-equality-recursive-list.ths",
                                   "fixtures/phase1/err-equality-recursive-map.ths",
                                   "fixtures/phase1/ok-recursive-fields.ths"}) {
    const Run checked = run({"check", file});
    if (checked.code != 0) report(file + ": check failed\n" + checked.stderrText);
    const Run tested = run({"test", "--leak-check", file});
    if (tested.code != 0 || !contains(tested.stdoutText, "个例子通过") ||
        !contains(tested.stdoutText, "0 个不平衡"))
      report(file + ": recursive value/ownership failure\n" + tested.stderrText + tested.stdoutText);
    if (contains(file, "deep")) {
      if (!contains(tested.stdoutText, "discard_chain(100000) => 100000"))
        report("missing hundred-thousand-node release acceptance\n" + tested.stdoutText);
    } else if (file == "../examples/recursive.ths") {
      for (const std::string &part : {"mirror(Expr.Add", "MutualB.Back(MutualA.End)",
           "Branches.Node", "OptionalLink.Link", "recursive_containers() => true", "generic_link("})
        if (!contains(tested.stdoutText, part)) report("missing recursive behavior " + part);
    }
  }
  for (const std::string &suffix : {"no-base", "mutual-no-base", "generic-no-base"}) {
    const std::string file = "fixtures/phase1/err-recursive-" + suffix + ".ths";
    for (const std::string &command : {"check", "test"}) {
      for (const std::string &format : {"human", "json", "short"}) {
        const Run result = run({command, "--error-format=" + format, file});
        if (result.code == 0 || contains(result.stderrText, "后端 bug"))
          report(file + ": finite-base rejection missing\n" + result.stderrText);
        if (format == "json" && !contains(result.stderrText, "\"code\":\"T0457\""))
          report(file + ": wrong JSON code\n" + result.stderrText);
        if (format == "short" && !contains(result.stderrText, "error[T0457]"))
          report(file + ": wrong short code\n" + result.stderrText);
      }
    }
  }
  const Run explained = run({"explain", "T0457"});
  if (explained.code != 0 || !contains(explained.stdoutText, "基"))
    report("recursive finite-base explain missing\n" + explained.stderrText + explained.stdoutText);
}

void float_acceptance() {
  g_case = "float_acceptance";
  const std::string source = "../examples/floats.ths";
  const Run checked = run({"check", source});
  if (checked.code != 0) report("Float examples check failed\n" + checked.stderrText);
  const Run tested = run({"test", "--leak-check", source});
  if (tested.code != 0 || !contains(tested.stdoutText, "0 个不平衡"))
    report("Float examples failed\n" + tested.stderrText + tested.stdoutText);
  for (const std::string &part : {"decimal_precision() => false", "ieee_values() => true",
       "truncate_float(3.9) => Some(3)", "float_containers() => true", "float_constants() => true",
       "range_unchanged(5) => 10"})
    if (!contains(tested.stdoutText, part)) report("missing Float behavior " + part);
  const std::vector<std::pair<std::string, std::string>> rejected = {
      {"mixed", "T0411"}, {"trailing-dot", "T0202"}, {"leading-dot", "T0202"},
      {"int-argument", "T0414"}, {"map-key", "T0414"}, {"set-element", "T0414"},
      {"nested-key", "T0414"}, {"remainder", "T0411"}, {"overflow", "T0458"},
      {"underflow", "T0458"}, {"exponent", "T0202"}};
  for (const auto &entry : rejected) {
    const auto file = "fixtures/phase1/err-float-" + entry.first + ".ths";
    for (const std::string &command : {"check", "test"}) {
      for (const std::string &format : {"human", "json", "short"}) {
        const Run result = run({command, "--error-format=" + format, file});
        if (result.code == 0 || contains(result.stderrText, "后端 bug"))
          report(file + " did not fail in the frontend\n" + result.stderrText);
        if (format == "json" && !contains(result.stderrText, "\"code\":\"" + entry.second + "\""))
          report(file + " wrong JSON code\n" + result.stderrText);
        if (format == "short" && !contains(result.stderrText, "error[" + entry.second + "]"))
          report(file + " wrong short code\n" + result.stderrText);
      }
    }
  }
  const Run explained = run({"explain", "T0458"});
  if (explained.code != 0 || !contains(explained.stdoutText, "Float"))
    report("Float literal range diagnostic explain missing\n" + explained.stderrText + explained.stdoutText);
  const Run formatted = run({"format", source});
  if (formatted.code != 0 || !contains(formatted.stdoutText, "1.5") || !contains(formatted.stdoutText, "0..n"))
    report("Float formatting lost decimal literals or integer ranges\n" + formatted.stderrText);
}

void option_api_acceptance() {
  g_case = "option_api_acceptance";
  // 1.9：哨兵 API 返回 Option；每个改签名的函数都有「有值 / 没有值」两条 example。
  for (const std::string &file : {"fixtures/phase1/ok-list-get-option.ths",
       "fixtures/phase1/ok-map-get-option.ths", "fixtures/phase1/ok-text-to-int-option.ths",
       "fixtures/phase1/ok-env-get-option.ths", "fixtures/phase1/ok-let-match.ths"}) {
    const Run checked = run({"check", file});
    if (checked.code != 0) report(file + ": check failed\n" + checked.stderrText);
    const Run tested = run({"test", "--leak-check", file});
    if (tested.code != 0 || !contains(tested.stdoutText, "个例子通过") ||
        !contains(tested.stdoutText, "0 个不平衡"))
      report(file + ": Option API examples failed\n" + tested.stderrText + tested.stdoutText);
  }
  // 旧写法报参数个数错误，提示里写明新写法；human/json 带提示，short 带码。
  const std::vector<std::pair<std::string, std::string>> removed = {
      {"list-get", "list_get(xs, i) 返回 Option<T>"},
      {"map-get", "map_get(m, k) 返回 Option<V>"},
      {"text-to-int", "text_to_int(s) 返回 Option<Int>"},
      // 7.6 起 `env_get` 的第一个参数是 `Env` 能力，1.9 的一参数写法同样报 T0413。
      {"env-get", "env_get(env, name) 返回 Option<Text>"}};
  for (const auto &entry : removed) {
    const std::string file = "fixtures/phase1/err-" + entry.first + "-fallback.ths";
    for (const std::string &command : {"check", "test"}) {
      for (const std::string &format : {"human", "json", "short"}) {
        const Run result = run({command, "--error-format=" + format, file});
        if (result.code == 0 || contains(result.stderrText, "后端 bug"))
          report(file + ": old fallback form was not rejected\n" + result.stderrText);
        if (!contains(result.stderrText, "参数数量错误"))
          report(file + ": missing arity message in " + format + "\n" + result.stderrText);
        if (format != "human" && !contains(result.stderrText, "T0413"))
          report(file + ": missing T0413 in " + format + "\n" + result.stderrText);
        if (format != "short" && !contains(result.stderrText, entry.second))
          report(file + ": hint does not spell out the new form in " + format + "\n" + result.stderrText);
      }
    }
  }
  // Iterator 类型已删除；注解报「Iterator 已删除」并指向 for。
  for (const std::string &command : {"check", "test"}) {
    const Run result = run({command, "--error-format=json", "fixtures/phase1/err-iterator-removed.ths"});
    if (result.code == 0 || !contains(result.stderrText, "\"code\":\"T0403\"") ||
        !contains(result.stderrText, "Iterator 已删除") || !contains(result.stderrText, "遍历用 for"))
      report("Iterator removal diagnostic missing\n" + result.stderrText);
  }
}

void large_list_equality_is_stack_safe() {
  g_case = "large_list_equality_is_stack_safe";
  const fs::path dir = fs::temp_directory_path() /
      ("thesis-equality-large-" + std::to_string(std::random_device{}()));
  if (!fs::create_directory(dir)) { report("cannot create equality stress directory"); return; }
  const fs::path file = dir / "large.ths";
  {
    std::ofstream out(file, std::ios::binary);
    out << "fn large() -> Bool\n  intent \"Compare one hundred thousand elements iteratively.\"\n"
        << "  example large() => true\n";
    // Literal construction is linear too: repeated list_append would spend quadratic
    // time building the input and would obscure the equality algorithm's behavior.
    for (const std::string &name : {"left", "right"}) {
      out << "  let " << name << " = [";
      for (int i = 0; i < 100000; ++i) { if (i) out << ','; out << i; }
      out << "]\n";
    }
    out << "  otherwise → left == right and not (left != right) and len(left) == 100000\n";
    if (!out.good()) report("cannot write equality stress fixture");
  }
  const Run result = run({"test", file.string()});
  if (result.code != 0 || !contains(result.stdoutText, "large() => true"))
    report("100000-element comparison failed:\n" + result.stderrText + result.stdoutText);
  std::error_code ec;
  fs::remove_all(dir, ec);
  if (ec) report("equality stress cleanup: " + ec.message());
}

/// ROADMAP.md 阶段 1 第 1 项:Result 的成功支可以是任何类型,失败支可以是带字段的枚举。
/// 这些签名以前在类型层就被拒了(「现有 Result ABI 仅支持…」)。
void results_carry_any_payload() {
  g_case = "results_carry_any_payload";
  Run r = run({"test", "../examples/result_payloads.ths"});
  if (r.code != 0) report(r.stderrText + r.stdoutText);
  for (const std::string &expected : {"ok    greeting(\"world\") => Ok(\"hello, world\")",
       "ok    sessions(\"alice\", 2) => Ok([\"alice-1\", \"alice-2\"])",
       "ok    summary(\"alice\", 0) => \"bad limit\"", "ok    summary(\"bob\", 2) => \"suspended: bob\"",
       "ok    first_or(\"bob\", \"none\") => \"none\"", "ok    lookup(0) => Ok(None)",
       "ok    lookup_or((-3)) => -3", "ok    touched(0) => false", "ok    pick(1) => Ok(\"one\")"})
    if (!contains(r.stdoutText, expected)) report("missing " + expected + "\n" + r.stdoutText);
}

void local_bindings_run_end_to_end() {
  g_case = "local_bindings_run_end_to_end";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  // let 是第一个需要栈上地址的构造:alloca + store + load 三条都得对,
  // 而且名字要在后面的分支里还看得见。
  Run r = runWith(bin, {"test", "../examples/let.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  if (!contains(r.stdoutText, "ok    total(3) => 12")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    total((-1)) => 0")) report("stdout:\n" + r.stdoutText);
}

void closures_run_end_to_end() {
  g_case = "closures_run_end_to_end";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  // 闭包要真的把被捕获的值带过去:adder 的两次调用差在 n 上,
  // two_adders 的两次调用差在各自扣住的常数上。
  // 只要环境填错一次,这两组期望值就对不上。
  Run r = runWith(bin, {"test", "../examples/closure.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  if (!contains(r.stdoutText, "ok    adder(1, 10) => 11")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    adder(5, 10) => 15")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    two_adders() => 103")) report("stdout:\n" + r.stdoutText);
}

void assignments_run_end_to_end() {
  g_case = "assignments_run_end_to_end";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  // 赋值要真的写回栈槽,而读要重新 load —— 写错了这两条里的任何一条,
  // 都会得到「能编但算错」的二进制。期望值刻意让中间结果不等于初值。
  Run r = runWith(bin, {"test", "../examples/mut.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  if (!contains(r.stdoutText, "ok    accumulate(3) => 14")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    accumulate(0) => 8")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    both_branches_read_the_update() => 7"))
    report("stdout:\n" + r.stdoutText);
}

void consts_run_end_to_end() {
  g_case = "consts_run_end_to_end";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  // 顶层常量发成 `internal constant`、每次引用走一次 load —— 两条里错一条,
  // 读到的就是 0 而不是 `MAX`。期望值刻意让常量参与运算。
  Run r = runWith(bin, {"test", "../examples/const.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  if (!contains(r.stdoutText, "ok    total(3) => 26")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    total(20) => 23")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    cap_only(1) => 42")) report("stdout:\n" + r.stdoutText);
}

void loops_run_end_to_end() {
  g_case = "loops_run_end_to_end";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  // 循环写错的样子很多,这里各钉一种:
  //   - `sum_to` / `sum_range` 让回边真的成立,且 `for` 的终点不含;
  //   - `inner_runs_once` 让 `break` 绑最近一层、`for` 的 step 不被跳过;
  //   - `skip_tail` 让 `continue` 落到 step 而不是停在原地(否则死循环);
  //   - `block_let` 让体里的 `let` 每轮重新绑定。
  Run r = runWith(bin, {"test", "../examples/loop.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  if (!contains(r.stdoutText, "ok    sum_to(10) => 55")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    sum_range(4) => 6")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    first_step(100) => 1")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    inner_runs_once(5) => 5")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    skip_tail(3) => 9")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    block_let(4) => 2")) report("stdout:\n" + r.stdoutText);
}

void check_command_reports_warnings_without_failing() {
  g_case = "check_command_reports_warnings_without_failing";
  Run r = run({"check", "../examples/"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code));
  // check 扫的是整个目录,样例数量会变;要钉的是「警告不算失败」。
  if (!contains(r.stdoutText, "个文件通过")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "条警告")) report("stdout 缺少警告计数:\n" + r.stdoutText);
  if (contains(r.stdoutText, "个文件失败")) report("check 不该失败:\n" + r.stdoutText);
}

void warning_json_carries_a_structured_fix() {
  g_case = "warning_json_carries_a_structured_fix";
  const fs::path dir = fs::temp_directory_path() /
      ("thesis-cli-warn-" + std::to_string(thesis::currentProcessId()));
  std::error_code ec;
  fs::create_directories(dir, ec);
  const fs::path file = dir / "redundant.ths";
  const std::string source =
      "fn f(n: Int) -> Int\n  intent \"x\"\n  example f(1) => 2\n  let x: Int = n + 1\n  otherwise → x\n";
  {
    std::ofstream out(file, std::ios::binary);
    out << source;
  }
  Run r = run({"check", "--error-format=json", file.string()});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  if (!contains(r.stdoutText, "\"level\":\"warning\"")) report("缺少警告 JSON:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "\"message\":\"`x` 的类型标注"))
    report("警告消息不对:\n" + r.stdoutText);
  // 结构化修复：位置（行/列）+ 替换文本。
  if (!contains(r.stdoutText, "\"fix\":{\"line\":4,")) report("缺少结构化修复:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "\"replacement\":\" \"")) report("缺少替换文本:\n" + r.stdoutText);
  // 应用修复（删掉 `: Int`）之后 check 不再有这条警告。
  {
    std::ofstream out(file, std::ios::binary);
    out << "fn f(n: Int) -> Int\n  intent \"x\"\n  example f(1) => 2\n  let x = n + 1\n  otherwise → x\n";
  }
  Run done = run({"check", "--error-format=json", file.string()});
  if (done.code != 0) report("修复后退出码 " + std::to_string(done.code));
  if (contains(done.stdoutText, "\"level\":\"warning\""))
    report("修复后仍有警告:\n" + done.stdoutText);
  fs::remove_all(dir, ec);
}

void compile_errors_go_to_stderr_with_location_and_hint() {
  g_case = "compile_errors_go_to_stderr_with_location_and_hint";
  Run r = run({"test", "../examples/nope-missing-intent.ths"});
  // 文件不存在时也要是「干净的一行诊断」,不能是崩溃。
  if (r.code == 0) report("退出码应该是非 0");
  if (contains(r.stderrText, "panicked")) report("stderr 出现 panic:\n" + r.stderrText);
}

void emit_command_prints_ir_without_needing_llvm() {
  g_case = "emit_command_prints_ir_without_needing_llvm";
  Run r = run({"emit", "../examples/greet.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  // 用户函数仍internal，私有f__名字空间与公开C入口/只读类型provider隔离。
  if (!contains(r.stdoutText, "define internal ptr @f__greet")) report("stdout:\n" + r.stdoutText);
  // 入口是 `i32 @main(i32 argc, ptr argv)`（ROADMAP 2.2）；形参名由
  // `emitCFunctions` 自己 `setName`，所以这里可以钉全名。
  if (!contains(r.stdoutText, "define i32 @main(i32 %argc, ptr %argv)")) report("stdout:\n" + r.stdoutText);
  // 语言Text常量携带8字节0永久头和字节长度，不与raw CString池混用。
  // 6.5 起函数入口会先为函数栈登记 file/函数名两个 raw 常量，所以 Text 常量的
  // 编号不再是 0；编号不是语义，这里钉的是「这条 canonical 布局属于 `.text.` 池」。
  bool canonicalText = false;
  const size_t layoutAt = r.stdoutText.find("i32 0, i32 1, i64 7");
  if (layoutAt != std::string::npos) {
    const size_t lineStart = r.stdoutText.rfind('\n', layoutAt);
    const size_t begin = lineStart == std::string::npos ? 0 : lineStart + 1;
    const size_t lineEnd = r.stdoutText.find('\n', layoutAt);
    const std::string line = r.stdoutText.substr(begin, lineEnd - begin);
    canonicalText = line.rfind("@.text.", 0) == 0 &&
                    contains(line, "= private constant { i32, i32, i64, [8 x i8] }") &&
                    contains(line, "[8 x i8] c\"hello, \\00\"");
  }
  if (!canonicalText) report("stdout 缺少canonical永久Text布局:\n" + r.stdoutText);
}

void integers_beyond_32_bits_print_exactly() {
  g_case = "integers_beyond_32_bits_print_exactly";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }

  // `Int` 是 i64，但 MSVC 的 `long` 只有 32 位——格式串写成 `%ld` 时
  // `2147483648` 会打成 `-2147483648`。这条用例钉的正是「跨过 2^31 那一格」。
  namespace fs = std::filesystem;
  const fs::path dir =
      fs::temp_directory_path() / ("thesis-cli-i64-" + std::to_string(thesis::currentProcessId()));
  std::error_code ec;
  fs::create_directories(dir, ec);

  const fs::path runFile = dir / "show.ths";
  {
    std::ofstream out(runFile, std::ios::binary);
    out << "fn main(out: Console) -> Unit\n\n  intent \"打印一个超过 32 位的整数。\"\n"
        << "  otherwise → println(out, 2147483647 + 1)\n";
  }
  Run r = runWith(bin, {"run", runFile.string()});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  if (!contains(r.stdoutText, "2147483648")) report("stdout 没打对:\n" + r.stdoutText);

  // 驱动那一边用的是同一个格式串，期望值却是编译期算出来的文本，两边都得对。
  const fs::path testFile = dir / "spec.ths";
  {
    std::ofstream out(testFile, std::ios::binary);
    out << "fn double(x: Int) -> Int\n\n  intent \"两倍。\"\n"
        << "  example double(1073741824) => 2147483648\n\n  otherwise → x * 2\n";
  }
  Run t = runWith(bin, {"test", testFile.string()});
  if (t.code != 0) report("退出码 " + std::to_string(t.code) + ",stdout: " + t.stdoutText);
  if (!contains(t.stdoutText, "1 个例子通过")) report("test 输出:\n" + t.stdoutText);

  fs::remove_all(dir, ec);
}

void capability_fake_and_real_agree() {
  g_case = "capability_fake_and_real_agree";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  // 标准④（ROADMAP 2.1）：同一个 `count_lines`，example 里拿假 `Fs`、`run` 里拿真
  // 能力，两边行为一致。真的那一侧用一个真实的临时文件对照。
  namespace fs = std::filesystem;
  const fs::path dir =
      fs::temp_directory_path() / ("thesis-cli-cap-" + std::to_string(thesis::currentProcessId()));
  std::error_code ec;
  fs::create_directories(dir, ec);
  const fs::path dataFile = dir / "real.txt";
  {
    std::ofstream out(dataFile, std::ios::binary);
    out << "a\nb\nc\n";  // 3 行
  }

  const fs::path file = dir / "cap.ths";
  {
    std::ofstream out(file, std::ios::binary);
    // 例子里假文件的**内容**也写着 2 行；真的那个文件有 3 行。两边各自算对，
    // 就证明「真假之别只在那个机器字」。
    out << "fn count_lines(fs: Fs, path: Text) -> Result<Int, IoError>\n\n"
        << "  intent \"文件行数。\"\n"
        << "  example count_lines(fake_fs_file(fake_fs(), \"ceci.txt\", \"x\\ny\"), \"ceci.txt\") => Ok(2)\n\n"
        << "  otherwise → match fs_read(fs, path)\n"
        << "    Result.Err(e) → Err(e)\n"
        << "    Result.Ok(text) → Ok(len(text_lines(text)))\n\n"
        << "fn main(out: Console, fs: Fs) -> Unit\n\n"
        << "  intent \"读真文件。\"\n"
        << "  otherwise → match count_lines(fs, \"" << dataFile.generic_string() << "\")\n"
        << "    Result.Ok(n) → println(out, n)\n"
        << "    Result.Err(e) → println(out, \"err\")\n";
  }
  Run t = runWith(bin, {"test", file.string()});
  if (t.code != 0 || !contains(t.stdoutText, "1 个例子通过"))
    report("假 Fs 的 example 没过:\n" + t.stdoutText + t.stderrText);
  Run r = runWith(bin, {"run", file.string()});
  if (r.code != 0) report("run 退出码 " + std::to_string(r.code) + ":\n" + r.stderrText);
  if (!contains(r.stdoutText, "3")) report("run 应该读出真文件的 3 行:\n" + r.stdoutText);
  fs::remove_all(dir, ec);
}

void entry_point_arguments_and_exit_codes() {
  g_case = "entry_point_arguments_and_exit_codes";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  // ROADMAP 2.2 的验收程序就是设计稿 §1 那个形状：入口一次拿齐能力 + `args`，
  // 用 `Result<Unit, AppError>` 表达失败。这条用例钉的是**进程边界上的三个数**：
  // 成功 0、`Err` 1、陷阱 70（1.12 定的）。三者互不相同，才谈得上「给谁看」。
  namespace fs = std::filesystem;
  const fs::path dir =
      fs::temp_directory_path() / ("thesis-cli-entry-" + std::to_string(thesis::currentProcessId()));
  std::error_code ec;
  fs::create_directories(dir, ec);
  const fs::path dataFile = dir / "real.txt";
  {
    std::ofstream out(dataFile, std::ios::binary);
    out << "a\nb\nc\n";  // 3 行
  }
  // `run` 交给程序的是**用户给的**第一个位置参数，不含 argv[0]（设计稿 §3）：
  // 所以这里把真文件的绝对路径当程序参数传进去，而不是写死在源码里。
  const std::string realPath = dataFile.generic_string();
  const std::string missingPath = (dir / "missing.txt").generic_string();

  const fs::path file = dir / "entry.ths";
  {
    std::ofstream out(file, std::ios::binary);
    out << "enum AppError\n"
        << "  Usage\n"
        << "  Io(cause: IoError)\n\n"
        << "fn count_lines(fs: Fs, path: Text) -> Result<Int, IoError>\n"
        << "  intent \"返回文件的行数。\"\n"
        << "  otherwise → match fs_read(fs, path)\n"
        << "    Result.Err(e) → Err(e)\n"
        << "    Result.Ok(text) → Ok(len(text_lines(text)))\n\n"
        << "fn main(out: Console, fs: Fs, args: List<Text>) -> Result<Unit, AppError>\n"
        << "  intent \"打印参数里那个文件的行数。\"\n"
        << "  otherwise → match list_get(args, 0)\n"
        << "    Option.None → Err(AppError.Usage)\n"
        << "    Option.Some(path) → match count_lines(fs, path)\n"
        << "      Result.Err(e) → Err(AppError.Io(e))\n"
        << "      Result.Ok(n) → Ok(println(out, text_from_int(n)))\n";
  }

  // 标准②的前提：这个签名要过得了 `check`，不该在类型层就被挡下来。
  const Run checked = runWith(bin, {"check", file.string()});
  if (checked.code != 0)
    report("check 退出码 " + std::to_string(checked.code) + ":\n" + checked.stderrText);

  // 标准①：给存在的文件 → 打印行数，退出码 0。
  const Run ok = runWith(bin, {"run", file.string(), realPath});
  if (ok.code != 0)
    report("run <真文件> 退出码 " + std::to_string(ok.code) + ":\n" + ok.stderrText);
  if (!contains(ok.stdoutText, "3")) report("run 应该打印 3 行:\n" + ok.stdoutText);

  // 没给程序参数 → `AppError.Usage` 渲染进 stderr，退出码 1。
  // 这一格特别容易错成「参数当成能力递了 null」：那样 args 的长度是垃圾值，
  // 于是走不到 None 分支，退出码会是 0 或者崩掉。
  const Run usage = runWith(bin, {"run", file.string()});
  if (usage.code != 1)
    report("没给程序参数时退出码应为 1,实际 " + std::to_string(usage.code) + ":\n" +
           usage.stderrText);
  if (usage.code == 70) report("Err 不该走成运行时陷阱(70)");
  if (!contains(usage.stderrText, "AppError.Usage")) report("stderr 缺少 AppError.Usage:\n" + usage.stderrText);

  // 文件不存在 → `AppError.Io(IoError.NotFound("…"))`。
  // 这一条同时钉住「错误渲染是递归的」：外层枚举带内层枚举的负载，
  // 路径本身也带着引号印出来（`valuePrinterFor` 的 Text 用引号转义）。
  const Run missing = runWith(bin, {"run", file.string(), missingPath});
  if (missing.code != 1)
    report("缺文件时退出码应为 1,实际 " + std::to_string(missing.code) + ":\n" + missing.stderrText);
  if (missing.code == 70) report("Io 错误不该走成运行时陷阱(70)");
  if (!contains(missing.stderrText, "AppError.Io(IoError.NotFound("))
    report("stderr 缺少嵌套的 IoError 渲染:\n" + missing.stderrText);
  if (!contains(missing.stderrText, missingPath))
    report("stderr 里没有那个缺掉的路径 " + missingPath + ":\n" + missing.stderrText);

  // `--` 之后的参数不再经过选项解析（2.2 的待定缺口）：分隔符自己也不转发。
  const Run afterDash = runWith(bin, {"run", file.string(), "--", realPath});
  if (afterDash.code != 0)
    report("`--` 之后的程序参数退出码 " + std::to_string(afterDash.code) + ":\n" + afterDash.stderrText);
  if (!contains(afterDash.stdoutText, "3")) report("`--` 之后的参数应该照常转发:\n" + afterDash.stdoutText);
  const Run dashedArg = runWith(bin, {"run", file.string(), "--", "--weird"});
  if (dashedArg.code != 1)
    report("`--` 之后的 `--weird` 应该作为程序参数，退出码 " + std::to_string(dashedArg.code) + ":\n" + dashedArg.stderrText);
  if (!contains(dashedArg.stderrText, "IoError.NotFound(\"--weird\")"))
    report("`--weird` 没有被当成程序参数:\n" + dashedArg.stderrText);

  // 标准③：陷阱和 `Err` 是两回事。除以零走 1.12 的 70，不走 1。
  // 除数来自形参（`trap.cpp` 用的就是这个形状）：写成常量 `1 / 0` 会被常量
  // 折叠吃掉，测到的就不是运行期陷阱了。
  const fs::path trapFile = dir / "trap.ths";
  {
    std::ofstream out(trapFile, std::ios::binary);
    out << "fn boom(x: Int) -> Int\n"
        << "  intent \"除以零。\"\n"
        << "  otherwise → x / 0\n\n"
        << "fn main(out: Console) -> Unit\n"
        << "  intent \"应当陷阱,不是 Err。\"\n"
        << "  otherwise → println(out, text_from_int(boom(1)))\n";
  }
  const Run trap = runWith(bin, {"run", trapFile.string()});
  if (trap.code != 70)
    report("除以零的退出码应为 70,实际 " + std::to_string(trap.code) + ":\n" + trap.stderrText);
  if (trap.code == usage.code)
    report("陷阱的退出码和 Err 的一样,两个数分不开:" + std::to_string(trap.code));

  fs::remove_all(dir, ec);
}

/// 标准②（ROADMAP 2.3）：**同一批用例对假 `Fs` 和真文件系统各跑一遍，结果相同**。
///
/// 这不是「两次输出差不多」这种弱断言：程序用的是**同一个函数**，只是能力
/// 形参收到的东西不同（假句柄 vs `null`）。所以两边必须逐字相同。
void files_agree_on_fake_and_real() {
  g_case = "files_agree_on_fake_and_real";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  namespace fs = std::filesystem;
  const fs::path dir =
      fs::temp_directory_path() / ("thesis-cli-files-" + std::to_string(thesis::currentProcessId()));
  std::error_code ec;
  fs::create_directories(dir, ec);

  // 程序把整条链路跑一遍：写 → 读回 → 追加 → 读回。
  // 假 `Fs` 那一路走 `thesis test`：`example` 的能力实参就是 `fake_fs()`。
  // （`thesis run` 的 `main` 拿到的是**真**能力、拿不到假句柄。原来这里跑
  // `run` 并把目录传空串，实际是往**文件系统根目录**写，能不能成全看运行账号
  // 的权限：Windows 上以管理员跑才碰巧通过，Linux 上必然失败。改成 example
  // 之后，假 Fs 才真的是假 Fs，而且两个平台行为一致。）
  const fs::path file = dir / "probe.ths";
  {
    std::ofstream out(file, std::ios::binary);
    out << "fn probe(fs: Fs, dir: Text) -> List<Text>\n\n"
        << "  intent \"跑一遍文件 API。\"\n"
        << "  example probe(fake_fs(), \"\") => [\"abcd\", \"1\"]\n"
        << "  otherwise → match fs_write(fs, dir + \"/w.txt\", \"ab\")\n"
        << "    Result.Err(e) → [\"write-failed\"]\n"
        << "    Result.Ok(_) → match fs_append(fs, dir + \"/w.txt\", \"cd\")\n"
        << "      Result.Err(e) → [\"append-failed\"]\n"
        << "      Result.Ok(_) → match fs_read(fs, dir + \"/w.txt\")\n"
        << "        Result.Err(e) → [\"read-failed\"]\n"
        << "        Result.Ok(t) → [t, text_from_int(len(text_lines(t)))]\n";
  }

  // 假 `Fs`：**同一段 `probe`**，只是能力实参是 `fake_fs()`。
  // 这是标准② 的要害：比的不是「两段差不多的程序」，而是同一个函数。
  const Run fake = runWith(bin, {"test", file.string()});
  if (fake.code != 0) report("假 Fs 的 test 失败:\n" + fake.stderrText);

  // 真文件系统：同一段程序、同一个 `probe`，只是能力实参换成真的。
  const fs::path realFile = dir / "real.ths";
  {
    std::ofstream out(realFile, std::ios::binary);
    out << "fn probe(fs: Fs, dir: Text) -> List<Text>\n\n"
        << "  intent \"跑一遍文件 API。\"\n"
        << "  otherwise → match fs_write(fs, dir + \"/w.txt\", \"ab\")\n"
        << "    Result.Err(e) → [\"write-failed\"]\n"
        << "    Result.Ok(_) → match fs_append(fs, dir + \"/w.txt\", \"cd\")\n"
        << "      Result.Err(e) → [\"append-failed\"]\n"
        << "      Result.Ok(_) → match fs_read(fs, dir + \"/w.txt\")\n"
        << "        Result.Err(e) → [\"read-failed\"]\n"
        << "        Result.Ok(t) → [t, text_from_int(len(text_lines(t)))]\n\n"
        << "fn main(out: Console, fs: Fs) -> Unit\n\n"
        << "  intent \"打印结果。\"\n"
        << "  let lines = probe(fs, \"" << dir.generic_string() << "\")\n"
        << "  for line in lines\n"
        << "    println(out, line)\n"
        << "  otherwise → println(out, \"done\")\n";
  }
  const Run real = runWith(bin, {"run", realFile.string()});
  if (real.code != 0) report("真 Fs 的 run 失败:\n" + real.stderrText);

  // 两边必须给出同一个结果：写 "ab" + 追加 "cd" = "abcd"，一行。
  if (!contains(fake.stdoutText, "abcd"))
    report("假 Fs 的写+追加结果应该是 abcd:\n" + fake.stdoutText);
  if (!contains(real.stdoutText, "abcd"))
    report("真 Fs 的写+追加结果应该是 abcd:\n" + real.stdoutText);
  fs::remove_all(dir, ec);
}

void unknown_command_fails() {
  g_case = "unknown_command_fails";
  Run r = run({"frobnicate", "x"});
  if (r.code != 1) report("退出码 " + std::to_string(r.code));
  if (!contains(r.stderrText, "未知命令 frobnicate")) report("stderr:\n" + r.stderrText);
}

void help_and_empty_invocation_succeed() {
  g_case = "help_and_empty_invocation_succeed";
  if (run({"--help"}).code != 0) report("--help 的退出码不是 0");
  Run empty = run({});
  if (empty.code != 0) report("空参数的退出码不是 0");
  if (!contains(empty.stdoutText, "用法: thesis")) report("stdout:\n" + empty.stdoutText);
}

/// 2.8：`thesis new` 生成的包必须**立刻**能跑能测 —— 否则脚手架只是把
/// 空目录换成了两个看不懂的文件。三种边界一起钉：正常生成、同名拒绝、
/// 非法包名回滚（不留半成品目录）。
void new_command_scaffolds_a_runnable_package() {
  g_case = "new_command_scaffolds_a_runnable_package";
  const fs::path dir = fs::temp_directory_path() /
      ("thesis-cli-new-" + std::to_string(thesis::currentProcessId()));
  std::error_code ec;
  fs::remove_all(dir, ec);

  Run made = run({"new", dir.string()});
  if (made.code != 0) report("生成失败: " + made.stderrText);
  if (!fs::is_regular_file(dir / "thesis.toml", ec)) report("没有 thesis.toml");
  if (!fs::is_regular_file(dir / "src" / "main.ths", ec)) report("没有 src/main.ths");

  // 生成出来的包直接就是「例子即规格」的样子：test 过、run 有输出。
  Run tested = run({"test", (dir / "src" / "main.ths").string()});
  if (tested.code != 0) report("生成的例子跑不过:\n" + tested.stdoutText + tested.stderrText);
  Run ran = run({"run", (dir / "src" / "main.ths").string()});
  if (ran.code != 0) report("生成的程序跑不起来:\n" + ran.stderrText);
  if (ran.stdoutText.find("hello, thesis") == std::string::npos)
    report("程序输出不对:\n" + ran.stdoutText);

  // 第二次生成必须拒绝，而且**不能**动已有的文件。
  Run again = run({"new", dir.string()});
  if (again.code == 0) report("已有包时 new 仍然成功");
  if (!fs::is_regular_file(dir / "thesis.toml", ec)) report("拒绝之后把已有包删了");

  // 非法包名：目录名带空格 → parseManifest 拒绝 → new 把自己建的全删掉。
  const fs::path bad = dir.parent_path() / (dir.filename().string() + " bad");
  fs::remove_all(bad, ec);
  Run rejected = run({"new", bad.string()});
  if (rejected.code == 0) report("非法包名被接受了");
  if (fs::exists(bad, ec)) report("非法包名失败后留下了目录: " + bad.string());

  fs::remove_all(dir, ec);
  fs::remove_all(bad, ec);
}

/// 2.8：安装器和升级脚本要能用机器可读的方式问「这是哪个版本」。
/// 三种写法是同一个答案：`--version`、`-V`、`version`。
void version_command_reports_the_build() {
  g_case = "version_command_reports_the_build";
  for (const char *form : {"--version", "-V", "version"}) {
    Run r = run({form});
    if (r.code != 0) report(std::string(form) + " 的退出码是 " + std::to_string(r.code));
    if (r.stdoutText.rfind("thesis ", 0) != 0)
      report(std::string(form) + " 的 stdout 不是 `thesis <版本>`:\n" + r.stdoutText);
    if (r.stdoutText.find('\n') != r.stdoutText.size() - 1)
      report(std::string(form) + " 输出了不止一行:\n" + r.stdoutText);
    if (r.stderrText.find("未知选项") != std::string::npos)
      report(std::string(form) + " 被当成未知选项:\n" + r.stderrText);
  }
}

/// 命名实参（1.0 之后）：名字对不上、重复、跳过中间参数都要有清楚的话。
void named_arguments_are_checked() {
  g_case = "named_arguments_are_checked";
  const fs::path dir = fs::temp_directory_path() /
      ("thesis-cli-named-" + std::to_string(thesis::currentProcessId()));
  std::error_code ec;
  fs::create_directories(dir, ec);
  const std::string head =
      "fn box(w: Int, h: Int) -> Int\n  intent \"fixture\"\n  example box(1, 2) => 2\n"
      "  otherwise → w * h\n\n";
  const auto expectFailure = [&](const std::string &body, const char *needle) {
    const fs::path file = dir / "main.ths";
    { std::ofstream out(file, std::ios::binary); out << head + body; }
    const Run r = run({"check", "--error-format=short", file.string()});
    if (r.code == 0 || !contains(r.stderrText, needle))
      report(std::string("命名实参诊断 ") + needle + ": " + r.stderrText);
  };
  expectFailure("fn a() -> Int\n  intent \"x\"\n  otherwise → box(depth: 1)\n",
                "没有名为 depth 的参数");
  expectFailure("fn a() -> Int\n  intent \"x\"\n  otherwise → box(1, w: 2)\n",
                "给了两次");
  expectFailure("fn a() -> Int\n  intent \"x\"\n  otherwise → box(h: 2)\n",
                "漏了 box 的参数 w");
  // 位置实参不能跟在命名实参后面：这条由语法层拒绝。
  expectFailure("fn a() -> Int\n  intent \"x\"\n  otherwise → box(w: 1, 2)\n",
                "位置实参不能跟在命名实参后面");
  // 正常写法必须通过。
  const fs::path ok = dir / "ok.ths";
  { std::ofstream out(ok, std::ios::binary);
    out << head << "fn a() -> Int\n  intent \"x\"\n  example a() => 2\n"
                    "  otherwise → box(h: 2, w: 1)\n"; }
  const Run passed = run({"check", ok.string()});
  if (passed.code != 0) report("合法命名实参被拒: " + passed.stderrText);
  fs::remove_all(dir, ec);
}

void ast_command_emits_json() {
  g_case = "ast_command_emits_json";
  Run r = run({"ast", "../examples/greet.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code));
  if (r.stdoutText.rfind("{\n  \"kind\": \"program\",", 0) != 0) report("stdout 开头不对:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "\"name\": \"greet\"")) report("stdout:\n" + r.stdoutText);
}

void tokens_command_lists_indent_widths() {
  g_case = "tokens_command_lists_indent_widths";
  Run r = run({"tokens", "../examples/greet.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code));
  if (!contains(r.stdoutText, "INDENT   2  @3:3")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "NEWLINE")) report("stdout:\n" + r.stdoutText);
}

void codes_command_lists_the_table() {
  g_case = "codes_command_lists_the_table";
  Run r = run({"codes"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code));
  // 第一个码和最后一行(条数 + 下一步)都要在,不然这张表等于没打印完。
  if (!contains(r.stdoutText, "T0101")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "条诊断码")) report("stdout 结尾不对:\n" + r.stdoutText);
  // 列表只有标题;说明正文是 explain 的事,别把两百行倒进终端。
  if (contains(r.stdoutText, "改法：")) report("列表里不该有说明正文:\n" + r.stdoutText);
}

void explain_command_prints_one_code() {
  g_case = "explain_command_prints_one_code";
  Run r = run({"explain", "T0101"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code));
  if (!contains(r.stdoutText, "T0101")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "制表符")) report("stdout:\n" + r.stdoutText);

  Run bad = run({"explain", "T9999"});
  if (bad.code != 1) report("不存在的码退出码 " + std::to_string(bad.code));
  if (!contains(bad.stderrText, "没有 T9999 这个诊断码")) report("stderr:\n" + bad.stderrText);
}

/// 三种渲染是同一条诊断:人读的那一份不变,机器读的那两份各自多一个字段。
void error_format_selects_the_renderer() {
  g_case = "error_format_selects_the_renderer";
  const std::string file = "fixtures/err-tab-indent.ths";

  Run human = run({"check", file});
  if (human.code != 1) report("退出码 " + std::to_string(human.code));
  if (!contains(human.stderrText, "不能用制表符缩进")) report("stderr:\n" + human.stderrText);
  if (contains(human.stderrText, "T0101")) report("human 里不该出现码:\n" + human.stderrText);

  // `short` 是 Windows SDK / MSVC 里的宏(short int),不加括号会被展开成类型名。
  Run shortFmt = run({"check", "--error-format=short", file});
  if (shortFmt.stderrText != "fixtures/err-tab-indent.ths:4:1: error[T0101]: 不能用制表符缩进\n")
    report("short stderr:\n" + shortFmt.stderrText);

  Run json = run({"check", "--error-format=json", file});
  if (!contains(json.stderrText, "\"level\":\"error\"")) report("stderr:\n" + json.stderrText);
  if (!contains(json.stderrText, "\"code\":\"T0101\"")) report("stderr:\n" + json.stderrText);
  if (!contains(json.stderrText, "\"line\":4")) report("stderr:\n" + json.stderrText);
  // rendered 必须就是 human 那一份,否则工具和终端会讲两个故事。
  if (!contains(json.stderrText, "\"rendered\":\"fixtures/err-tab-indent.ths:4:1:"))
    report("rendered 字段不对:\n" + json.stderrText);

  Run bogus = run({"check", "--error-format=yaml", file});
  if (bogus.code != 1) report("非法格式参数的退出码 " + std::to_string(bogus.code));
  if (!contains(bogus.stderrText, "--error-format 只认 human / short / json"))
    report("stderr:\n" + bogus.stderrText);

  Run unknown = run({"check", "--nope", file});
  if (unknown.code != 1) report("未知选项的退出码 " + std::to_string(unknown.code));
  if (!contains(unknown.stderrText, "未知选项 --nope")) report("stderr:\n" + unknown.stderrText);
}

void package_manifest_resolves_local_graph() {
  g_case = "package_manifest_resolves_local_graph";
  Run r = run({"emit", "fixtures/packages/app"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  // 入口的返回类型现在由 ROADMAP 2.2 管：`Unit` 发成 `void`，形参是能力
  // （这里是一个 `Console`，所以是 `ptr %out`）。
  if (!contains(r.stdoutText, "define internal void @thesis_main(ptr"))
    report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "define internal i64 @f__shared_value")) report("缺少传递依赖:\n" + r.stdoutText);

  Run cycle = run({"emit", "fixtures/packages/cycle-a"});
  if (cycle.code == 0 || !contains(cycle.stderrText, "包依赖循环")) report("循环依赖未诊断:\n" + cycle.stderrText);
  Run escape = run({"emit", "fixtures/packages/escape"});
  if (escape.code == 0 || !contains(escape.stderrText, "包入口越界")) report("路径越界未诊断:\n" + escape.stderrText);
}

}  // namespace

void package_and_import_boundaries_are_enforced() {
  g_case = "package_and_import_boundaries_are_enforced";
  const fs::path dir = fs::temp_directory_path() /
      ("thesis-cli-boundaries-" + std::to_string(std::random_device{}()));
  if (!fs::create_directory(dir)) { report("cannot create isolated fixture directory"); return; }
  const auto put = [&](const fs::path &file, const std::string &text) {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out << text;
    if (!out.good()) report("cannot write fixture: " + file.string());
  };
  const auto rejects = [&](const fs::path &target, const std::string &reason) {
    const Run r = run({"check", target.string()});
    if (r.code == 0 || !contains(r.stderrText, reason)) report(reason + ": " + r.stderrText);
  };
  const fs::path app = dir / "workspace/app";
  const fs::path outside = dir / "outside";
  const std::string source = "fn value() -> Int\n  intent \"fixture\"\n  otherwise → 1\n";
  put(app / "src/main.ths", source);
  put(outside / "src/main.ths", source);
  put(outside / "thesis.toml", "[package]\nname = \"outside\"\n");
  const fs::path manifest = app / "thesis.toml";
  const std::string base = "[package]\nname = \"app\"\n";
  put(manifest, base + "entry = \"../app/src/main.ths\"\nentry = \"src/main.ths\"\n");
  rejects(app, "重复");
  put(manifest, "[unknown]\n");
  rejects(app, "不支持");
  put(manifest, base + "[dependencies]\noutside = \"../../outside\"\n");
  rejects(app, "依赖越界");
  put(manifest, base + "[dependencies]\noutside = \"" + outside.generic_string() + "\"\n");
  rejects(app, "相对路径");
  put(manifest, base + "entry = \"../../outside/src/main.ths\"\n");
  rejects(app, "入口越界");
  put(manifest, base + "entry = \"src/main.ths\"junk\n");
  rejects(app, "双引号");
  put(manifest, base);
  const Run checked = run({"check", app.string()});
  if (checked.code != 0) report("valid package check: " + checked.stderrText);
  // 向上导入（1.0 之后）：包**内部**的 `src/main.ths` 引用 `../lib/util` 合法；
  // 跨出包根才越界。工作区根是包根，不是导入文件所在目录。
  put(app / "lib/util.ths",
      "pub fn twice(n: Int) -> Int\n  intent \"fixture\"\n  example twice(1) => 2\n  otherwise → n * 2\n");
  put(app / "src/main.ths",
      "import ../lib/util\n\nfn value() -> Int\n  intent \"fixture\"\n  example value() => 2\n  otherwise → twice(1)\n");
  const Run upward = run({"check", app.string()});
  if (upward.code != 0) report("包内向上导入应该通过: " + upward.stderrText);
  put(app / "src/main.ths", "import ../../outside/src/main\n\n" + source);
  const Run escaped = run({"check", app.string()});
  if (escaped.code == 0 || !contains(escaped.stderrText, "越界"))
    report("跨出包根的导入应该报越界: " + escaped.stderrText);
  put(app / "src/main.ths", source);
  const Run emitted = run({"emit", manifest.string()});
  if (emitted.code != 0) report("manifest emit: " + emitted.stderrText);
  std::string bin;
  if (llvmBin(bin)) {
    const Run built = run({"build", app.string()});
    if (built.code != 0) report("package build: " + built.stderrText);
    // ROADMAP 6.6：`--static` 只改链接参数，产物必须仍然产出并照常可执行。
#ifdef __APPLE__
    // macOS has no static libSystem; the documented answer is a clear refusal.
    const Run staticBuilt = run({"build", "--static", app.string()});
    if (staticBuilt.code == 0 || !contains(staticBuilt.stderrText, "macOS"))
      report("package build --static: " + staticBuilt.stdoutText + staticBuilt.stderrText);
#else
    const Run staticBuilt = run({"build", "--static", app.string()});
    if (staticBuilt.code != 0 || !contains(staticBuilt.stdoutText, "静态 CRT"))
      report("package build --static: " + staticBuilt.stdoutText + staticBuilt.stderrText);
#endif
  }
  put(app / "src/main.ths", "import lib\n" + source);
  put(app / "src/lib.ths", source);
  rejects(app, "导入的名字");
  std::error_code linkError;
  fs::create_directory_symlink(outside, app / "linked", linkError);
#ifdef _WIN32
  if (linkError) {
    fs::path junctionPath = app / "linked", junctionTarget = outside;
    junctionPath.make_preferred();
    junctionTarget.make_preferred();
    const ProcResult junction = captureProcess("cmd.exe", {"/c", "mklink", "/J",
        junctionPath.string(), junctionTarget.string()});
    if (junction.code == 0) linkError.clear();
    else std::printf("  junction fixture failed (%d): %s%s\n", junction.code,
                     junction.stdoutText.c_str(), junction.stderrText.c_str());
  }
#endif
  if (!linkError) {
    put(manifest, base + "[dependencies]\noutside = \"linked\"\n");
    rejects(app, "依赖越界");
    put(manifest, base + "entry = \"linked/src/main.ths\"\n");
    rejects(app, "入口越界");
    put(manifest, base);
    put(app / "src/main.ths", "import escape/src/main\n" + source);
    fs::rename(app / "linked", app / "src/escape");
    rejects(app, "导入路径越界");
    fs::remove(outside / "thesis.toml");
    const Run scanLink = run({"check", (app / "src/escape").string()});
    if (scanLink.code == 0) report("directory scan accepted a reparse point");
    fs::remove(app / "src/escape");
  } else std::printf("  symlink cases unavailable: %s\n", linkError.message().c_str());
  put(manifest, base);
  put(app / "src/main.ths", "import lib as unused\n" + source);
  put(app / "src/lib.ths", "fn helper() -> Int\n  intent \"helper\"\n  otherwise → 2\n");
  const Run aliased = run({"check", app.string()});
  if (aliased.code != 0) report("valid alias: " + aliased.stderrText);
  const fs::path scan = dir / "scan";
  fs::path deepest = scan;
  for (int i = 0; i < 65; ++i) deepest /= "d";
  put(deepest / "main.ths", source);
  rejects(scan, "目录扫描超过限制");
  for (int i = 0; i < 66; ++i)
    put(app / "src" / ("deep" + std::to_string(i) + ".ths"),
        i == 65 ? source : "import deep" + std::to_string(i + 1) + "\n");
  rejects(app / "src/deep0.ths", "导入超过限制");
  std::string wide;
  for (int i = 0; i < 257; ++i) {
    const std::string name = "wide" + std::to_string(i);
    wide += "import " + name + "\n";
    put(app / "src" / (name + ".ths"), "# empty module\n");
  }
  put(app / "src/main.ths", wide);
  rejects(app, "导入超过限制");
  for (int i = 0; i < 66; ++i) {
    const fs::path package = dir / "workspace" / ("dep" + std::to_string(i));
    put(package / "src/main.ths", source);
    put(package / "thesis.toml", base + (i == 65 ? "" :
        "[dependencies]\nnext = \"../dep" + std::to_string(i + 1) + "\"\n"));
  }
  rejects(dir / "workspace/dep0", "包依赖超过限制");
  const Run host = run({"--jit-host"});
  if (host.code == 0 || !contains(host.stderrText, "JIT host disabled")) report("unsafe JIT host is reachable");
  std::error_code ec;
  fs::remove_all(dir, ec);
  if (ec) report("fixture cleanup: " + ec.message());
}

void concurrent_native_builds_keep_separate_artifacts() {
  g_case = "concurrent_native_builds_keep_separate_artifacts";
  std::string bin;
  if (!llvmBin(bin)) return;
  auto first = std::async(std::launch::async, [] { return run({"run", "fixtures/ok-main.ths"}); });
  auto second = std::async(std::launch::async, [] { return run({"run", "fixtures/ok-main.ths"}); });
  for (const Run &r : {first.get(), second.get()}) {
    if (r.code != 0 || !contains(r.stdoutText, "hello, from fixture"))
      report("concurrent run failed: " + r.stderrText + r.stdoutText);
  }
}


/// 一行 JSON 的**顶层键**（按出现顺序）。值可能是字符串、数字、null 或嵌套对象，
/// 所以要跟踪引号与花括号深度；只收深度 0 上的键。
std::vector<std::string> topLevelKeys(const std::string &line) {
  std::vector<std::string> keys;
  int depth = 0;
  bool inString = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (inString) {
      if (c == '\\') { ++i; continue; }
      if (c == '"') inString = false;
      continue;
    }
    if (c == '"') {
      const size_t close = line.find('"', i + 1);
      if (depth == 1 && close != std::string::npos && close + 1 < line.size() &&
          line[close + 1] == ':')
        keys.push_back(line.substr(i + 1, close - i - 1));
      i = close == std::string::npos ? line.size() : close;
      continue;
    }
    if (c == '{' || c == '[') ++depth;
    else if (c == '}' || c == ']') --depth;
  }
  return keys;
}

/// ROADMAP 3.1：机器接口的形状。钉住两件事 ——
///   ① 每一行的顶层键就是 schema 文件里列的那些，不多不少（schema 与代码不许漂移）；
///   ② `kind` / `schema_version` 的值是约定的常量。
/// 不做通用 JSON Schema 校验（仓库里没有 schema 校验器，引一个依赖不值得）；
/// 这条门盯的是「形状」，语义由各条码自己的夹具盯。
void machineApiShape() {
  g_case = "machine_api_shape";
  // `--format=json` 与 `--error-format=json` 必须是同一个东西。
  const Run shortForm = run({"check", "--format=json", "fixtures/err-branch-type-mismatch.ths"});
  const Run longForm = run({"check", "--error-format=json", "fixtures/err-branch-type-mismatch.ths"});
  // 诊断走 stderr（stdout 留给程序自己的输出），所以这里比对的是 stderr。
  if (shortForm.stderrText != longForm.stderrText) report("--format=json differs from --error-format=json");
  if (shortForm.stderrText.empty()) { report("--format=json wrote nothing"); return; }

  const std::string schemaPath = "../docs/schema/diagnostics.schema.json";
  std::ifstream schemaIn(schemaPath);
  if (!schemaIn) { report("missing schema " + schemaPath); return; }
  const std::string schema((std::istreambuf_iterator<char>(schemaIn)), std::istreambuf_iterator<char>());

  size_t lines = 0;
  size_t at = 0;
  while (at <= shortForm.stderrText.size()) {
    const size_t nl = shortForm.stderrText.find('\n', at);
    const std::string line = shortForm.stderrText.substr(
        at, nl == std::string::npos ? std::string::npos : nl - at);
    at = nl == std::string::npos ? shortForm.stderrText.size() + 1 : nl + 1;
    if (line.empty()) continue;
    ++lines;
    const auto keys = topLevelKeys(line);
    for (const std::string &key : keys)
      if (!contains(schema, "\"" + key + "\":")) report("schema does not document key: " + key);
    for (const char *required : {"level", "code", "message", "file", "line", "col", "hint",
                                 "intent", "rendered", "schema_version", "kind"})
      if (!contains(line, std::string("\"") + required + "\":"))
        report(std::string("diagnostic line is missing ") + required);
    if (!contains(line, "\"kind\":\"diagnostic\"")) report("kind is not diagnostic");
    if (!contains(line, "\"schema_version\":1")) report("schema_version is not 1");
  }
  if (lines == 0) report("no diagnostic lines were produced");
}


/// ROADMAP 3.1 的后半：`test --format=json` 逐例输出。
/// 钉住四件事：① 每个 `kind` 值都在 examples schema 里有定义；② 例子行必填键齐全；
/// ③ summary 的 passed+failed 等于 total，且与例子行的条数一致；
/// ④ 失败的例子 `status` 是 `fail` 而不是缺行。
void machineExampleApi() {
  g_case = "machine_example_api";
  const std::string schemaPath = "../docs/schema/examples.schema.json";
  std::ifstream schemaIn(schemaPath);
  if (!schemaIn) { report("missing schema " + schemaPath); return; }
  const std::string schema((std::istreambuf_iterator<char>(schemaIn)), std::istreambuf_iterator<char>());

  const Run ok = run({"test", "--format=json", "fixtures/ok-main.ths"});
  if (ok.code != 0) report("test --format=json failed on a passing fixture: " + ok.stderrText);
  size_t exampleLines = 0, summaryLines = 0;
  int64_t total = -1, passed = -1, failed = -1;
  size_t at = 0;
  while (at < ok.stdoutText.size()) {
    const size_t nl = ok.stdoutText.find('\n', at);
    const std::string line = ok.stdoutText.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
    at = nl == std::string::npos ? ok.stdoutText.size() : nl + 1;
    if (line.empty()) continue;
    for (const char *kind : {"\"kind\":\"example\"", "\"kind\":\"output\"", "\"kind\":\"summary\""})
      if (contains(line, kind) && !contains(schema, std::string("\"const\": \"") +
            std::string(kind).substr(8, std::string(kind).size() - 9) + "\""))
        report(std::string("examples schema does not define kind ") + kind);
    if (contains(line, "\"kind\":\"example\"")) {
      ++exampleLines;
      for (const char *key : {"schema_version", "file", "fn", "call", "status", "expected", "actual", "intent"})
        if (!contains(line, std::string("\"") + key + "\":"))
          report(std::string("example line is missing ") + key);
    }
    if (contains(line, "\"kind\":\"summary\"")) {
      ++summaryLines;
      const auto number = [&](const char *key) -> int64_t {
        const std::string needle = std::string("\"") + key + "\":";
        const size_t found = line.find(needle);
        if (found == std::string::npos) return -1;
        return std::strtoll(line.c_str() + found + needle.size(), nullptr, 10);
      };
      total = number("total");
      passed = number("passed");
      failed = number("failed");
    }
  }
  if (summaryLines != 1) report("expected exactly one summary line, saw " + std::to_string(summaryLines));
  if (total < 0 || passed < 0 || failed < 0) { report("summary is missing counts"); return; }
  if (passed + failed != total) report("summary counts do not add up");
  if (static_cast<size_t>(total) != exampleLines) report("summary total does not match example lines");

  // 失败路径：编译不过的文件也要给出 fail 行，而不是静默少一行。
  const Run bad = run({"test", "--format=json", "fixtures/err-branch-type-mismatch.ths"});
  if (bad.code == 0) report("test --format=json exited 0 on a failing fixture");
  if (!contains(bad.stdoutText, "\"failed\":1")) report("failing fixture has no failed summary");
}

int main(int argc, char **argv) {
  if (argc < 2) {
    std::printf("用法: cli_tests <thesis 可执行文件路径>\n");
    return 2;
  }
  g_exe = argv[1];

  test_command_runs_every_example();
  machineApiShape();
  machineExampleApi();
  options_and_results_run_end_to_end();
  phase0_audit_regressions();
  structural_equality_acceptance();
  record_projection_acceptance();
  recursive_type_acceptance();
  float_acceptance();
  option_api_acceptance();
  large_list_equality_is_stack_safe();
  results_carry_any_payload();
  local_bindings_run_end_to_end();
  closures_run_end_to_end();
  assignments_run_end_to_end();
  consts_run_end_to_end();
  loops_run_end_to_end();
  run_command_executes_main();
  integers_beyond_32_bits_print_exactly();
  capability_fake_and_real_agree();
  entry_point_arguments_and_exit_codes();
  files_agree_on_fake_and_real();
  check_command_reports_warnings_without_failing();
  warning_json_carries_a_structured_fix();
  compile_errors_go_to_stderr_with_location_and_hint();
  emit_command_prints_ir_without_needing_llvm();
  unknown_command_fails();
  help_and_empty_invocation_succeed();
  version_command_reports_the_build();
  new_command_scaffolds_a_runnable_package();
  named_arguments_are_checked();
  ast_command_emits_json();
  tokens_command_lists_indent_widths();
  codes_command_lists_the_table();
  explain_command_prints_one_code();
  error_format_selects_the_renderer();
  package_manifest_resolves_local_graph();
  package_and_import_boundaries_are_enforced();
  concurrent_native_builds_keep_separate_artifacts();

  if (g_failures == 0) {
    std::printf("命令行集成测试通过\n");
    return 0;
  }
  std::printf("%d 处失败\n", g_failures);
  return 1;
}
