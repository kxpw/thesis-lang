// 运行时陷阱的实现。见 trap.h。
#include "trap.h"

#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// `setjmp`/`longjmp` 在两边的形状不一样：glibc 的 <setjmp.h> 把它们写成宏
// （`#define setjmp(env) _setjmp (env)`），所以 `std::setjmp` 在 Linux 编译不过；
// MSVC 则两者都提供。不带限定的名字两边都有全局声明，是唯一可携的写法。
// （ROADMAP 2.9 记的 Linux 构建阻塞项之一。）

namespace {

char *g_stack_base = nullptr;
bool g_can_recover = false;
std::jmp_buf g_recover;
char g_last_message[512] = {0};

// ---- 外部调用的崩溃归属（4.1 验收③）----
//
// 发射器在每次外部调用前把「当前外部函数名 + 源码位置 + 当前 thesis 函数名」
// 写进线程局部槽；外部函数里崩溃时（访问违例之类），崩溃处理器读它，
// 报告里因此能写明是哪个外部函数。调用正常返回时 `thesis_ffi_exit` 清空槽。
thread_local const char *t_ffi_symbol = nullptr;
thread_local const char *t_ffi_file = nullptr;
thread_local long long t_ffi_line = 0;
thread_local const char *t_ffi_caller = nullptr;
bool g_ffi_guard_installed = false;

// 已用栈超过这么多就报栈溢出。可执行文件链接时给 16 MiB 栈（见 toolchain.cpp），
// 留 12 MiB 给陷阱路径和「比预算更深但还没真溢出」的调用。
constexpr int64_t kStackBudget = 4 * 1024 * 1024;

void write_location(char *out, size_t cap, const char *file, int64_t line, const char *fn) {
  if (file != nullptr && line > 0) {
    std::snprintf(out, cap, "  位置 %s:%lld，函数 %s\n", file, static_cast<long long>(line),
                  fn != nullptr ? fn : "?");
  } else {
    std::snprintf(out, cap, "  位置 运行时内部\n");
  }
}

#ifdef _WIN32
/// 外部函数崩溃的处理器。
///
/// 用 `AddVectoredExceptionHandler`（首轮）而不是 `SetUnhandledExceptionFilter`：
/// 前者在进程的最终终止之前就能看到访问违例，且不改动原有的终止行为
/// （返回 `EXCEPTION_CONTINUE_SEARCH`，异常照常往下走）。槽为空时什么都不做——
/// 普通崩溃的报告仍归调试器 / 操作系统，不加噪音。
LONG CALLBACK ffiCrashHandler(EXCEPTION_POINTERS *info) {
  if (t_ffi_symbol == nullptr) return EXCEPTION_CONTINUE_SEARCH;
  std::fflush(stdout);
  const unsigned long code = info != nullptr && info->ExceptionRecord != nullptr
      ? info->ExceptionRecord->ExceptionCode
      : 0;
  std::fprintf(stderr, "thesis: 外部函数 %s 崩溃（异常 0x%08lX）\n", t_ffi_symbol, code);
  write_location(g_last_message, sizeof g_last_message, t_ffi_file, t_ffi_line, t_ffi_caller);
  std::fprintf(stderr, "%s", g_last_message);
  std::fflush(stderr);
  return EXCEPTION_CONTINUE_SEARCH;
}
#endif

}  // namespace

extern "C" void thesis_trap(const char *reason, const char *file, int64_t line, const char *fn) {
  // 先把标准输出推出去，陷阱消息才不会被程序自己的缓冲吞在后面。
  std::fflush(stdout);
  char location[512];
  write_location(location, sizeof location, file, line, fn);
  std::fprintf(stderr, "thesis: %s\n%s", reason != nullptr ? reason : "运行时内部错误", location);
  std::fflush(stderr);

  if (g_can_recover) {
    std::snprintf(g_last_message, sizeof g_last_message, "%s（%s:%lld）",
                  reason != nullptr ? reason : "运行时内部错误",
                  file != nullptr ? file : "运行时", static_cast<long long>(line));
    longjmp(g_recover, 1);
  }
  std::_Exit(70);
}

extern "C" void thesis_stack_init(void *base) { g_stack_base = static_cast<char *>(base); }

extern "C" void thesis_stack_check(const char *file, int64_t line, const char *fn) {
  if (g_stack_base == nullptr) return;
  char probe = 0;
  if (g_stack_base - &probe > kStackBudget) thesis_trap("栈溢出", file, line, fn);
}

/// 外部调用前登记「现在正调哪个外部函数」。4.1 的验收③靠它。
extern "C" void thesis_ffi_enter(const char *symbol, const char *file, int64_t line,
                                 const char *caller) {
  t_ffi_symbol = symbol;
  t_ffi_file = file;
  t_ffi_line = line;
  t_ffi_caller = caller;
}

/// 外部调用正常返回后清空槽：之后的崩溃不再是「外部函数里崩的」。
extern "C" void thesis_ffi_exit() { t_ffi_symbol = nullptr; }

/// 安装外部调用的崩溃处理器。只在程序里真的有 `extern fn` 时才发这一条调用
/// （发射器按需声明），所以没有 FFI 的程序运行期行为一个字节不变。
extern "C" void thesis_ffi_guard_install() {
#ifdef _WIN32
  if (g_ffi_guard_installed) return;
  g_ffi_guard_installed = true;
  AddVectoredExceptionHandler(1, ffiCrashHandler);
#endif
}

extern "C" int thesis_test_protect(void (*body)(void *), void *ctx) {
  if (setjmp(g_recover) == 0) {
    g_can_recover = true;
    body(ctx);
    g_can_recover = false;
    return 0;
  }
  g_can_recover = false;
  return 1;
}

extern "C" const char *thesis_trap_last_message(void) { return g_last_message; }