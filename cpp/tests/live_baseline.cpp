// 工作包 6.3（B 期）里不依赖 6.1 内部结构的内存切片。
//
// 两个模式，分别对应一条今天能实测的验收：
//
//   live_baseline <thesis> baseline
//       代表性 examples 的逐例活对象基线：`thesis test --leak-check` 在每例
//       开始前记对象/字节，结束后要求两项都回到该值。全量 1025 例约 24 秒，
//       这里按「代表性分组」采样约一百多例（闭包、递归、集合、列表、文本、
//       所有权夹具、十万节点链），几秒内跑完，适合每次 CTest。
//
//   live_baseline <thesis> release
//       十万节点链、十万元素大列表、十万层闭包链的释放：
//         * 每例 leak-check 通过（活对象/字节回基线）；
//         * THESIS_MEMORY_PROFILE 的 RSS 在前 30% 分配之后走平（±10%）。
//       前 30% 是预热：三个一次性十万级例子会在这一段把堆抬到峰值，
//       之后 release_cycles(30) 的 90 万次分配/释放不应再推高 RSS。
//
// 这个测试**不**声称 B 期完成：M:N 调度、虚拟栈、I/O 轮询、十万连接都还没有。
// 它钉住的是「今天的内存实现已经具备 B 期要复用的性质」，见
// specs/verifications/PHASE-6.3.md 与 specs/mn-scheduler-design.md。

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

namespace fs = std::filesystem;

