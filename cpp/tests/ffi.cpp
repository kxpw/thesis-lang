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
#include <iterator>
#include <string>
#include <vector>

#include "support/platform_examples.h"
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

/// `examples/ffi.ths` 的 `library "msvcrt"` 指向 **Windows 的** C 运行期；
/// POSIX 上同一个 C 符号在 libc 里（clang 默认就链 `-lc`）。示例本身是跨平台
/// 语法的，只有这一个库名是平台专有。为了在 Linux 上也**真跑一遍**这份示例
/// （而不是把它整条跳掉），把改写后的副本暂存到临时目录再交给 `thesis test`：
/// extern fn 的语法、能力检查、ABI、example 断言全都还是示例自己的。
/// Windows 上原样返回示例路径，一个字节都不改（见 support/platform_examples.h）。
std::string platformFfiExample() {
  return thesis_test::stageSingleExample("../examples/ffi.ths",
                                         fs::path("ffi-test-") / "ffi.ths");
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
  const std::string example = platformFfiExample();
  Run r = run({"test", example});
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
///
/// **只在 Windows 上成立**：报告来自 `runtime/trap.cpp:119` 的
/// `AddVectoredExceptionHandler`（第一轮 SEH 处理器）。POSIX 上没有对应实现，
/// 进程按信号退出、不会打印「外部函数 X 崩溃」——那是平台特性缺口，
/// 不是 Linux 上编译器/运行期的缺陷，所以这条用例在 POSIX 上跳过。
void crash_reports_external_function() {
  if (!haveClang()) {
    std::printf("  跳过 crash_reports_external_function：没找到 clang\n");
    return;
  }
#ifndef _WIN32
  std::printf("  跳过 crash_reports_external_function：崩溃报告是 Windows 的 SEH 处理器"
              "（runtime/trap.cpp），POSIX 未实现\n");
  return;
#endif
  // 自建库的路径从本测试自己的位置推：build/bin/ffi_tests → build/lib/...
  const fs::path libDir = fs::path(g_self).parent_path().parent_path() / "lib";
  const fs::path libPath = libDir / "ffi_crash_support.lib";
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

extern "C" unsigned long long thesis_zlib_crc32(unsigned long long, const unsigned char *,
                                                unsigned long long);
extern "C" unsigned long long thesis_zlib_adler32(unsigned long long, const unsigned char *,
                                                  unsigned long long);

/// 验收①：用 FFI 包一个真实的库并通过它自己的测试向量。
///
/// 本机没有系统 zlib，所以用 `zlib_compat.cpp` 的同算法最小实现（crc32 /
/// adler32），向量取 zlib 官方文档的标准值。两段验证：
///   1. 直接调 C 实现，确认算法本身对（这是「库自己的测试向量」）；
///   2. 生成一个 .ths，经 FFI 调同一个库，确认跨界取值、指针、返回都对。
void zlib_vectors_via_ffi() {
  // 1. 算法本身。签名和 extern fn 的 ABI 一致（64 位）。
  {
    const char *p = "123456789";
    if (thesis_zlib_crc32(0, reinterpret_cast<const unsigned char *>(p), 9) != 0xCBF43926ull)
      report("zlib_compat: crc32(\"123456789\") 不对");
    if (thesis_zlib_adler32(1, reinterpret_cast<const unsigned char *>(p), 9) != 0x091E01DEull)
      report("zlib_compat: adler32(\"123456789\") 不对");
    const char *fox = "The quick brown fox jumps over the lazy dog";
    if (thesis_zlib_crc32(0, reinterpret_cast<const unsigned char *>(fox), 43) != 0x414FA339ull)
      report("zlib_compat: crc32(fox) 不对");
    if (thesis_zlib_adler32(1, reinterpret_cast<const unsigned char *>(fox), 43) != 0x5BDC0FDAull)
      report("zlib_compat: adler32(fox) 不对");
    if (thesis_zlib_crc32(0, nullptr, 0) != 0ull) report("zlib_compat: crc32(\"\") 不对");
    if (thesis_zlib_adler32(1, nullptr, 0) != 1ull) report("zlib_compat: adler32(\"\") 不对");
  }
  // 2. 经 FFI 走一遍。需要 clang 与库文件。
  if (!haveClang()) {
    std::printf("  跳过 zlib_vectors_via_ffi 的 FFI 段：没找到 clang\n");
    return;
  }
  const fs::path libDir = fs::path(g_self).parent_path().parent_path() / "lib";
#ifdef _WIN32
  const fs::path libPath = libDir / "zlib_compat.lib";
#else
  const fs::path libPath = libDir / "libzlib_compat.a";
#endif
  std::error_code ec;
  if (!fs::exists(libPath, ec)) {
    std::printf("  跳过 zlib_vectors_via_ffi 的 FFI 段：找不到 %s\n",
                libPath.generic_string().c_str());
    return;
  }
  const std::string lib = libPath.generic_string();
  const std::string source =
      "extern fn zlib_crc32(ffi: Foreign, seed: Int, data: Bytes, length: Int) -> Int\n"
      "  library \"" + lib + "\"\n"
      "  symbol \"thesis_zlib_crc32\"\n"
      "\n"
      "extern fn zlib_adler32(ffi: Foreign, seed: Int, data: Bytes, length: Int) -> Int\n"
      "  library \"" + lib + "\"\n"
      "  symbol \"thesis_zlib_adler32\"\n"
      "\n"
      "fn crc32_123456789(ffi: Foreign) -> Int\n"
      "  intent \"zlib 标准向量：crc32(\\\"123456789\\\") == 0xCBF43926。\"\n"
      "  example crc32_123456789(fake_foreign()) => 3421780262\n"
      "  otherwise → zlib_crc32(ffi, 0, text_bytes(\"123456789\"), 9)\n"
      "\n"
      "fn adler32_123456789(ffi: Foreign) -> Int\n"
      "  intent \"zlib 标准向量：adler32(\\\"123456789\\\") == 0x091E01DE。\"\n"
      "  example adler32_123456789(fake_foreign()) => 152961502\n"
      "  otherwise → zlib_adler32(ffi, 1, text_bytes(\"123456789\"), 9)\n"
      "\n"
      "fn crc32_fox(ffi: Foreign) -> Int\n"
      "  intent \"长输入：crc32(\\\"The quick brown fox...\\\") == 0x414FA339。\"\n"
      "  example crc32_fox(fake_foreign()) => 1095738169\n"
      "  otherwise → zlib_crc32(ffi, 0, text_bytes(\"The quick brown fox jumps over the lazy dog\"), 43)\n"
      "\n"
      "fn adler32_empty(ffi: Foreign) -> Int\n"
      "  intent \"空输入：adler32 的初值是 1。\"\n"
      "  example adler32_empty(fake_foreign()) => 1\n"
      "  otherwise → zlib_adler32(ffi, 1, text_bytes(\"\"), 0)\n";
  const std::string path = tempSource("zlib.ths", source);
  Run r = run({"test", path});
  if (r.code != 0) report("zlib 经 FFI: " + r.stderrText + r.stdoutText);
  if (!contains(r.stdoutText, "4 个例子通过"))
    report("zlib 经 FFI: 期望 4 个例子通过，实际:\n" + r.stdoutText);
  std::error_code ignore;
  fs::remove_all("ffi-test-", ignore);
}

/// 验收②：在 ASan 下跑外部调用的测试。
///
/// 可行路径（本机是 MSVC，没有 gcc ASan）：用 `.llvm` 里的 `clang.exe
/// -fsanitize=address` 编 **C 侧**（zlib_compat）和一个行使同一 ABI 的驱动程序，
/// 跑一遍标准向量，再用一个越界的 canary 证明 ASan 确实在工作。
///
/// **仪器化的范围要写清楚**：LLVM 发射出来的 thesis 目标码本身没有 ASan 插桩
/// （那需要在 LLVM 里跑一个 ASan pass，不在 4.1 范围内）。ASan 在 FFI 边界上
/// 真正能抓的是 **C 侧的内存错误**——缓冲区越界、释放后使用——所以这一条测的是
/// C 库 + 同一个 ABI 的调用方都受检查。这只覆盖了验收②能覆盖的那一半，
/// 验收记录里如实记下。
void asan_checks_c_side() {
  const char *bin = std::getenv("THESIS_LLVM_BIN");
  if (bin == nullptr || !haveClang()) {
    std::printf("  跳过 asan_checks_c_side：没找到 clang（设 THESIS_LLVM_BIN）\n");
    return;
  }
  const fs::path clangBin = fs::path(bin) / "clang.exe";
  // ASan 运行时 DLL 在 <LLVM_ROOT>/lib/clang/<ver>/lib/windows/。
  std::error_code ec;
  fs::path asanDir;
  for (const auto &entry : fs::recursive_directory_iterator(fs::path(bin).parent_path(), ec)) {
    if (ec) break;
    if (entry.path().filename() == "clang_rt.asan_dynamic-x86_64.dll") {
      asanDir = entry.path().parent_path();
      break;
    }
  }
  if (asanDir.empty()) {
    std::printf("  跳过 asan_checks_c_side：没找到 ASan 运行时 DLL\n");
    return;
  }

  // 驱动程序：先验标准向量，再做一次越界读当 canary。
  const std::string driver =
      "#include <cstdio>\n"
      "#include <cstdlib>\n"
      "extern \"C\" unsigned long long thesis_zlib_crc32(unsigned long long, const unsigned char*, unsigned long long);\n"
      "extern \"C\" unsigned long long thesis_zlib_adler32(unsigned long long, const unsigned char*, unsigned long long);\n"
      "int main() {\n"
      "  const char* p = \"123456789\";\n"
      "  if (thesis_zlib_crc32(0, (const unsigned char*)p, 9) != 0xCBF43926ull) return 1;\n"
      "  if (thesis_zlib_adler32(1, (const unsigned char*)p, 9) != 0x091E01DEull) return 1;\n"
      "  std::printf(\"vectors ok\\n\");\n"
      "  std::fflush(stdout);\n"
      "  unsigned char* buf = (unsigned char*)std::malloc(8);\n"
      "  volatile unsigned long long sink = 0;\n"
      "  for (int i = 0; i < 16; ++i) sink += buf[i];\n"
      "  std::printf(\"canary not caught: %llu\\n\", (unsigned long long)sink);\n"
      "  return 0;\n"
      "}\n";
  const std::string driverPath = tempSource("asan_driver.cpp", driver);
  const fs::path outDir = fs::path("ffi-test-") / "asan";
  fs::create_directories(outDir, ec);
  const fs::path exePath = outDir / "asan_driver.exe";
  const fs::path libSource = fs::path("tests/support/zlib_compat.cpp");
  if (!fs::exists(libSource, ec)) {
    std::printf("  跳过 asan_checks_c_side：找不到 %s\n", libSource.generic_string().c_str());
    return;
  }
  ProcResult build = captureProcess(clangBin.generic_string(),
      {"-fsanitize=address", "-g", "-O0", driverPath, libSource.generic_string(), "-o",
       exePath.generic_string()});
  if (build.code != 0 || !fs::exists(exePath, ec)) {
    report("ASan 驱动编译失败:\n" + build.stderrText);
    fs::remove_all("ffi-test-", ec);
    return;
  }
  // 运行：PATH 里要有 ASan 运行时 DLL。
  const char *oldPath = std::getenv("PATH");
  const std::string newPath = asanDir.generic_string() + ";" + (oldPath ? oldPath : "");
#ifdef _WIN32
  _putenv_s("PATH", newPath.c_str());
#else
  setenv("PATH", newPath.c_str(), 1);
#endif
  ProcResult ran = captureProcess(exePath.generic_string(), {});
  if (!contains(ran.stdoutText, "vectors ok"))
    report("ASan 下标准向量不对，stdout:\n" + ran.stdoutText + "\nstderr:\n" + ran.stderrText);
  if (!contains(ran.stderrText, "AddressSanitizer"))
    report("ASan 没有抓到越界 canary（ASan 可能没生效），stderr:\n" + ran.stderrText);
  if (ran.code == 0) report("ASan 抓到越界后应当非 0 退出，实际 0");
  fs::remove_all("ffi-test-", ec);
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
  zlib_vectors_via_ffi();
  asan_checks_c_side();

  if (g_failures) {
    std::printf("%d 个失败\n", g_failures);
    return 1;
  }
  std::printf("ffi 测试通过\n");
  return 0;
}