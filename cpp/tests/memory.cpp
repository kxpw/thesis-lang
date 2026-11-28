#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <exception>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "support/platform_examples.h"
#include "thesis/toolchain.h"

namespace fs = std::filesystem;
namespace {
int failures = 0;
std::string compiler;
void require(bool condition, const std::string &message) {
  if (!condition) { ++failures; std::fprintf(stderr, "FAIL %s\n", message.c_str()); }
}
bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }
thesis::ProcResult run(const std::vector<std::string> &arguments) {
  return thesis::captureProcess(compiler, arguments);
}
struct Temp {
  fs::path path;
  int failureBaseline = failures;
  int exceptionBaseline = std::uncaught_exceptions();
  Temp() {
    for (int attempt = 0; attempt < 32; ++attempt) {
      path = fs::temp_directory_path() / ("thesis-memory-integration-" + std::to_string(std::random_device{}()));
      if (fs::create_directory(path)) return;
    }
    throw std::runtime_error("cannot create memory test directory");
  }
  ~Temp() {
    if (failures > failureBaseline || std::uncaught_exceptions() > exceptionBaseline) {
      std::fprintf(stderr, "Memory test evidence retained at %s\n", path.u8string().c_str());
      return;
    }
    if (path.parent_path() != fs::temp_directory_path() ||
        path.filename().string().rfind("thesis-memory-integration-", 0) != 0) return;
    std::error_code error;
    fs::remove_all(path, error);
  }
  fs::path write(const std::string &name, const std::string &source) {
    const auto file = path / name;
    std::ofstream output(file, std::ios::binary);
    output << source;
    if (!output) throw std::runtime_error("cannot write memory fixture");
    return file;
  }
};
struct ProfileEnvironment {
  bool hadPrevious = false;
#ifdef _WIN32
  std::wstring previous;
#else
  std::string previous;
#endif
  explicit ProfileEnvironment(const fs::path &file) {
#ifdef _WIN32
    const wchar_t *old = _wgetenv(L"THESIS_MEMORY_PROFILE");
    if (old) { hadPrevious = true; previous = old; }
    if (_wputenv_s(L"THESIS_MEMORY_PROFILE", file.c_str()) != 0)
      throw std::runtime_error("cannot set memory profile environment");
#else
    const char *old = std::getenv("THESIS_MEMORY_PROFILE");
    if (old) { hadPrevious = true; previous = old; }
    if (setenv("THESIS_MEMORY_PROFILE", file.c_str(), 1) != 0)
      throw std::runtime_error("cannot set memory profile environment");
#endif
  }
  ~ProfileEnvironment() {
#ifdef _WIN32
    _wputenv_s(L"THESIS_MEMORY_PROFILE", hadPrevious ? previous.c_str() : L"");
#else
    if (hadPrevious) setenv("THESIS_MEMORY_PROFILE", previous.c_str(), 1);
    else unsetenv("THESIS_MEMORY_PROFILE");
#endif
  }
};

void leak_checks() {
  // `../examples` 里有两个 Windows 专有的示例（`library "msvcrt"` / `_strdup`）。
  // POSIX 上把它们换成等价写法暂存到临时目录再整目录跑（见
  // support/platform_examples.h）；Windows 上 stageExamples 原样返回
  // "../examples"，不复制不改写。
  const fs::path staged = fs::temp_directory_path() /
      ("thesis-memory-examples-" + std::to_string(thesis::currentProcessId()));
  const std::string examples = thesis_test::stageExamples("../examples", staged);
  const std::vector<std::string> files = {"fixtures/phase1/ok-memory-ownership.ths", examples};
  for (const std::string &file : files) {
    const auto result = run({"test", "--leak-check", file});
    require(result.code == 0 && contains(result.stdoutText, "个例子通过") &&
            contains(result.stdoutText, "0 个不平衡"),
            std::string(file) + " per-example live baseline\n" + result.stderrText + result.stdoutText);
  }
  // 1.8 value semantics remove the language-level RC cycle: a closure captured by
  // a map captures a snapshot, and later updates produce new values. The same
  // program must therefore stay balanced. The genuine leak negative is provided
  // independently by native held-object tests in typed_examples.
  Temp temp;
  const auto snapshot = temp.write("snapshot.ths", R"ths(fn capture_snapshot() -> Int
  intent "A closure captured by a Map sees the snapshot, and later updates free cleanly."
  example capture_snapshot() => 1
  let mapping = map_new("self", |n: Int| → n)
  let callback = |n: Int| → len(mapping) + n
  mapping = map_put(mapping, "self", callback)
  let selected = match map_get(mapping, "self")
    Option.Some(value) → value
    Option.None → |n: Int| → 0
  otherwise → selected(0)
)ths");
  const auto normal = run({"test", snapshot.string()});
  const auto checked = run({"test", "--leak-check", snapshot.string()});
  require(normal.code == 0 && checked.code == 0 && contains(checked.stdoutText, "0 个不平衡"),
          "value semantics release a captured Map snapshot with no leak\n" + checked.stderrText + checked.stdoutText);
  std::error_code stagedEc;
  fs::remove_all(staged, stagedEc);
}

