#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "thesis/error.h"
#include "thesis/examples.h"
#include "thesis/toolchain.h"
#include "../runtime/test_report.h"

namespace fs = std::filesystem;
namespace {
int failures = 0;
std::string compiler;
std::string self;
void require(bool ok, const std::string &message) {
  if (!ok) { ++failures; std::fprintf(stderr, "FAIL %s\n", message.c_str()); }
}
std::string normalize(std::string text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
    out += text[i];
  }
  return out;
}
bool contains(const std::string &text, const std::string &part) {
  return text.find(part) != std::string::npos;
}
thesis::ProcResult run(const std::vector<std::string> &arguments) {
  auto result = thesis::captureProcess(compiler, arguments);
  result.stdoutText = normalize(result.stdoutText);
  result.stderrText = normalize(result.stderrText);
  return result;
}
struct Temp {
  fs::path path;
  Temp() {
    for (int attempt = 0; attempt < 32; ++attempt) {
      path = fs::temp_directory_path() / ("thesis-typed-examples-" + std::to_string(std::random_device{}()));
      if (fs::create_directory(path)) return;
    }
    throw std::runtime_error("cannot create typed example test directory");
  }
  ~Temp() {
    // Remove only the exact directory that this object successfully created.
    if (path.parent_path() != fs::temp_directory_path() ||
        path.filename().string().rfind("thesis-typed-examples-", 0) != 0) return;
    std::error_code error;
    fs::remove_all(path, error);
  }
  fs::path write(const std::string &name, const std::string &text) const {
    const auto file = path / name;
    std::ofstream output(file, std::ios::binary);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!output) throw std::runtime_error("cannot write typed example fixture");
    return file;
  }
};

