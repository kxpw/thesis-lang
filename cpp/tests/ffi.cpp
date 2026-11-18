// 4.1 调 C 库的验收测试（ROADMAP-DETAIL §4.1 的四条标准）。
//
// 这一层直接跑真正的 `thesis` 可执行文件：
//   ① 用 FFI 包一个真实的库并通过它自己的测试向量（`examples/ffi.ths` 的 strlen；
//      zlib 的 crc32/adler32 在 `cpp/tests/support/zlib_compat.c`，归 ffi_zlib 目标）；
//   ② ASan 下的外部调用测试归 `ffi_asan` 目标（用 .llvm 里的 clang 编）；
//   ③ 外部函数里崩溃时，报告里写明是哪个外部函数；
//   ④ 没有 `Foreign` 形参的函数里调外部函数是编译错误。
//
// 和 `golden.cpp` 的分工：那边钉诊断文本，这边钉「四件事」——check 拒绝、
// JSON 带预期码、short 带同一个码、test 同样拒绝，以及 T0467 的链接期诊断。

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

namespace fs = std::filesystem;

namespace {

using thesis::ProcResult;
using thesis::captureProcess;

std::string g_exe;
std::string g_self;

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

Run run(const std::vector<std::string> &args) {
  std::vector<std::string> full;
  full.push_back(g_exe);
  for (const std::string &a : args) full.push_back(a);
  ProcResult r = captureProcess(full[0], std::vector<std::string>(full.begin() + 1, full.end()));
  Run out;
  out.stdoutText = normalize(r.stdoutText);
  out.stderrText = normalize(r.stderrText);
  out.code = r.code;
  return out;
}

bool contains(const std::string &hay, const std::string &needle) {
  return hay.find(needle) != std::string::npos;
}

int g_failures = 0;

void report(const std::string &what) {
  ++g_failures;
  std::printf("  FAIL %s\n    %s\n", what.c_str(), what.c_str());
}

/// clang 在 PATH 或 THESIS_LLVM_BIN 里。没有就跳过需要链接的用例。
bool haveClang() {
  if (const char *env = std::getenv("THESIS_LLVM_BIN")) {
    std::string name = std::string(env) + "/clang";
#ifdef _WIN32
    name += ".exe";
#endif
    if (FILE *probe = std::fopen(name.c_str(), "rb")) {
      std::fclose(probe);
      return true;
    }
  }
#ifdef _WIN32
  return captureProcess("where", {"clang"}).code == 0;
#else
  return captureProcess("which", {"clang"}).code == 0;
#endif
}

/// 写一个临时 .ths 文件，返回路径。用完删。
std::string tempSource(const std::string &name, const std::string &text) {
  const fs::path path = fs::path("ffi-test-") / name;
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  return path.generic_string();
}

/// 标准④：没有 `Foreign` 形参的函数里调外部函数是编译错误。
void foreign_call_requires_capability() {
  // 三个反例夹具（`fixtures/phase4/`），每个断言四件事。
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"phase4/err-foreign-first-param.ths", "T0464"},
      {"phase4/err-foreign-type.ths", "T0465"},
      {"phase4/err-foreign-call.ths", "T0466"},
  };
  for (const auto &[file, code] : cases) {
    // 1. check 拒绝
    Run human = run({"check", "fixtures/" + file});
    if (human.code == 0) report(file + ": check 应该拒绝它");
    // 2. JSON 带预期码
    Run json = run({"check", "--error-format=json", "fixtures/" + file});
    if (json.code == 0 || !contains(json.stderrText, "\"code\":\"" + code + "\""))
      report(file + ": JSON 诊断没有带码 " + code + "，stderr:\n" + json.stderrText);
    // 3. short 带同一个码
    Run shortForm = run({"check", "--error-format=short", "fixtures/" + file});
    if (shortForm.code == 0 || !contains(shortForm.stderrText, "error[" + code + "]"))
      report(file + ": short 格式没有带码 " + code + "，stderr:\n" + shortForm.stderrText);
    // 4. test 同样拒绝
    Run tested = run({"test", "fixtures/" + file});
    if (tested.code == 0) report(file + ": check 拒绝了，test 却通过了");
  }
}

