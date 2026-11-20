// 模糊测试（ROADMAP 1.11 标准⑥）。
//
// 随机字节 + 随机改写现有 `.ths`：`check` 和 `format` 都不该崩、不该挂，
// 每个输入要么通过，要么给出**带码**的诊断。一个无码异常等于「前端漏检，
// 落到了后端」，是要修的 bug，所以算失败。
//
// 默认迭代数故意小（ctest 里几秒跑完）；要复现标准里的 100 万次：
//   fuzz_tests --iters 1000000 --mode check
//   fuzz_tests --iters 1000000 --mode format
// 出错的输入会落盘到 build/fuzz-fail.ths。
#include <cstdio>
#include <algorithm>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#endif

#include "thesis/error.h"
#include "thesis/examples.h"
#include "thesis/parser.h"
#include "thesis/run.h"
#include "thesis/source_format.h"

namespace fs = std::filesystem;
using namespace thesis;

namespace {

int failures = 0;
constexpr unsigned kFrontendStackBytes = 16u * 1024u * 1024u;
std::string checkpointPrefix, inputMetadata;

uint64_t fingerprint(const std::string &bytes, uint64_t value = UINT64_C(14695981039346656037)) {
  for (const unsigned char byte : bytes) { value ^= byte; value *= UINT64_C(1099511628211); }
  return value;
}

void save(const std::string &prefix, const std::string &source, const std::string &phase) {
  std::ofstream out(prefix + ".ths", std::ios::binary | std::ios::trunc);
  out.write(source.data(), static_cast<std::streamsize>(source.size()));
  out.flush();
  std::ofstream metadata(prefix + ".meta", std::ios::trunc);
  metadata << inputMetadata << " phase=" << phase << " input_hash=" << fingerprint(source) << "\n";
  metadata.flush();
}

void checkpoint(const std::string &source, const char *phase) {
  if (!checkpointPrefix.empty()) save(checkpointPrefix, source, phase);
}

std::string readFile(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void fail(const char *mode, size_t index, const std::string &what, const std::string &source) {
  ++failures;
  std::printf("FAIL %s #%zu: %s\n", mode, index, what.c_str());
  std::fflush(stdout);
  save("build/fuzz-fail", source, mode);
}

void runCheck(const std::string &src, size_t index, DiagCode expected = DiagCode::None) {
  bool diagnosed = false;
  try {
    checkpoint(src, "frontend");
    Compiled c = compileFrontend(src, "fuzz.ths");
    checkpoint(src, "examples");
    const auto examples = collectExampleSpecs(c.program);
    checkpoint(src, "backend");
    checkBackend(c, examples);
  } catch (const ThesisError &e) {
    diagnosed = true;
    if (e.code == DiagCode::None) fail("check", index, "无码诊断: " + e.message, src);
    else if (expected != DiagCode::None && e.code != expected)
      fail("check", index, "回归得到错误的诊断码: " + e.message, src);
  } catch (const std::exception &e) {
    fail("check", index, std::string("非诊断异常: ") + e.what(), src);
  }
  if (expected != DiagCode::None && !diagnosed)
    fail("check", index, "回归没有返回预期诊断", src);
}

void runFormat(const std::string &src, size_t index) {
  try {
    checkpoint(src, "format");
    formatSource(src, "fuzz.ths");
  } catch (const ThesisError &e) {
    if (e.code == DiagCode::None) fail("format", index, "无码诊断: " + e.message, src);
  } catch (const std::exception &e) {
    fail("format", index, std::string("非诊断异常: ") + e.what(), src);
  }
}

std::string mutate(const std::string &base, std::mt19937 &rng) {
  static const std::string alphabet = "()[]{}\"#:>- \n";
  std::string s = base;
  const int edits = int(rng() % 8) + 1;
  for (int i = 0; i < edits; ++i) {
    if (s.empty()) { s.push_back(char(rng() % 256)); continue; }
    const size_t at = rng() % s.size();
    switch (rng() % 4) {
      case 0: s[at] = char(rng() % 256); break;
      case 1: s.insert(at, 1, char(rng() % 256)); break;
      case 2: s.erase(at, 1); break;
      default: s.insert(at, 1, alphabet[rng() % alphabet.size()]); break;
    }
  }
  return s;
}

}  // namespace

int fuzzMain(int argc, char **argv) {
  std::string mode = "both";
  size_t iters = 2000;
  unsigned seed = 1;
  std::string input;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--mode" && i + 1 < argc) mode = argv[++i];
    else if (a == "--iters" && i + 1 < argc) iters = std::stoul(argv[++i]);
    else if (a == "--seed" && i + 1 < argc) seed = std::stoul(argv[++i]);
    else if (a == "--input" && i + 1 < argc) input = argv[++i];
    else if (a == "--checkpoint" && i + 1 < argc) checkpointPrefix = argv[++i];
  }
  if (mode != "check" && mode != "format" && mode != "both") {
    std::printf("fuzz mode 必须是 check / format / both\n");
    return 1;
  }

