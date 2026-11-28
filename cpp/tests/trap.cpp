// ROADMAP 1.12 端到端：四种陷阱的退出码、stderr 前两行、位置。
//
// 跑真实的可执行文件（需要 clang），所以和其它集成测试一样接收 thesis 路径。
// 内部错误那条由本测试自己 re-exec 成 `--internal-trap` 触发——它是「不该到达」
// 的路径，没有源程序能写出来，但格式和退出码必须是同一套。
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <fstream>
#include <string>
#include <vector>

#include "../runtime/trap.h"
#include "thesis/toolchain.h"

namespace fs = std::filesystem;
using thesis::ProcResult;
using thesis::captureProcess;

namespace {

int failures = 0;
int cases = 0;

void fail(const std::string &what, const ProcResult &r) {
  ++failures;
  std::printf("FAIL %s\n  exit=%d\n  stdout=%s\n  stderr=%s\n", what.c_str(), r.code,
              r.stdoutText.c_str(), r.stderrText.c_str());
}

std::string normalize(std::string s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') continue;
    out.push_back(s[i]);
  }
  return out;
}

bool starts(const std::string &text, const std::string &prefix) {
  return text.rfind(prefix, 0) == 0;
}

void expectTrap(const std::string &label, const std::string &exe, const std::string &file,
                const std::string &firstLine, const std::string &locationNeedle) {
  ++cases;
  ProcResult raw = captureProcess(exe, {"run", file});
  const ProcResult r{normalize(raw.stdoutText), normalize(raw.stderrText), raw.code};
  if (r.code != 70) { fail(label + " 退出码应为 70", r); return; }
  if (!starts(r.stderrText, firstLine)) { fail(label + " 首行不对", r); return; }
  if (!locationNeedle.empty() && r.stderrText.find(locationNeedle) == std::string::npos)
    fail(label + " 缺少位置行「" + locationNeedle + "」", r);
}

const char *kDivZero =
    "fn average(a: Int, b: Int) -> Int\n"
    "  intent \"divide\"\n"
    "  otherwise → a / b\n"
    "\n"
    "fn main(out: Console) -> Unit\n"
    "  intent \"run\"\n"
    "  otherwise → println(out, text_from_int(average(6, 0)))\n";

const char *kStack =
    "fn down(n: Int) -> Int\n"
    "  intent \"recurse\"\n"
    "  when n <= 0 → 0\n"
    "  otherwise → text_len(text_from_int(down(n - 1)))\n"
    "\n"
    "fn main(out: Console) -> Unit\n"
    "  intent \"run\"\n"
    "  otherwise → println(out, text_from_int(down(100000)))\n";

const char *kOom =
    "fn main() -> Unit\n"
    "  intent \"exhaust memory\"\n"
    "  let xs: List<Int> = []\n"
    "  while true\n"
    "    xs = list_append(xs, 1)\n"
    "  otherwise → ()\n";

const char *kMixed =
    "fn boom(x: Int) -> Int\n"
    "  intent \"trap\"\n"
    "  example boom(1) => 1\n"
    "  otherwise → x / 0\n"
    "\n"
    "fn fine(x: Int) -> Int\n"
    "  intent \"fine\"\n"
    "  example fine(1) => 2\n"
    "  otherwise → x + 1\n";

}  // namespace

int main(int argc, char **argv) {
  if (argc >= 2 && std::string(argv[1]) == "--internal-trap") {
    // 子进程模式：把「运行时内部错误」那条路径走一遍。
    thesis_trap("运行时内部错误", nullptr, 0, nullptr);
  }
  if (argc != 2) {
    std::printf("用法: trap_tests <thesis 可执行文件>\n");
    return 2;
  }

  const fs::path dir =
      fs::temp_directory_path() / ("thesis-traps-" + std::to_string(std::random_device{}()));
  std::error_code ec;
  fs::create_directories(dir, ec);
  const auto put = [&](const std::string &name, const char *source) {
    const fs::path path = dir / name;
    std::ofstream out(path, std::ios::binary);
    out << source;
    return path.string();
  };

  const std::string divFile = put("divzero.ths", kDivZero);
  // 产物里嵌的源路径是**相对项目根**的形式（单文件脚本的项目根就是它所在的
  // 目录，于是嵌进去的是文件名）——为的是同一份源码在不同目录 / 不同 checkout
  // 路径下链出逐字节相同的 exe。诊断（`check` 那一层）仍然用调用者给的完整
  // 路径；这里断言的是运行期位置行，所以期望文件名。
  const std::string divShown = fs::path(divFile).filename().string();
  expectTrap("除以零", argv[1], divFile, "thesis: 除以零\n",
             "位置 " + divShown + ":3，函数 average");
  expectTrap("栈溢出", argv[1], put("stack.ths", kStack), "thesis: 栈溢出\n", "函数 down");

#ifdef _WIN32
  _putenv_s("THESIS_MEMORY_LIMIT", "2000000");
#else
  setenv("THESIS_MEMORY_LIMIT", "2000000", 1);
#endif
  expectTrap("内存耗尽", argv[1], put("oom.ths", kOom), "thesis: 内存耗尽\n", "");
#ifdef _WIN32
  _putenv_s("THESIS_MEMORY_LIMIT", "");
#else
  unsetenv("THESIS_MEMORY_LIMIT");
#endif

  ++cases;
  ProcResult rawInternal = captureProcess(argv[0], {"--internal-trap"});
  const ProcResult internal{normalize(rawInternal.stdoutText), normalize(rawInternal.stderrText),
                            rawInternal.code};
  if (internal.code != 70 || !starts(internal.stderrText, "thesis: 运行时内部错误\n") ||
      internal.stderrText.find("位置 运行时内部") == std::string::npos)
    fail("运行时内部错误", internal);

  // 标准②：一个 example 撞陷阱，同一文件其余 example 照常报告。
  ++cases;
  const std::string mixedFile = put("mixed.ths", kMixed);
  ProcResult rawTest = captureProcess(argv[1], {"test", mixedFile});
  const ProcResult test{normalize(rawTest.stdoutText), normalize(rawTest.stderrText), rawTest.code};
  if (test.code == 0 || test.stdoutText.find("boom(1)") == std::string::npos ||
      test.stdoutText.find("thesis: 除以零") == std::string::npos ||
      test.stdoutText.find("ok    fine(1) => 2") == std::string::npos)
    fail("陷阱 example 与兄弟 example 的报告", test);

  fs::remove_all(dir, ec);
  if (failures) {
    std::printf("%d 个失败 / %d 项\n", failures, cases);
    return 1;
  }
  std::printf("陷阱：%d 项（除法/栈/内存/内部）全部符合退出码 70 与格式\n", cases);
  return 0;
}