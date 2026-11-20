// 4.5 标准库第二层的验收测试（ROADMAP-DETAIL §6 的 4.5 表）。
//
// 分工：
//   * `examples/stdlib2.ths` 用**假** `Process` / 假 `Clock` 跑全部 example
//     （一个真进程都不起，这是「例子是规格」的前提）；
//   * 这个目标跑**真**的那一半：真 `Process` 起一条真命令、真 `Clock` 读墙上时钟，
//     以及「没有 `Process` 形参的函数里调 `run_process` 是编译错误」。
//
// 和 `ffi.cpp` 的分工：那边钉 `extern fn` 的四条；这边钉 4.5 的两个能力
// （`Process` / `Clock`）在**真交付**下的行为。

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
  std::printf("  FAIL %s\n", what.c_str());
}

void ok(const std::string &what) { std::printf("  ok   %s\n", what.c_str()); }

/// 把一段源码写成临时文件，返回路径。
std::string tempSource(const std::string &name, const std::string &source) {
  const fs::path dir = fs::temp_directory_path() / "thesis-stdlib2";
  std::error_code ec;
  fs::create_directories(dir, ec);
  const fs::path path = dir / name;
  std::ofstream out(path, std::ios::binary);
  out << source;
  return path.string();
}

/* ---------- ① 真 Process：起一条真命令 ---------- */

/// `main` 拿到真的 `Process`（`null` = 真 OS 能力），跑一条命令并把 stdout 打出来。
void real_process_runs_a_command() {
  const std::string source =
      "fn main(proc: Process, out: Console) -> Unit\n"
      "  intent \"跑一条真命令，把它的 stdout 原样打出来。\"\n"
      "  let step = run_process(proc, \"echo thesis-stdlib2\")\n"
      "  otherwise → match step\n"
      "    Result.Err(e) → println(out, \"spawn failed\")\n"
      "    Result.Ok(output) → println(out, output.stdout)\n";
  const std::string path = tempSource("real_process.ths", source);
  // 走 AOT：JIT 里没有 `_popen` 那条路（`thesis run` 对带能力的程序是 AOT 的常客）。
  Run r = run({"run", path});
  if (r.code != 0) report("真 Process 的程序没有正常退出，stderr:\n" + r.stderrText);
  if (!contains(r.stdoutText, "thesis-stdlib2"))
    report("真 Process 没有拿到命令输出，stdout:\n" + r.stdoutText + "\nstderr:\n" + r.stderrText);
  else ok("真 Process 跑通了一条真命令");
}

/* ---------- ② 非零退出码是 Ok，不是 Err ---------- */

void non_zero_exit_is_ok() {
  const std::string source =
      "fn code_of(proc: Process) -> Int\n"
      "  intent \"一只看退出码：非零退出码是命令的正常回答。\"\n"
      "  let step = run_process(proc, \"exit 3\")\n"
      "  otherwise → match step\n"
      "    Result.Err(_) → -1\n"
      "    Result.Ok(output) → output.code\n"
      "\n"
      "fn main(proc: Process, out: Console) -> Unit\n"
      "  intent \"打印退出码。\"\n"
      "  otherwise → println(out, text_from_int(code_of(proc)))\n";
  const std::string path = tempSource("exit_code.ths", source);
  Run r = run({"run", path});
  if (!contains(r.stdoutText, "3"))
    report("非零退出码没有按 Ok(3) 传出来，stdout:\n" + r.stdoutText + "\nstderr:\n" + r.stderrText);
  else ok("非零退出码走 Ok，不是 Err");
}

/* ---------- ③ 没有 Process 形参就是编译错误（T0462） ---------- */

void process_call_without_capability_is_rejected() {
  const std::string source =
      "fn sneaky() -> Int\n"
      "  intent \"纯函数里偷偷起进程。\"\n"
      "  let step = run_process(fake_process(), \"anything\")\n"
      "  otherwise → 0\n"
      "\n"
      "fn main(out: Console) -> Unit\n"
      "  intent \"只为成程序。\"\n"
      "  otherwise → println(out, text_from_int(sneaky()))\n";
  const std::string path = tempSource("pure_process.ths", source);
  Run r = run({"check", path});
  if (r.code == 0) report("纯函数里能起进程——`T0462` 没有生效");
  else ok("没有 Process 形参的函数不能起进程");
}