namespace {

int failures = 0;

void require(bool condition, const std::string &message) {
  if (!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL %s\n", message.c_str());
  }
}

bool contains(const std::string &text, const std::string &part) {
  return text.find(part) != std::string::npos;
}

thesis::ProcResult run(const std::string &compiler, const std::vector<std::string> &arguments) {
  return thesis::captureProcess(compiler, arguments);
}

/// 整数统计：`内存检查：1025 个例子，0 个不平衡` 里的两个数。
struct MemorySummary {
  long long examples = -1;
  long long unbalanced = -1;
};

MemorySummary parseSummary(const std::string &output) {
  MemorySummary summary;
  const std::string marker = "内存检查：";
  const size_t at = output.rfind(marker);
  if (at == std::string::npos) return summary;
  const char *begin = output.c_str() + at + marker.size();
  char *end = nullptr;
  summary.examples = std::strtoll(begin, &end, 10);
  const std::string tail(end);
  const size_t unbalancedAt = tail.find("个不平衡");
  if (unbalancedAt == std::string::npos) return summary;
  // 从「个不平衡」往前找数字：`…，0 个不平衡`。
  for (size_t i = unbalancedAt; i > 0; --i) {
    if (tail[i - 1] >= '0' && tail[i - 1] <= '9') {
      const char *start = tail.c_str() + i - 1;
      while (start > tail.c_str() && start[-1] >= '0' && start[-1] <= '9') --start;
      summary.unbalanced = std::strtoll(start, nullptr, 10);
      break;
    }
  }
  return summary;
}

/// 子进程的环境变量作用域（只在当前测试进程里设置，结束恢复）。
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
      throw std::runtime_error("cannot set THESIS_MEMORY_PROFILE");
#else
    const char *old = std::getenv("THESIS_MEMORY_PROFILE");
    if (old) { hadPrevious = true; previous = old; }
    if (setenv("THESIS_MEMORY_PROFILE", file.c_str(), 1) != 0)
      throw std::runtime_error("cannot set THESIS_MEMORY_PROFILE");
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

struct Sample {
  unsigned long long allocations = 0;
  long long objects = 0;
  unsigned long long bytes = 0;
  long long rss = 0;
};

std::vector<Sample> readProfile(const fs::path &path) {
  std::vector<Sample> samples;
  std::ifstream input(path);
  std::string header;
  require(static_cast<bool>(std::getline(input, header)) &&
              header == "total_allocations,live_objects,live_bytes,rss_bytes",
          "profile header");
  for (std::string line; std::getline(input, line);) {
    if (line.empty()) continue;
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    Sample sample;
    if (!(row >> sample.allocations >> sample.objects >> sample.bytes >> sample.rss)) {
      require(false, "malformed profile sample: " + line);
      continue;
    }
    row >> std::ws;
    require(row.eof(), "profile sample has extra fields: " + line);
    samples.push_back(sample);
  }
  return samples;
}

/// 代表性例子分组：覆盖闭包环境、递归装盒、集合值语义、列表容量、文本、
/// 所有权夹具与已有的十万节点链。刻意不选 tabular/json/numeric 这三份
/// （共约 500 例），全量留给 `memory` 目标，这里只做每次提交的快速门。
int runBaseline(const std::string &compiler) {
  const std::vector<std::string> files = {
      "../examples/closure.ths",
      "../examples/recursive.ths",
      "../examples/collections.ths",
      "../examples/list_ops.ths",
      "../examples/text.ths",
      "fixtures/phase1/ok-memory-ownership.ths",
      "fixtures/phase1/ok-recursive-deep.ths",
  };
  std::vector<std::string> arguments = {"test", "--leak-check"};
  arguments.insert(arguments.end(), files.begin(), files.end());
  const thesis::ProcResult result = run(compiler, arguments);
  const MemorySummary summary = parseSummary(result.stdoutText);
  require(result.code == 0, "representative leak-check exited " + std::to_string(result.code) +
                                "\n" + result.stderrText + result.stdoutText);
  require(summary.unbalanced == 0, "representative leak-check reported " +
                                       std::to_string(summary.unbalanced) + " unbalanced");
  require(summary.examples >= 100, "sampled group is too small: " +
                                       std::to_string(summary.examples) + " examples");
  require(contains(result.stdoutText, "个例子通过"), "missing pass line");
  std::printf("live baseline: %lld examples, %lld unbalanced\n", summary.examples,
              summary.unbalanced);
  return 0;
}

int runRelease(const std::string &compiler) {
  const fs::path profile =
      fs::temp_directory_path() / ("thesis-live-baseline-" +
                                   std::to_string(thesis::currentProcessId()) + ".csv");
  thesis::ProcResult result;
  {
    ProfileEnvironment environment(profile);
    result = run(compiler, {"test", "--leak-check", "fixtures/phase6/release-scale.ths"});
  }
  const MemorySummary summary = parseSummary(result.stdoutText);
  require(result.code == 0, "release-scale leak-check exited " + std::to_string(result.code) +
                                "\n" + result.stderrText + result.stdoutText);
  require(summary.examples == 11 && summary.unbalanced == 0,
          "release-scale summary: " + std::to_string(summary.examples) + " examples, " +
              std::to_string(summary.unbalanced) + " unbalanced");
  for (const char *expected : {"release_chain(100000) => 100000",
                               "release_texts(100000) => 100000",
                               "release_closures(100000) => 100000",
                               "release_cycles(30) => 900000"}) {
    require(contains(result.stdoutText, expected), std::string("missing output ") + expected);
  }
  const std::vector<Sample> samples = readProfile(profile);
  std::error_code error;
  fs::remove(profile, error);
  require(samples.size() >= 100, "profile samples: " + std::to_string(samples.size()));
  if (samples.empty()) return 1;
  const unsigned long long total = samples.back().allocations;
  require(total >= 1000000, "release-scale allocations: " + std::to_string(total));
  for (size_t i = 1; i < samples.size(); ++i) {
    require(samples[i].allocations > samples[i - 1].allocations,
            "profile allocation counts increase");
    require(samples[i].allocations - samples[i - 1].allocations == 10000,
            "profile samples every 10000 allocations");
  }
  const auto first = std::lower_bound(
      samples.begin(), samples.end(), total * 3 / 10,
      [](const Sample &sample, unsigned long long at) { return sample.allocations < at; });
  if (first == samples.end() || first->rss <= 0) {
#if defined(_WIN32) || defined(__linux__)
    require(false, "warmup RSS sample exists and is positive");
#endif
    std::printf("release-scale: no RSS sampler on this platform; live-object checks still ran\n");
    return 0;
  }
  long long minimum = first->rss, maximum = first->rss;
  for (auto at = first; at != samples.end(); ++at) {
    minimum = std::min(minimum, at->rss);
    maximum = std::max(maximum, at->rss);
  }
  std::printf("release-scale: %llu allocations, %zu samples, RSS warm=%lld min=%lld max=%lld\n",
              total, samples.size(), first->rss, minimum, maximum);
  require(minimum >= first->rss * 0.90, "RSS does not dip more than 10% below warmup");
  require(maximum <= first->rss * 1.10, "RSS does not grow more than 10% above warmup");
  return 0;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 3) {
    std::fprintf(stderr, "用法: live_baseline_tests <thesis 可执行文件> baseline|release\n");
    return 2;
  }
  const std::string compiler = argv[1];
  const std::string mode = argv[2];
  if (mode == "baseline") runBaseline(compiler);
  else if (mode == "release") runRelease(compiler);
  else {
    std::fprintf(stderr, "未知模式: %s\n", mode.c_str());
    return 2;
  }
  if (failures != 0) {
    std::printf("%d 项失败\n", failures);
    return 1;
  }
  return 0;
}