struct Sample {
  uint64_t allocations = 0;
  int64_t objects = 0;
  uint64_t bytes = 0;
  int64_t rss = 0;
};
void stress_check() {
  Temp temp;
  const auto profile = temp.path / "memory-profile.csv";
  thesis::ProcResult result;
  {
    ProfileEnvironment environment(profile);
    result = run({"test", "--leak-check", "fixtures/phase1/ok-memory-stress.ths"});
  }
  require(result.code == 0 && contains(result.stdoutText, "memory_stress(1000000) => 1000000") &&
          contains(result.stdoutText, "0 个不平衡"),
          "million-round mixed values recover live objects/bytes\n" + result.stderrText + result.stdoutText);
  std::ifstream input(profile);
  std::string header;
  require(static_cast<bool>(std::getline(input, header)) &&
          header == "total_allocations,live_objects,live_bytes,rss_bytes", "RSS profile header");
  std::vector<Sample> samples;
  for (std::string line; std::getline(input, line);) {
    if (line.empty()) continue;
    if (std::count(line.begin(), line.end(), ',') != 3) {
      require(false, "RSS samples have exactly four columns");
      continue;
    }
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    Sample sample;
    if (!(row >> sample.allocations >> sample.objects >> sample.bytes >> sample.rss)) {
      require(false, "malformed RSS sample");
      continue;
    }
    row >> std::ws;
    require(row.eof(), "RSS sample has no extra data");
    require(sample.objects >= 0, "live object count is nonnegative");
#if defined(_WIN32) || defined(__linux__)
    require(sample.rss > 0, "current RSS is supported on this platform");
#endif
    require(sample.allocations % 10000 == 0, "RSS samples occur every 10000 allocations");
    if (samples.empty()) require(sample.allocations == 10000, "first RSS sample is at allocation 10000");
    else require(sample.allocations > samples.back().allocations &&
                 sample.allocations - samples.back().allocations == 10000, "RSS sampling intervals stay exact");
    samples.push_back(sample);
  }
  require(samples.size() >= 100, "million-round program produces enough allocation/RSS samples");
  if (samples.empty()) return;
#if !defined(_WIN32) && !defined(__linux__)
  if (std::any_of(samples.begin(), samples.end(), [](const Sample &sample) { return sample.rss < 0; })) {
    std::printf("SKIP RSS plateau: no current-RSS sampler on this platform; live-object/byte checks still ran\n");
    return;
  }
#endif
  const uint64_t warmup = (samples.back().allocations + 99) / 100;
  auto first = std::lower_bound(samples.begin(), samples.end(), warmup,
      [](const Sample &sample, uint64_t count) { return sample.allocations < count; });
  if (first == samples.end() || first->rss <= 0) { require(false, "warmup RSS sample exists"); return; }
  const double baseline = static_cast<double>(first->rss);
  int64_t minimum = first->rss, maximum = first->rss;
  for (auto at = first; at != samples.end(); ++at) {
    minimum = std::min(minimum, at->rss);
    maximum = std::max(maximum, at->rss);
  }
  const bool flat = minimum >= baseline * 0.95 && maximum <= baseline * 1.05;
  require(flat, "RSS after first 1% stays within +/-5%: baseline=" + std::to_string(first->rss) +
          " min=" + std::to_string(minimum) + " max=" + std::to_string(maximum));
  std::printf("memory stress: %llu allocations, %zu samples, RSS baseline=%lld min=%lld max=%lld\n",
      static_cast<unsigned long long>(samples.back().allocations), samples.size(),
      static_cast<long long>(first->rss), static_cast<long long>(minimum), static_cast<long long>(maximum));
}

