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
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "thesis/error.h"
#include "thesis/examples.h"
#include "thesis/parser.h"
#include "thesis/run.h"
#include "thesis/source_format.h"

namespace fs = std::filesystem;
using namespace thesis;

namespace {

int failures = 0;

std::string readFile(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void fail(const char *mode, size_t index, const std::string &what, const std::string &source) {
  ++failures;
  std::printf("FAIL %s #%zu: %s\n", mode, index, what.c_str());
  std::ofstream out("build/fuzz-fail.ths", std::ios::binary);
  out << source;
}

void runCheck(const std::string &src, size_t index) {
  try {
    Compiled c = compileFrontend(src, "fuzz.ths");
    const auto examples = collectExampleSpecs(c.program);
    checkBackend(c, examples);
  } catch (const ThesisError &e) {
    if (e.code == DiagCode::None) fail("check", index, "无码诊断: " + e.message, src);
  } catch (const std::exception &e) {
    fail("check", index, std::string("非诊断异常: ") + e.what(), src);
  }
}

void runFormat(const std::string &src, size_t index) {
  try {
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

int main(int argc, char **argv) {
  std::string mode = "both";
  size_t iters = 2000;
  unsigned seed = 1;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--mode" && i + 1 < argc) mode = argv[++i];
    else if (a == "--iters" && i + 1 < argc) iters = std::stoul(argv[++i]);
    else if (a == "--seed" && i + 1 < argc) seed = std::stoul(argv[++i]);
  }

  std::vector<std::string> corpus;
  for (const char *dir : {"../examples", "fixtures"}) {
    std::error_code ec;
    for (const auto &e : fs::recursive_directory_iterator(dir, ec)) {
      if (ec) break;
      if (e.is_regular_file() && e.path().extension() == ".ths") corpus.push_back(readFile(e.path()));
    }
  }
  std::mt19937 rng(seed);
  std::printf("模糊测试 mode=%s iters=%zu seed=%u 语料=%zu\n", mode.c_str(), iters, seed,
              corpus.size());

  for (size_t i = 0; i < iters; ++i) {
    std::string src;
    if (!corpus.empty() && (rng() % 2)) {
      src = mutate(corpus[rng() % corpus.size()], rng);
    } else {
      const size_t len = rng() % 512;
      src.resize(len);
      for (size_t k = 0; k < len; ++k) src[k] = char(rng() % 256);
    }
    if (mode == "check" || mode == "both") runCheck(src, i);
    if (mode == "format" || mode == "both") runFormat(src, i);
  }
  if (failures) {
    std::printf("%d 个失败\n", failures);
    return 1;
  }
  std::printf("%zu 个输入：check/format 都没崩、都有带码诊断\n", iters);
  return 0;
}
