// ForeignHandle 垂直切片（specs/foreign-handle-design.md）的端到端测试。
//
// 这一层跑真的 `thesis` 可执行文件，覆盖：
//   ① 创建 → 传回 → 使用 → 释放（examples/foreign_handle.ths 的 2 条 example，
//      以及 cpp/tests/support/ffi_handle_support.cpp 生成的自建库用例）；
//   ② 句柄作为返回类型、作为形参透传、以及同一个句柄在两次调用之间仍是同一个指针；
//   ③ 非法位置被拒：T0479（签名没 Foreign）、T0480（枚举字段）、T0481（打印）、
//      T0411（比较）；
//   ④ 不调用 free 的泄漏**不在本切片断言范围**——设计稿 §6 写明了理由。
//
// 和 `ffi_tests` 的分工：那边钉 4.1 的四条验收；这边钉句柄这一条口子。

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

std::string tempSource(const std::string &name, const std::string &text) {
  const fs::path path = fs::path("ffi-handle-test-") / name;
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  return path.generic_string();
}

/// `examples/foreign_handle.ths` 的三个 extern fn 走 **Windows 的** C 运行期
/// （`library "msvcrt"`）；POSIX 上同样的符号在 libc 里（clang 默认链），而
/// MSVC 的 `_strdup` 在 POSIX 叫 `strdup`。为了在 Linux 上也真跑一遍这份示例，
/// 把改写后的副本暂存到临时目录再交给 `thesis test`，其余字节（句柄语义、
/// example 断言）一个不动。Windows 上原样返回示例路径
/// （见 support/platform_examples.h）。
std::string platformHandleExample() {
  return thesis_test::stageSingleExample(
      "../examples/foreign_handle.ths",
      fs::path("ffi-handle-test-") / "foreign_handle.ths");
}

/// 自建库的路径从本测试自己的位置推：build/bin/ffi_handle_tests → build/lib/...
std::string supportLibrary() {
  const fs::path libDir = fs::path(g_self).parent_path().parent_path() / "lib";
#ifdef _WIN32
  const fs::path libPath = libDir / "ffi_handle_support.lib";
#else
  const fs::path libPath = libDir / "libffi_handle_support.a";
#endif
  std::error_code ec;
  if (!fs::exists(libPath, ec)) return std::string();
  return libPath.generic_string();
}

/// ①/②：创建 → 使用 → 释放；返回类型、形参透传、同一指针。
void handle_round_trip_and_passthrough() {
  if (!haveClang()) {
    std::printf("  跳过 handle_round_trip_and_passthrough：没找到 clang\n");
    return;
  }
  const std::string lib = supportLibrary();
  if (lib.empty()) {
    std::printf("  跳过 handle_round_trip_and_passthrough：找不到 ffi_handle_support 库\n");
    return;
  }
  const std::string source =
      "extern fn fh_new(ffi: Foreign, s: Text) -> ForeignHandle\n"
      "  library \"" + lib + "\"\n"
      "  symbol \"thesis_fh_new\"\n"
      "\n"
      "extern fn fh_len(ffi: Foreign, h: ForeignHandle) -> Int\n"
      "  library \"" + lib + "\"\n"
      "  symbol \"thesis_fh_len\"\n"
      "\n"
      "extern fn fh_char(ffi: Foreign, h: ForeignHandle, i: Int) -> Int\n"
      "  library \"" + lib + "\"\n"
      "  symbol \"thesis_fh_char\"\n"
      "\n"
      "extern fn fh_identity(ffi: Foreign, h: ForeignHandle) -> Int\n"
      "  library \"" + lib + "\"\n"
      "  symbol \"thesis_fh_identity\"\n"
      "\n"
      "extern fn fh_free(ffi: Foreign, h: ForeignHandle) -> Unit\n"
      "  library \"" + lib + "\"\n"
      "  symbol \"thesis_fh_free\"\n"
      "\n"
      "fn dup_handle(ffi: Foreign, s: Text) -> ForeignHandle\n"
      "  intent \"把 C 侧分配的句柄作为返回值交给调用方。\"\n"
      "  otherwise → fh_new(ffi, s)\n"
      "\n"
      "fn round_trip(ffi: Foreign, s: Text) -> Int\n"
      "  intent \"创建句柄、量长度、释放，返回长度。\"\n"
      "  example round_trip(fake_foreign(), \"hello\") => 5\n"
      "  example round_trip(fake_foreign(), \"\") => 0\n"
      "  let h = fh_new(ffi, s)\n"
      "  let n = fh_len(ffi, h)\n"
      "  fh_free(ffi, h)\n"
      "  otherwise → n\n"
      "\n"
      "fn round_trip_via_return(ffi: Foreign, s: Text) -> Int\n"
      "  intent \"句柄作为返回值穿过一层普通函数，再传回 C 侧使用和释放。\"\n"
      "  example round_trip_via_return(fake_foreign(), \"abc\") => 3\n"
      "  let h = dup_handle(ffi, s)\n"
      "  let n = fh_len(ffi, h)\n"
      "  fh_free(ffi, h)\n"
      "  otherwise → n\n"
      "\n"
      "fn same_handle(ffi: Foreign, s: Text) -> Bool\n"
      "  intent \"同一个句柄在两次 extern 调用之间仍是同一个指针。\"\n"
      "  example same_handle(fake_foreign(), \"xy\") => true\n"
      "  let h = fh_new(ffi, s)\n"
      "  let a = fh_identity(ffi, h)\n"
      "  let b = fh_identity(ffi, h)\n"
      "  fh_free(ffi, h)\n"
      "  otherwise → a == b\n"
      "\n"
      "fn first_char(ffi: Foreign, s: Text) -> Int\n"
      "  intent \"句柄传回去读第 0 个字节，证明它指向原来的内容。\"\n"
      "  example first_char(fake_foreign(), \"A\") => 65\n"
      "  let h = fh_new(ffi, s)\n"
      "  let c = fh_char(ffi, h, 0)\n"
      "  fh_free(ffi, h)\n"
      "  otherwise → c\n";
  const std::string path = tempSource("handle.ths", source);
  Run r = run({"test", path});
  if (r.code != 0) report("句柄往返经 C 库: " + r.stderrText + r.stdoutText);
  if (!contains(r.stdoutText, "5 个例子通过"))
    report("句柄往返经 C 库: 期望 5 个例子通过，实际:\n" + r.stdoutText);
  std::error_code ec;
  fs::remove_all("ffi-handle-test-", ec);
}

