// 6.3 B 期：安全点的发射门。
//
// 两条断言，一条一个方向：
//
//   1. **有 `spawn` 的程序**：函数入口 + 循环回边都发 `thesis_safepoint`，
//      而且回边是**采样**的（IR 里有 `and i32 …, 255` 那条掩码）；
//   2. **没有 `spawn` 的程序**：一条 `thesis_safepoint` 都不发 —— 这是
//      「不开任务的程序零开销」的可测形式，也是 §4 成本门的前提。
//
// 为什么要测掩码而不只测「有没有调用」：逐次调用实测把纯 while 循环拖慢 26%
// （见 emit_functions.cpp 的注释与 PHASE-6.3-B 的实测），采样是那条门的修法；
// 只测存在性的话，把采样退回逐次也照样绿。
#include <cstdio>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

namespace {

using thesis::captureProcess;
using thesis::ProcResult;

int failures = 0;

void check(bool condition, const std::string &what) {
  if (!condition) {
    std::printf("  FAIL %s\n", what.c_str());
    ++failures;
  }
}

std::string emitIr(const char *thesis, const std::string &fixture, bool *ok) {
  const ProcResult result = captureProcess(thesis, {"emit", fixture});
  if (result.code != 0) {
    std::fprintf(stderr, "thesis emit 失败（%s，退出码 %lld）\n%s\n", fixture.c_str(),
                 static_cast<long long>(result.code), result.stderrText.c_str());
    *ok = false;
    return {};
  }
  *ok = true;
  return result.stdoutText;
}

int countOf(const std::string &text, const std::string &needle) {
  int count = 0;
  size_t at = 0;
  while ((at = text.find(needle, at)) != std::string::npos) {
    ++count;
    at += needle.size();
  }
  return count;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "用法: safepoint_ir_tests <thesis 可执行文件>\n");
    return 2;
  }
  bool ok = false;
  const std::string taskIr = emitIr(argv[1], "tests/fixtures/safepoint-task.ths", &ok);
  if (!ok) return 2;
  const std::string plainIr = emitIr(argv[1], "tests/fixtures/ir_scalar.ths", &ok);
  if (!ok) return 2;

  const int taskCalls = countOf(taskIr, "call void @thesis_safepoint");
  const int plainCalls = countOf(plainIr, "call void @thesis_safepoint");
  const int masks = countOf(taskIr, ", 255");

  std::printf("安全点：有 spawn 的程序 %d 次调用、掩码 %d 处；无 spawn 的程序 %d 次\n",
              taskCalls, masks, plainCalls);
  check(taskCalls > 0, "有 spawn 的程序要发安全点（函数入口 + 回边）");
  check(masks > 0, "回边安全点要按 256 采样（IR 里要有 and …, 255）");
  check(plainCalls == 0, "没有 spawn 的程序一条安全点都不发");

  if (failures != 0) {
    std::printf("safepoint_ir: %d 项失败\n", failures);
    return 1;
  }
  std::printf("safepoint_ir: 全部通过\n");
  return 0;
}