  inputMetadata = "regression=nested-unknown";
  const auto nestedUnknown = readFile("tests/fixtures/fuzz-nested-unknown.ths");
  if (nestedUnknown.empty()) { std::printf("缺少 fuzz nested unknown 回归夹具\n"); return 1; }
  runCheck(nestedUnknown, 0, DiagCode::UnknownFunction);
  const std::string overNested = "fn bad() -> Int\n  intent \"Reject excessive nesting.\"\n  otherwise → " +
      std::string(1000, '(') + "1" + std::string(1000, ')') + "\n";
  inputMetadata = "regression=parser-nesting-limit";
  runCheck(overNested, 1, DiagCode::StatementNotValue);

  if (!input.empty()) {
    inputMetadata = "replay=" + input + " seed=" + std::to_string(seed);
    const auto source = readFile(input);
    std::printf("fuzz replay input=%s input_hash=%llu host_stack=%u\n", input.c_str(),
                static_cast<unsigned long long>(fingerprint(source)), kFrontendStackBytes);
    std::fflush(stdout);
    if (mode == "check" || mode == "both") runCheck(source, 0);
    if (mode == "format" || mode == "both") runFormat(source, 0);
    return failures ? 1 : 0;
  }

  std::vector<fs::path> paths;
  for (const char *dir : {"../examples", "fixtures"}) {
    std::error_code ec;
    for (const auto &e : fs::recursive_directory_iterator(dir, ec)) {
      if (ec) break;
      if (e.is_regular_file() && e.path().extension() == ".ths") paths.push_back(e.path());
    }
  }
  std::sort(paths.begin(), paths.end(), [](const fs::path &left, const fs::path &right) {
    return left.generic_string() < right.generic_string();
  });
  std::vector<std::string> corpus;
  uint64_t corpusHash = UINT64_C(14695981039346656037);
  for (const auto &path : paths) {
    corpus.push_back(readFile(path));
    corpusHash = fingerprint(path.generic_string(), corpusHash);
    corpusHash = fingerprint(corpus.back(), corpusHash);
  }
  std::mt19937 rng(seed);
  std::printf("模糊测试 mode=%s iters=%zu seed=%u 语料=%zu corpus_hash=%llu host_stack=%u\n",
              mode.c_str(), iters, seed, corpus.size(), static_cast<unsigned long long>(corpusHash),
              kFrontendStackBytes);
  std::fflush(stdout);

  for (size_t i = 0; i < iters; ++i) {
    std::string src;
    std::string base = "random-bytes";
    if (!corpus.empty() && (rng() % 2)) {
      const auto selected = rng() % corpus.size();
      src = mutate(corpus[selected], rng);
      base = paths[selected].generic_string();
    } else {
      const size_t len = rng() % 512;
      src.resize(len);
      for (size_t k = 0; k < len; ++k) src[k] = char(rng() % 256);
    }
    inputMetadata = "seed=" + std::to_string(seed) + " iteration=" + std::to_string(i) +
        " mode=" + mode + " base=" + base + " corpus_hash=" + std::to_string(corpusHash);
    if (mode == "check" || mode == "both") runCheck(src, i);
    if (mode == "format" || mode == "both") runFormat(src, i);
  }
  if (failures) {
    std::printf("%d 个失败\n", failures);
    return 1;
  }
  std::printf("%zu 个输入：mode=%s 没崩、都有带码诊断\n", iters, mode.c_str());
  return 0;
}

namespace {
struct Invocation { int argc; char **argv; int code = 1; std::exception_ptr error; };
void invoke(Invocation &invocation) noexcept {
  try { invocation.code = fuzzMain(invocation.argc, invocation.argv); }
  catch (...) { invocation.error = std::current_exception(); }
}
}

int main(int argc, char **argv) {
  // Match the CLI frontend's 16 MiB execution budget. The finite recursive
  // inference pipeline cannot be fuzzed on Windows' unrelated 1 MiB main stack.
  Invocation invocation{argc, argv};
#ifdef _WIN32
  const uintptr_t handle = _beginthreadex(nullptr, kFrontendStackBytes,
      [](void *opaque) -> unsigned { invoke(*static_cast<Invocation *>(opaque)); return 0; },
      &invocation, 0, nullptr);
  if (!handle) { std::printf("无法创建 fuzz 前端栈\n"); return 1; }
  WaitForSingleObject(reinterpret_cast<HANDLE>(handle), INFINITE);
  CloseHandle(reinterpret_cast<HANDLE>(handle));
#else
  pthread_attr_t attributes;
  if (pthread_attr_init(&attributes)) return 1;
  if (pthread_attr_setstacksize(&attributes, kFrontendStackBytes)) {
    pthread_attr_destroy(&attributes); return 1;
  }
  pthread_t thread;
  const int status = pthread_create(&thread, &attributes,
      [](void *opaque) -> void * { invoke(*static_cast<Invocation *>(opaque)); return nullptr; }, &invocation);
  pthread_attr_destroy(&attributes);
  if (status || pthread_join(thread, nullptr)) return 1;
#endif
  try { if (invocation.error) std::rethrow_exception(invocation.error); }
  catch (const std::exception &error) { std::printf("fuzz host failed: %s\n", error.what()); return 1; }
  return invocation.code;
}
