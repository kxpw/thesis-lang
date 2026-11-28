// 可观测（ROADMAP-DETAIL 6.5）的端到端验收。
//
// 三件事，各自独立：
//   ① 陷阱（除零）带三层 thesis 函数栈：`消息 / 位置 / 调用` 三段，帧上带文件:行；
//   ② 未处理的 `Err` 到达 `main` 时同样带三层栈，且退出码仍是 1（不是 70）；
//   ③ 日志/指标/追踪的库示例在假能力上全部通过，且 `--error-format=json`
//      的诊断 schema 与运行期输出都没有被这次改动碰过。
//
// 帧表是运行期行为（`cpp/runtime/trap.cpp`），不依赖 LLVM 调试信息，所以
// MSVC Release 下也必须是这个样子——这正是 4.6 当年没做的第三行。
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

namespace fs = std::filesystem;
using thesis::ProcResult;
using thesis::captureProcess;

namespace {

int failures = 0;
int cases = 0;

void fail(const std::string &what, const ProcResult &r) {
  ++failures;
  std::printf("FAIL %s\n  exit=%lld\n  stdout=%s\n  stderr=%s\n", what.c_str(),
              static_cast<long long>(r.code), r.stdoutText.c_str(), r.stderrText.c_str());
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

bool contains(const std::string &text, const std::string &needle) {
  return text.find(needle) != std::string::npos;
}

/// 数一数 stderr 里有多少行是「帧」：形如 `    在 <文件>:<行>，函数 <名字>`。
int frameLines(const std::string &stderrText) {
  int count = 0;
  size_t pos = 0;
  while (pos < stderrText.size()) {
    size_t end = stderrText.find('\n', pos);
    if (end == std::string::npos) end = stderrText.size();
    const std::string line = stderrText.substr(pos, end - pos);
    pos = end + 1;
    if (line.rfind("    在 ", 0) == 0 && contains(line, "，函数 ")) ++count;
  }
  return count;
}

/// 调用链那一行（`  调用  a ← b ← c`）。
std::string chainLine(const std::string &stderrText) {
  size_t pos = 0;
  while (pos < stderrText.size()) {
    size_t end = stderrText.find('\n', pos);
    if (end == std::string::npos) end = stderrText.size();
    const std::string line = stderrText.substr(pos, end - pos);
    pos = end + 1;
    if (line.rfind("  调用  ", 0) == 0) return line;
  }
  return {};
}

const char *kTrapChain =
    "fn inner(x: Int) -> Int\n"
    "  intent \"boom here\"\n"
    "  otherwise → x / 0\n"
    "\n"
    "fn middle(x: Int) -> Int\n"
    "  intent \"call inner\"\n"
    "  otherwise → inner(x) + 1\n"
    "\n"
    "fn main(out: Console) -> Unit\n"
    "  intent \"run\"\n"
    "  otherwise → println(out, text_from_int(middle(4)))\n";

const char *kErrChain =
    "enum Boom\n"
    "  Bad(layer: Int)\n"
    "\n"
    "fn inner(n: Int) -> Result<Int, Boom>\n"
    "  intent \"fail here\"\n"
    "  otherwise → Err(Boom.Bad(n))\n"
    "\n"
    "fn middle(n: Int) -> Result<Int, Boom>\n"
    "  intent \"pass through\"\n"
    "  otherwise → inner(n)\n"
    "\n"
    "fn main() -> Result<Unit, Boom>\n"
    "  intent \"unhandled\"\n"
    "  otherwise → match middle(1)\n"
    "    Result.Err(e) → Err(e)\n"
    "    Result.Ok(v) → Ok(())\n";

const char *kBadJson = "fn broken( -> Int\n  otherwise → 1\n";

/// 运行期帧里显示的源路径。
///
/// 产物里嵌的是**相对项目根**的源路径（单文件脚本没有项目根，退回文件名）——
/// 这是「同一份源码在不同目录 / 不同 checkout 路径下链接出逐字节相同的产物」
/// 的前提。编译期诊断（`check` 那一层）仍然用调用者给的完整路径，不受影响。
std::string shownFile(const std::string &file) { return fs::path(file).filename().string(); }

void expectTrapChain(const std::string &exe, const std::string &file) {
  ++cases;
  ProcResult raw = captureProcess(exe, {"run", file});
  const ProcResult r{normalize(raw.stdoutText), normalize(raw.stderrText), raw.code};
  const std::string shown = shownFile(file);
  if (r.code != 70) { fail("陷阱链：退出码应为 70", r); return; }
  if (!starts(r.stderrText, "thesis: 除以零\n")) { fail("陷阱链：首行不对", r); return; }
  if (!contains(r.stderrText, "  位置 " + shown + ":3，函数 inner")) {
    fail("陷阱链：位置行应指向缺陷那一层", r);
    return;
  }
  const std::string chain = chainLine(r.stderrText);
  if (!contains(chain, "inner ← middle ← main")) {
    fail("陷阱链：调用行应为 inner ← middle ← main，实际「" + chain + "」", r);
    return;
  }
  if (frameLines(r.stderrText) < 3) {
    fail("陷阱链：帧少于三层", r);
    return;
  }
  // 至少有一帧带 middle 的调用点行号（文件:行 + 函数名都要有）。
  if (!contains(r.stderrText, shown + ":7，函数 middle")) {
    fail("陷阱链：middle 的帧没有带上调用点行号", r);
    return;
  }
}

void expectErrChain(const std::string &exe, const std::string &file) {
  ++cases;
  ProcResult raw = captureProcess(exe, {"run", file});
  const ProcResult r{normalize(raw.stdoutText), normalize(raw.stderrText), raw.code};
  const std::string shown = shownFile(file);
  // 退出码仍必须是 1：加调用链不能把 Err 抬成陷阱（70）。
  if (r.code != 1) { fail("Err 链：退出码应为 1", r); return; }
  if (!starts(r.stderrText, "Boom.Bad(1)\n")) {
    fail("Err 链：第一行应仍是渲染后的错误值", r);
    return;
  }
  const std::string chain = chainLine(r.stderrText);
  if (!contains(chain, "inner ← middle ← main")) {
    fail("Err 链：调用行应为 inner ← middle ← main，实际「" + chain + "」", r);
    return;
  }
  if (frameLines(r.stderrText) < 3) { fail("Err 链：帧少于三层", r); return; }
  if (!contains(r.stderrText, shown + ":6，函数 inner")) {
    fail("Err 链：最内层帧应指向构造 Err 的那一行", r);
  }
}

void expectExamplesLog(const std::string &exe) {
  ++cases;
  ProcResult raw = captureProcess(exe, {"test", "../examples/log.ths"});
  const ProcResult r{normalize(raw.stdoutText), normalize(raw.stderrText), raw.code};
  if (r.code != 0) { fail("日志示例：退出码应为 0", r); return; }
  if (!contains(r.stdoutText, "12 个例子通过")) {
    fail("日志示例：应有 12 条 example 全部通过", r);
    return;
  }
  if (!contains(r.stdoutText, "ok    fake_observation_demo(fake_fs(), fake_clock(41)) => true")) {
    fail("日志示例：假能力上的写→读回验收没有出现", r);
  }
}

void expectJsonDiagnosticsUnchanged(const std::string &exe, const std::string &file) {
  ++cases;
  ProcResult raw = captureProcess(exe, {"check", "--error-format=json", file});
  const ProcResult r{normalize(raw.stdoutText), normalize(raw.stderrText), raw.code};
  if (r.code == 0) { fail("错误文件应被拒绝", r); return; }
  if (!contains(r.stderrText, "\"level\":\"error\"") || !contains(r.stderrText, "\"code\":")) {
    fail("--error-format=json 的 schema 变了", r);
    return;
  }
  if (contains(r.stderrText, "调用  ") || contains(r.stderrText, "，函数 ")) {
    fail("编译诊断里不该出现运行期调用链", r);
  }
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::printf("用法: observability_tests <thesis 可执行文件>\n");
    return 2;
  }
  const std::string exe = argv[1];
  const fs::path dir =
      fs::temp_directory_path() / ("thesis-observability-" + std::to_string(std::random_device{}()));
  std::error_code ec;
  fs::create_directories(dir, ec);
  const auto put = [&](const std::string &name, const char *source) {
    const fs::path path = dir / name;
    std::ofstream out(path, std::ios::binary);
    out << source;
    return path.string();
  };

  expectTrapChain(exe, put("trap3.ths", kTrapChain));
  expectErrChain(exe, put("err3.ths", kErrChain));
  expectExamplesLog(exe);
  expectJsonDiagnosticsUnchanged(exe, put("bad.ths", kBadJson));

  fs::remove_all(dir, ec);
  if (failures != 0) {
    std::printf("%d 个失败 / %d 项\n", failures, cases);
    return 1;
  }
  std::printf("可观测：%d 项（陷阱链 / Err 链 / 日志示例 / JSON 诊断）全部通过\n", cases);
  return 0;
}