std::string functionBody(const std::string &ir, const std::string &name) {
  const std::vector<std::string> candidates = {"@" + name + "(", "@f__" + name + "("};
  size_t at = 0;
  while ((at = ir.find("define ", at)) != std::string::npos) {
    const size_t lineEnd = ir.find('\n', at);
    const auto heading = ir.substr(at, lineEnd - at);
    bool matches = false;
    for (const auto &candidate : candidates) matches = matches || contains(heading, candidate);
    if (matches) {
      const size_t end = ir.find("\n}", lineEnd);
      if (end != std::string::npos) return ir.substr(lineEnd + 1, end - lineEnd - 1);
    }
    ++at;
  }
  return {};
}
// 6.5 之后每个函数入口/出口都会调用 thesis_frame_push/pop（运行期函数栈），
// 这些调用与 RC/粘合代码无关，统计「有没有多余 RC 调用」时必须先排除掉。
bool frameBookkeepingCall(const std::string &line) {
  return contains(line, "@thesis_frame_push(") || contains(line, "@thesis_frame_pop(") ||
         contains(line, "@thesis_frame_line(");
}
bool hasNonFrameCall(const std::string &body) {
  std::istringstream lines(body);
  for (std::string line; std::getline(lines, line);)
    if (contains(line, "call ") && !frameBookkeepingCall(line)) return true;
  return false;
}
void scalar_ir_checks() {
  const auto greet = run({"emit", "../examples/greet.ths"});
  const auto body = functionBody(greet.stdoutText, "greet");
  require(greet.code == 0 && !body.empty(), "greet function body is available");
  size_t calls = 0;
  std::istringstream lines(body);
  for (std::string line; std::getline(lines, line);) {
    if (!contains(line, "call ") || frameBookkeepingCall(line)) continue;
    ++calls;
    require(contains(line, "@thesis_concat("), "fresh Text return does not add RC/glue calls\n" + line);
  }
  require(calls == 1, "greet keeps exactly one concat and no retain/drop calls");
  Temp temp;
  const auto file = temp.write("scalar.ths", "fn memory_scalar(n: Int) -> Int\n  intent \"Pure scalar arithmetic has no RC.\"\n  example memory_scalar(3) => 15\n  let value = n + 2\n  otherwise → value * 3\n");
  const auto scalar = run({"emit", file.string()});
  const auto scalarBody = functionBody(scalar.stdoutText, "memory_scalar");
  require(scalar.code == 0 && !scalarBody.empty() && !hasNonFrameCall(scalarBody),
          "pure scalar locals and result emit no RC or noop glue calls\n" + scalar.stderrText + scalarBody);
  const auto floatFile = temp.write("scalar-float.ths", "fn memory_float(n: Float) -> Float\n  intent \"Pure Float arithmetic has no RC.\"\n  example memory_float(1.5) => 7.0\n  let value = n + 2.0\n  otherwise → value * 2.0\n");
  const auto real = run({"emit", floatFile.string()});
  const auto realBody = functionBody(real.stdoutText, "memory_float");
  require(real.code == 0 && !realBody.empty() && !hasNonFrameCall(realBody) &&
          contains(realBody, "fadd double") && contains(realBody, "fmul double"),
          "Float locals are trivial and generate IEEE double arithmetic without RC\n" + real.stderrText + realBody);
  const auto sign = run({"emit", "../examples/sign.ths"});
  const auto signBody = functionBody(sign.stdoutText, "sign");
  require(sign.code == 0 && !signBody.empty(), "literal Text branch function is available");
  for (const auto &needle : {"thesis_retain", "thesis_release", "value_visit", "value_drop", "value_retain"})
    require(!contains(signBody, needle), std::string("literal Text branches add no ") + needle + "\n" + signBody);
}
}
int main(int argc, char **argv) {
  if (argc != 2) return 2;
  compiler = fs::absolute(argv[1]).string();
  try {
    leak_checks();
    stress_check();
    scalar_ir_checks();
  } catch (const std::exception &error) {
    require(false, std::string("memory integration exception: ") + error.what());
  }
  std::printf("memory integration: %d failures\n", failures);
  return failures ? 1 : 0;
}