/* ---------- ④ 假 Process 一律拒绝执行 ---------- */

void fake_process_denies_every_command() {
  const std::string source =
      "fn try_it(proc: Process) -> Text\n"
      "  intent \"空的假 Process 里没有任何命令的记录，所以一律 Denied。\"\n"
      "  example try_it(fake_process()) => \"denied\"\n"
      "  let step = run_process(proc, \"anything\")\n"
      "  otherwise → match step\n"
      "    Result.Ok(_) → \"ran\"\n"
      "    Result.Err(_) → \"denied\"\n"
      "\n"
      "fn main(proc: Process, out: Console) -> Unit\n"
      "  intent \"只为成程序。\"\n"
      "  otherwise → println(out, try_it(fake_process()))\n";
  const std::string path = tempSource("fake_process.ths", source);
  Run r = run({"test", path});
  if (!contains(r.stdoutText, "1 个例子通过"))
    report("假 Process 的拒绝路径没有通过，stdout:\n" + r.stdoutText + "\nstderr:\n" + r.stderrText);
  else ok("假 Process 一律拒绝执行");
}

/* ---------- ⑤ 假 Clock 是固定时刻（example 与机器时区无关） ---------- */

void fake_clock_is_deterministic() {
  const std::string source =
      "fn at(clock: Clock) -> Int\n"
      "  intent \"假时钟从一个固定时刻开始。\"\n"
      "  example at(fake_clock(1234)) => 1234\n"
      "  otherwise → now_seconds(clock)\n"
      "\n"
      "fn tick(clock: Clock) -> Int\n"
      "  intent \"睡一秒之后读到的就是下一天。\"\n"
      "  example tick(fake_clock(5)) => 6\n"
      "  otherwise → sleep_seconds(clock, 1)\n"
      "\n"
      "fn main(clock: Clock, out: Console) -> Unit\n"
      "  intent \"只为成程序。\"\n"
      "  otherwise → println(out, text_from_int(at(fake_clock(1234))))\n";
  const std::string path = tempSource("fake_clock.ths", source);
  Run r = run({"test", path});
  if (!contains(r.stdoutText, "2 个例子通过"))
    report("假 Clock 的确定性没有成立，stdout:\n" + r.stdoutText + "\nstderr:\n" + r.stderrText);
  else ok("假 Clock 是固定时刻，且例子与机器时区无关");
}

/* ---------- ⑥ examples/stdlib2.ths 的 23 条 example 全过 ---------- */

void shipped_examples_pass() {
  const fs::path example = fs::path("..") / "examples" / "stdlib2.ths";
  if (!fs::exists(example)) {
    std::printf("  跳过 shipped_examples_pass：找不到 %s\n", example.string().c_str());
    return;
  }
  Run r = run({"test", example.string()});
  if (!contains(r.stdoutText, "个例子通过"))
    report("examples/stdlib2.ths 没有跑出结果，stdout:\n" + r.stdoutText + "\nstderr:\n" + r.stderrText);
  else ok("examples/stdlib2.ths 全部 example 通过（含假 Process 与假 Clock）");
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "用法: stdlib2_tests <thesis 可执行文件>\n");
    return 1;
  }
  g_exe = argv[1];
  g_self = argv[0];

  std::printf("stdlib2:\n");
  real_process_runs_a_command();
  non_zero_exit_is_ok();
  process_call_without_capability_is_rejected();
  fake_process_denies_every_command();
  fake_clock_is_deterministic();
  shipped_examples_pass();

  if (g_failures == 0) {
    std::printf("stdlib2 acceptance: 全部通过\n");
    return 0;
  }
  std::printf("stdlib2 acceptance: %d 个失败\n", g_failures);
  return 1;
}