void protocol_checks() {
  {
    // The typed status is authoritative even when both display strings are identical.
    std::istringstream input("THESIS-EXAMPLES 1 1\nR 0 0 1 1\nxx\nEND 1\n");
    const auto result = thesis::readExampleReport(input, 1);
    require(result.size() == 1 && !result[0].passed && result[0].actual == "x" &&
            result[0].expected == "x", "display equality must not override typed status");
  }
  {
    const std::string expected("a\0b", 3), actual("x\n\t", 3);
    std::istringstream input("THESIS-EXAMPLES 1 1\nR 0 1 3 3\n" + expected + actual + "\nEND 1\n");
    const auto result = thesis::readExampleReport(input, 1);
    require(result[0].passed && result[0].expected == expected && result[0].actual == actual,
            "length framing preserves NUL, newline and tab bytes");
  }
  {
    std::istringstream input("THESIS-EXAMPLES 1 0\nEND 0\n");
    require(thesis::readExampleReport(input, 0).empty(), "zero-example report");
  }
  {
    std::istringstream input("THESIS-EXAMPLES 2 2\nR 0 0 1 1\nxx\nL 0 2 2 24 24\nR 1 1 1 1\nyy\nL 1 2 3 24 40\nEND 2\n");
    const auto result = thesis::readExampleReport(input, 2, true);
    require(!result[0].passed && result[0].leakChecked && result[0].memoryBalanced(),
            "typed failure and balanced memory are independent");
    require(result[1].passed && !result[1].memoryBalanced() && result[1].objectsAfter == 3 &&
            result[1].bytesAfter == 40, "typed success cannot hide a leak");
  }
  for (const auto &stats : {"L 0 1 2 24 24", "L 0 1 1 24 32"}) {
    std::istringstream input(std::string("THESIS-EXAMPLES 2 1\nR 0 1 0 0\n\n") + stats + "\nEND 1\n");
    const auto result = thesis::readExampleReport(input, 1, true);
    require(result[0].passed && !result[0].memoryBalanced(),
            "objects-only and bytes-only mismatches are both rejected");
  }
  const std::vector<std::string> invalidLeak = {
      "THESIS-EXAMPLES 1 1\nR 0 1 0 0\n\nEND 1\n",
      "THESIS-EXAMPLES 2 1\nR 0 1 0 0\n\nEND 1\n",
      "THESIS-EXAMPLES 2 1\nR 0 1 0 0\n\nL 1 0 0 0 0\nEND 1\n",
      "THESIS-EXAMPLES 2 1\nR 0 1 0 0\n\nL 0 -1 0 0 0\nEND 1\n",
      "THESIS-EXAMPLES 2 1\nR 0 1 0 0\n\nL 0 9223372036854775808 0 0 0\nEND 1\n",
      "THESIS-EXAMPLES 2 1\nR 0 1 0 0\n\nL 0 0 0 0 18446744073709551616\nEND 1\n",
      "THESIS-EXAMPLES 2 1\nR 0 1 0 0\n\nL 0 0 0 0\nEND 1\n",
      "THESIS-EXAMPLES 2 1\nR 0 1 0 0\n\nL 0 0 0 0 0\nL 0 0 0 0 0\nEND 1\n"};
  for (size_t i = 0; i < invalidLeak.size(); ++i) {
    bool rejected = false;
    try { std::istringstream input(invalidLeak[i]); thesis::readExampleReport(input, 1, true); }
    catch (const thesis::ThesisError &) { rejected = true; }
    require(rejected, "reject malformed leak report " + std::to_string(i));
  }
  const std::vector<std::string> invalid = {
      "", "THESIS-EXAMPLES 2 1\n", "THESIS-EXAMPLES 1 2\n",
      "THESIS-EXAMPLES 1 1\nR 1 1 0 0\n\nEND 1\n",
      "THESIS-EXAMPLES 1 1\nR 0 2 0 0\n\nEND 1\n",
      "THESIS-EXAMPLES 1 1\nR 0 1 -1 0\n",
      "THESIS-EXAMPLES 1 1\nR 0 1 18446744073709551616 0\n",
      "THESIS-EXAMPLES 1 1\nR 0 1 67108865 0\n",
      "THESIS-EXAMPLES 1 1\nR 0 1 3 0\nab",
      "THESIS-EXAMPLES 1 1\nR 0 1 0 0\nXEND 1\n",
      "THESIS-EXAMPLES 1 1\nR 0 1 0 0\n\n",
      "THESIS-EXAMPLES 1 1\nR 0 1 0 0\n\nEND 0\n",
      "THESIS-EXAMPLES 1 1\nR 0 1 0 0\n\nEND 1\nextra",
      "THESIS-EXAMPLES 1 1\nR  0 1 0 0\n\nEND 1\n",
      "THESIS-EXAMPLES 1 1\nR 0 1 0 0\n\nR 0 1 0 0\n\nEND 1\n"};
  for (size_t i = 0; i < invalid.size(); ++i) {
    bool rejected = false;
    try { std::istringstream input(invalid[i]); thesis::readExampleReport(input, 1); }
    catch (const thesis::ThesisError &) { rejected = true; }
    require(rejected, "reject malformed report " + std::to_string(i));
  }
  Temp temp;
  const auto file = temp.path / "native-report.bin";
  const ThesisValueType integers = {sizeof(int64_t), nullptr, nullptr, nullptr,
      [](const void *value, void *sink) { thesis_format_int(sink, *static_cast<const int64_t *>(value)); }};
  void *writer = thesis_test_open(file.u8string().c_str(), 2);
  int64_t expected = -7, actual = 42;
  thesis_test_record(writer, 0, 0, &integers, &actual, &expected);
  thesis_test_record(writer, 1, 1, &integers, &actual, &actual);
  thesis_test_close(writer);
  std::ifstream input(file, std::ios::binary);
  const auto result = thesis::readExampleReport(input, 2);
  require(result.size() == 2 && !result[0].passed && result[0].expected == "-7" &&
          result[0].actual == "42" && result[1].passed, "native writer matches strict reader");
  const auto leakFile = temp.path / "native-leak-report.bin";
  writer = thesis_test_open_leak(leakFile.u8string().c_str(), 1);
  thesis_test_record(writer, 0, 1, &integers, &actual, &actual);
  thesis_test_leaks(writer, 0, 0, 0, 0, 0);
  thesis_test_close(writer);
  std::ifstream leakInput(leakFile, std::ios::binary);
  const auto leakResult = thesis::readExampleReport(leakInput, 1, true);
  require(leakResult[0].passed && leakResult[0].leakChecked && leakResult[0].memoryBalanced(),
          "native leak writer matches strict reader");
  const auto objectsBefore = thesis_live_objects();
  const auto bytesBefore = thesis_live_bytes();
  void *heldProbe = thesis_text_from_utf8("probe", 5);
  const auto unbalancedFile = temp.path / "native-unbalanced-report.bin";
  writer = thesis_test_open_leak(unbalancedFile.u8string().c_str(), 1);
  thesis_test_record(writer, 0, 1, &integers, &actual, &actual);
  thesis_test_leaks(writer, 0, objectsBefore, thesis_live_objects(), bytesBefore, thesis_live_bytes());
  thesis_test_close(writer);
  std::ifstream unbalancedInput(unbalancedFile, std::ios::binary);
  const auto unbalanced = thesis::readExampleReport(unbalancedInput, 1, true);
  require(unbalanced[0].passed && !unbalanced[0].memoryBalanced() &&
          unbalanced[0].objectsAfter > unbalanced[0].objectsBefore,
          "real live statistics cannot be replaced by a hardcoded zero");
  thesis_release(heldProbe);
  thesis_drain();
  require(thesis_live_objects() == objectsBefore && thesis_live_bytes() == bytesBefore,
          "native leak-probe ownership is restored after the negative check");
  std::string text;
  const std::string bytes("a\0b\n\t\"\\", 8);
  thesis_format_quoted_bytes(&text, bytes.data(), static_cast<int64_t>(bytes.size()));
  require(text == "\"a\\u0000b\\n\\t\\\"\\\\\\u0000\"", "quoted byte formatter escapes all controls");
  const auto badOpen = thesis::captureProcess(self, {"--invalid-open", (temp.path / "missing" / "out.bin").string()});
  require(badOpen.code == 70 && contains(badOpen.stderrText, "thesis: 运行时内部错误"),
          "result file open failure is a trap");
  const auto incomplete = thesis::captureProcess(self, {"--incomplete-report", (temp.path / "incomplete.bin").string()});
  require(incomplete.code == 70 && contains(incomplete.stderrText, "thesis: 运行时内部错误"),
          "writer cannot silently close an incomplete report");
  for (const auto &mode : {"close", "next", "duplicate", "wrong-id", "v1", "no-record", "negative"}) {
    const auto bad = thesis::captureProcess(self,
        {std::string("--bad-leak-") + mode, (temp.path / (std::string(mode) + ".bin")).string()});
    require(bad.code == 70 && contains(bad.stderrText, "thesis: 运行时内部错误"),
            std::string("native leak writer rejects ") + mode + " code=" +
                std::to_string(bad.code) + " self=" + self + " stderr=" + bad.stderrText);
  }
}