/// 标准①：用 FFI 包真实库并通过它自己的测试向量。
/// 这里跑 `examples/ffi.ths`（strlen，2 条 example）。
void ffi_example_passes() {
  if (!haveClang()) {
    std::printf("  跳过 ffi_example_passes：没找到 clang\n");
    return;
  }
  Run r = run({"test", "../examples/ffi.ths"});
  if (r.code != 0) report("examples/ffi.ths: " + r.stderrText + r.stdoutText);
  if (!contains(r.stdoutText, "2 个例子通过"))
    report("examples/ffi.ths: 期望 2 个例子通过，实际:\n" + r.stdoutText);
}

/// T0467：找不到库时给带码的诊断，而不是把链接器的英文原样甩出去。
void missing_library_is_reported() {
  if (!haveClang()) {
    std::printf("  跳过 missing_library_is_reported：没找到 clang\n");
    return;
  }
  const std::string source =
      "extern fn bogus(ffi: Foreign, x: Int) -> Int\n"
      "  library \"thesis_no_such_library_xyz\"\n"
      "  symbol \"thesis_no_such_symbol_xyz\"\n"
      "\n"
      "fn main(ffi: Foreign) -> Unit\n"
      "  intent \"只为触发链接期的库缺失诊断。\"\n"
      "  otherwise → ()\n";
  const std::string path = tempSource("missing.ths", source);
  // 用 short 格式读码：human 格式只印原因、不印码（和所有诊断一致）。
  Run r = run({"run", "--error-format=short", path});
  if (!contains(r.stderrText, "error[T0467]"))
    report("缺失库没有报 T0467，stderr:\n" + r.stderrText);
  if (!contains(r.stderrText, "thesis_no_such_library_xyz"))
    report("T0467 没有点名缺失的库，stderr:\n" + r.stderrText);
  std::error_code ec;
  fs::remove_all("ffi-test-", ec);
}

/// 验收③：外部函数里崩溃时，报告里写明是哪个外部函数。
void crash_reports_external_function() {
  if (!haveClang()) {
    std::printf("  跳过 crash_reports_external_function：没找到 clang\n");
    return;
  }
  // 自建库的路径从本测试自己的位置推：build/bin/ffi_tests → build/lib/...
  const fs::path libDir = fs::path(g_self).parent_path().parent_path() / "lib";
#ifdef _WIN32
  const fs::path libPath = libDir / "ffi_crash_support.lib";
#else
  const fs::path libPath = libDir / "libffi_crash_support.a";
#endif
  std::error_code ec;
  if (!fs::exists(libPath, ec)) {
    std::printf("  跳过 crash_reports_external_function：找不到 %s\n",
                libPath.generic_string().c_str());
    return;
  }
  const std::string source =
      "extern fn crash(ffi: Foreign, x: Int) -> Int\n"
      "  library \"" + libPath.generic_string() + "\"\n"
      "  symbol \"thesis_ffi_crash\"\n"
      "\n"
      "fn main(ffi: Foreign) -> Unit\n"
      "  intent \"故意触发外部函数崩溃。\"\n"
      "  let r = crash(ffi, 1)\n"
      "  otherwise → ()\n";
  const std::string path = tempSource("crash.ths", source);
  Run r = run({"run", path});
  if (r.code == 0) report("crash: 期望非 0 退出码，实际 0");
  if (!contains(r.stderrText, "外部函数 thesis_ffi_crash 崩溃"))
    report("crash: 报告没有点名外部函数，stderr:\n" + r.stderrText);
  std::error_code ignore;
  fs::remove_all("ffi-test-", ignore);
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::printf("用法: ffi_tests <thesis 可执行文件路径>\n");
    return 2;
  }
  g_exe = argv[1];
  if (argc > 0) g_self = argv[0];

  foreign_call_requires_capability();
  ffi_example_passes();
  missing_library_is_reported();
  crash_reports_external_function();

  if (g_failures) {
    std::printf("%d 个失败\n", g_failures);
    return 1;
  }
  std::printf("ffi 测试通过\n");
  return 0;
}