/// ①：examples/foreign_handle.ths 必须能过 `thesis test`。
void example_passes() {
  if (!haveClang()) {
    std::printf("  跳过 example_passes：没找到 clang\n");
    return;
  }
  const std::string example = platformHandleExample();
  Run r = run({"test", example});
  if (r.code != 0) report("examples/foreign_handle.ths: " + r.stderrText + r.stdoutText);
  if (!contains(r.stdoutText, "2 个例子通过"))
    report("examples/foreign_handle.ths: 期望 2 个例子通过，实际:\n" + r.stdoutText);
}

/// ③：非法位置被拒。三条新码 + 既有 T0411（比较）。
void misplaced_handles_are_rejected() {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"err-foreign-handle-cap.ths", "T0479"},
      {"err-foreign-handle-field.ths", "T0480"},
      {"err-foreign-handle-print.ths", "T0481"},
  };
  for (const auto &[file, code] : cases) {
    Run human = run({"check", "fixtures/" + file});
    if (human.code == 0) report(file + ": check 应该拒绝它");
    Run json = run({"check", "--error-format=json", "fixtures/" + file});
    if (json.code == 0 || !contains(json.stderrText, "\"code\":\"" + code + "\""))
      report(file + ": JSON 诊断没有带码 " + code + "，stderr:\n" + json.stderrText);
    Run shortForm = run({"check", "--error-format=short", "fixtures/" + file});
    if (shortForm.code == 0 || !contains(shortForm.stderrText, "error[" + code + "]"))
      report(file + ": short 格式没有带码 " + code + "，stderr:\n" + shortForm.stderrText);
    Run tested = run({"test", "fixtures/" + file});
    if (tested.code == 0) report(file + ": check 拒绝了，test 却通过了");
  }

  // 比较：`h == h` 是身份比较，语言不提供（既有 T0411）。
  const std::string source =
      "extern fn fh_new(ffi: Foreign, s: Text) -> ForeignHandle\n"
      "  library \"msvcrt\"\n"
      "  symbol \"_strdup\"\n"
      "\n"
      "fn same(ffi: Foreign, s: Text) -> Bool\n"
      "  intent \"句柄不能比较。\"\n"
      "  let h = fh_new(ffi, s)\n"
      "  otherwise → h == h\n";
  const std::string path = tempSource("equal.ths", source);
  Run eq = run({"check", "--error-format=short", path});
  if (eq.code == 0 || !contains(eq.stderrText, "error[T0411]"))
    report("句柄比较没有报 T0411，stderr:\n" + eq.stderrText);
  std::error_code ec;
  fs::remove_all("ffi-handle-test-", ec);
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::printf("用法: ffi_handle_tests <thesis 可执行文件路径>\n");
    return 2;
  }
  g_exe = argv[1];
  g_self = argv[0];

  handle_round_trip_and_passthrough();
  example_passes();
  misplaced_handles_are_rejected();

  if (g_failures) {
    std::printf("%d 个失败\n", g_failures);
    return 1;
  }
  std::printf("foreign handle 测试通过\n");
  return 0;
}