void frontend_rules() {
  size_t count = 0;
  for (const auto &entry : fs::directory_iterator("fixtures/phase1")) {
    const std::string name = entry.path().filename().string();
    if (name.rfind("err-example-", 0) != 0 || entry.path().extension() != ".ths") continue;
    std::string code = name.rfind("err-example-constant-", 0) == 0 ? "T0456" : "T0455";
    if (name == "err-example-type-call-argument.ths") code = "T0414";
    if (name == "err-example-type-unknown-variant.ths") code = "T0417";
    if (name == "err-example-type-unknown-name.ths") code = "T0408";
    if (name == "err-example-type-constructor-arity.ths") code = "T0413";
    if (name == "err-example-type-closure.ths") code = "T0411";
    // 1.8: mutating a collection inside an example is now a position violation.
    if (name == "err-example-constant-map-write.ths") code = "T0459";
    for (const std::string &command : {"check", "test"}) {
      for (const std::string &format : {"human", "json", "short"}) {
        const auto result = run({command, "--error-format=" + format, entry.path().string()});
        require(result.code != 0 && !contains(result.stderrText, "后端 bug"), name + " rejected in " + command);
        if (format != "human")
          require(contains(result.stderrText, code), name + " keeps diagnostic " + code + " in " + format);
        if (format == "json") require(contains(result.stderrText, "\"code\":\"" + code + "\""), name + " JSON code");
      }
    }
    ++count;
  }
  require(count >= 30, "all typed-example negative fixtures are registered");
  for (const std::string &file : {"fixtures/phase1/ok-example-types.ths", "fixtures/phase1/ok-example-constants.ths",
                                  "fixtures/phase1/ok-example-bytes.ths",
                                  "fixtures/phase1/ok-example-local-shadow.ths",
                                  "../examples/typed_examples.ths"}) {
    const auto result = run({"test", file});
    require(result.code == 0 && contains(result.stdoutText, "个例子通过"), file + " positive examples\n" + result.stderrText + result.stdoutText);
  }
  for (const auto &code : {"T0455", "T0456"}) {
    const auto result = run({"explain", code});
    require(result.code == 0 && contains(result.stdoutText, "example"), std::string("explain ") + code);
  }
}

void behavior_checks() {
  Temp temp;
  const std::string source = R"ths(enum Failure
  Missing
  Detail(code: Int)

fn noisy(out: Console, n: Int) -> Result<List<Text>, Failure>
  intent "Program output must not be a result channel."
  example noisy(fake_console(), 0) => Err(Failure.Detail(0))
  example noisy(fake_console(), 1) => Ok(["你好", "a\nb\t\"\\"])
  println(out, "R 0 1 0 0")
  println(out, "END 999")
  when n == 0 → Err(Failure.Detail(0))
  otherwise → Ok(["你好", "a\nb\t\"\\"])
)ths";
  const auto file = temp.write("noisy.ths", source);
  const auto result = run({"test", file.string()});
  // 标准⑤（ROADMAP §6「println 污染例子」）：例子里的噪音再也不能进输出通道。
  // 迁移后 example 传给函数的是 `fake_console()`，函数里的 println 静默，
  // 所以这两行彩虹码既不出现也影响不了结果。
  require(result.code == 0 && contains(result.stdoutText, "2 个例子通过") &&
          !contains(result.stdoutText, "R 0 1 0 0") &&
          !contains(result.stdoutText, "END 999"),
          "example output cannot pollute the result channel\n" + result.stderrText + result.stdoutText);
  require(contains(result.stdoutText, "Err(Failure.Detail(0))") &&
          contains(result.stdoutText, "Ok([\"你好\", \"a\\nb\\t\\\"\\\\\"])") , "named and escaped display values");
  std::string reordered = source;
  reordered.replace(reordered.find("  Missing\n  Detail(code: Int)"), std::string("  Missing\n  Detail(code: Int)").size(),
                    "  Detail(code: Int)\n  Missing");
  const auto orderedFile = temp.write("reordered.ths", reordered);
  const auto reorderedResult = run({"test", orderedFile.string()});
  require(reorderedResult.code == 0 && contains(reorderedResult.stdoutText, "Err(Failure.Detail(0))"), "enum declaration order cannot change examples");

  const auto failedFile = temp.write("failed.ths", R"ths(enum Shape
  Circle(radius: Int)

fn wrong() -> Shape
  intent "The radius is two."
  example wrong() => Shape.Circle(2)
  otherwise → Shape.Circle(1)
)ths");
  const auto checked = run({"check", failedFile.string()});
  const auto failed = run({"test", failedFile.string()});
  require(checked.code == 0 && failed.code != 0, "well-typed wrong example fails only at execution");
  for (const auto &part : {"FAIL", "intent The radius is two.", "期望 Shape.Circle(2)", "实际 Shape.Circle(1)"})
    require(contains(failed.stdoutText, part), std::string("failure report contains ") + part + "\n" + failed.stdoutText);

  const auto emptyFile = temp.write("empty.ths", "fn main(out: Console) -> Unit\n  intent \"Do not run without examples.\"\n  otherwise → println(out, \"USER_MAIN_WAS_EXECUTED\")\n");
  const auto empty = run({"test", emptyFile.string()});
  require(empty.code == 0 && contains(empty.stdoutText, "0 个例子通过") &&
          !contains(empty.stdoutText, "USER_MAIN_WAS_EXECUTED"), "zero examples never execute user main");
  const auto emptyLeak = run({"test", "--leak-check", emptyFile.string()});
  require(emptyLeak.code == 0 && contains(emptyLeak.stdoutText, "0 个例子通过") &&
          !contains(emptyLeak.stdoutText, "USER_MAIN_WAS_EXECUTED"), "zero-example leak check never runs main");
  const auto failedLeak = run({"test", "--leak-check", failedFile.string()});
  require(failedLeak.code != 0 && contains(failedLeak.stdoutText, "FAIL") &&
          contains(failedLeak.stdoutText, "0 个不平衡"), "failed values still clean their testcase owners");
  const auto wrongFlag = run({"check", "--leak-check", emptyFile.string()});
  require(wrongFlag.code != 0 && contains(wrongFlag.stderrText, "只能用于 thesis test"),
          "leak-check cannot silently run on another command");
}
}

int main(int argc, char **argv) {
  if (argc == 3 && std::string(argv[1]).rfind("--bad-leak-", 0) == 0) {
    const auto mode = std::string(argv[1]).substr(11);
    const int64_t count = mode == "next" ? 2 : 1;
    void *writer = mode == "v1" ? thesis_test_open(argv[2], count) : thesis_test_open_leak(argv[2], count);
    int64_t value = 1;
    const ThesisValueType integers = {sizeof(int64_t), nullptr, nullptr, nullptr,
        [](const void *p, void *sink) { thesis_format_int(sink, *static_cast<const int64_t *>(p)); }};
    if (mode == "no-record") thesis_test_leaks(writer, 0, 0, 0, 0, 0);
    thesis_test_record(writer, 0, 1, &integers, &value, &value);
    if (mode == "close") thesis_test_close(writer);
    else if (mode == "next") thesis_test_record(writer, 1, 1, &integers, &value, &value);
    else if (mode == "wrong-id") thesis_test_leaks(writer, 1, 0, 0, 0, 0);
    else if (mode == "negative") thesis_test_leaks(writer, 0, -1, 0, 0, 0);
    else if (mode == "v1") thesis_test_leaks(writer, 0, 0, 0, 0, 0);
    else if (mode == "duplicate") {
      thesis_test_leaks(writer, 0, 0, 0, 0, 0);
      thesis_test_leaks(writer, 0, 0, 0, 0, 0);
    }
    return 0;
  }
  if (argc == 3 && std::string(argv[1]) == "--invalid-open") {
    thesis_test_close(thesis_test_open(argv[2], 0));
    return 0;
  }
  if (argc == 3 && std::string(argv[1]) == "--incomplete-report") {
    thesis_test_close(thesis_test_open(argv[2], 1));
    return 0;
  }
  if (argc != 2) return 2;
  self = fs::absolute(argv[0]).string();
  compiler = fs::absolute(argv[1]).string();
  try {
    protocol_checks();
    frontend_rules();
    behavior_checks();
  } catch (const std::exception &error) {
    require(false, std::string("unexpected exception: ") + error.what());
  }
  std::printf("typed examples and result protocol: %d failures\n", failures);
  return failures ? 1 : 0;
}
