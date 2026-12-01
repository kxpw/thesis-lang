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

// 已用栈超过这么多就报栈溢出。可执行文件链接时给 16 MiB 栈（见 toolchain.cpp），
// 留 12 MiB 给陷阱路径和「比预算更深但还没真溢出」的调用。
constexpr int64_t kStackBudget = 4 * 1024 * 1024;

/// 本线程的栈基准与预算。6.3 B 期：任务跑在自己的栈上（Fiber / 手写切换），
/// 调度器在切进/切出任务时用 `thesis_stack_bind` 重新绑一次；主线程由
/// `thesis_stack_init` 记一次。没绑过（nullptr）的线程不做检查 —— 比拿主线程
/// 的基准去比一块别的栈要安全（A 期的一对一线程就是这一支）。
thread_local char *g_stack_base = nullptr;
thread_local int64_t g_stack_budget = kStackBudget;

// ---- 恢复点（测试驱动与服务的每请求隔离共用）----
//
// 一个恢复点 = 一个可以 `longjmp` 回来的 `setjmp`。它是**线程局部**的：陷阱只会
// 发生在触发它的那个线程上，`longjmp` 也必须回到同一块栈上的帧。
//
// 为什么是**栈**而不是一个槽：服务 handler 里再起一个服务是可能的，嵌套的恢复点
// 必须各自独立 —— 内层先接住，外层只在它没接住时才有机会。LIFO 顺序天然满足。
//
// `allowInternal` 决定这个恢复点接不接「位置 运行时内部」的陷阱：
// 测试驱动接（它要跑完剩下的 example），服务**不接** —— 没有源码位置的陷阱是
// 运行时自己的缺陷，可能发生在持锁或半写入的结构里，继续跑等于假装没事。
struct Recovery {
#ifdef _WIN32
  /// Windows 上不用 `setjmp`：MSVC 的 `longjmp` 在 x64 上走 SEH 展开，
  /// 而 JIT 出来的帧没有 unwind 表（`RtlLookupFunctionEntry` 返回 null），
  /// 展开到一半就是 `STATUS_UNWIND_CONSOLIDATE`。`RtlCaptureContext` /
  /// `RtlRestoreContext` 只写/读寄存器与栈指针，压根不展开——这正是我们需要的
  /// 语义：中间那些帧被**丢弃**，不是被清理。
  CONTEXT context;
#else
  std::jmp_buf env;
#endif
  int64_t frames;      ///< 恢复时写回的帧表深度
  int64_t errDepth, errCount, errHidden;
  bool allowInternal;
  bool recovered;      ///< 已经从这个恢复点回来过一次（第二次经过时不再 capture）
};
constexpr int kMaxRecoveries = 8;
thread_local Recovery t_recovery[kMaxRecoveries];
thread_local int t_recoveryDepth = 0;
thread_local char t_last_message[512] = {0};

// ---- 调用链（4.6 / 6.5）----
//
// 一帧只记三样：文件（模块里的常量）、函数名（同上）、行号（调用语句或陷阱
// 语句）。线性的数组就够——链的长度用来定位缺陷，不需要无限增长：
// 栈溢出时最内层 64 帧全是同一个函数，外层省略的层数如实写出来。
//
// 用**环形**而不是「满了就丢」：深递归时最内层才是现场，外层的 main 早已无关。
struct Frame {
  const char *file;
  const char *fn;
  long long line;
};

constexpr int64_t kMaxFrames = 64;
static_assert((kMaxFrames & (kMaxFrames - 1)) == 0, "frame ring mask needs a power of two");
constexpr int64_t kFrameMask = kMaxFrames - 1;
// 环形下标的取模。`t_depth` 是 **有符号** 的 int64，`t_depth % kMaxFrames`
// 编译器不能当成掩码（负数取模与按位与不等价），于是发一整套符号修正序列；
// 每次函数调用都要付一遍。深度恒非负，先转无符号就能落成一条 `and`。
constexpr int64_t frameSlot(int64_t depth) {
  return static_cast<int64_t>(static_cast<uint64_t>(depth) & static_cast<uint64_t>(kFrameMask));
}
thread_local Frame t_frames[kMaxFrames];
/// 绝对的 push 次数（不是下标）。`pop` 减一，`t_frames` 里的旧值由下一次 push 覆盖。
thread_local int64_t t_depth = 0;
/// 最近一次 `Err` 的帧表快照（由内到外，最后一个是外层）。
thread_local Frame t_err_frames[kMaxFrames];
thread_local int64_t t_err_count = 0;
thread_local int64_t t_err_hidden = 0;
thread_local int64_t t_err_depth = -1;

/// 把绝对深度 `depth` 对应的最后 min(depth, kMaxFrames) 帧按由外到内填进 `out`。
void collectFrames(int64_t depth, Frame *out, int64_t &count, int64_t &hidden) {
  count = depth < kMaxFrames ? depth : kMaxFrames;
  if (count < 0) count = 0;
  hidden = depth - count;
  for (int64_t i = 0; i < count; ++i)
    out[i] = t_frames[frameSlot(depth - count + i)];
}

/// 打印调用链：先一行名字（最内层在前，和 1.12 的形状一致），再逐帧的文件:行。
void writeChain(std::FILE *stream, const Frame *frames, int64_t count, int64_t hidden) {
  if (count <= 0) return;
  std::fputs("  调用  ", stream);
  for (int64_t i = count - 1; i >= 0; --i) {
    std::fputs(frames[i].fn != nullptr ? frames[i].fn : "?", stream);
    if (i > 0) std::fputs(" ← ", stream);
  }
  std::fputc('\n', stream);
  for (int64_t i = count - 1; i >= 0; --i) {
    const char *file = frames[i].file != nullptr ? frames[i].file : "运行时";
    const char *fn = frames[i].fn != nullptr ? frames[i].fn : "?";
    if (frames[i].line > 0)
      std::fprintf(stream, "    在 %s:%lld，函数 %s\n", file, frames[i].line, fn);
    else
      std::fprintf(stream, "    在 %s，函数 %s\n", file, fn);
  }
  if (hidden > 0) std::fprintf(stream, "    ……外层还有 %lld 层未显示\n", hidden);
}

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
  write_location(t_last_message, sizeof t_last_message, t_ffi_file, t_ffi_line, t_ffi_caller);
  std::fprintf(stderr, "%s", t_last_message);
  if (t_depth > 0) {
    Frame frames[kMaxFrames];
    int64_t count = 0, hidden = 0;
    collectFrames(t_depth, frames, count, hidden);
    writeChain(stderr, frames, count, hidden);
  }
  std::fflush(stderr);
  return EXCEPTION_CONTINUE_SEARCH;
}
#endif

}  // namespace

extern "C" void thesis_trap(const char *reason, const char *file, int64_t line, const char *fn) {
  // 先把标准输出推出去，陷阱消息才不会被程序自己的缓冲吞在后面。
  std::fflush(stdout);
  // 缺陷本身的行号就是最内层那一帧的行号（「位置」行用的也是它）。
  if (t_depth > 0 && line > 0) t_frames[frameSlot(t_depth - 1)].line = line;
  char location[512];
  write_location(location, sizeof location, file, line, fn);
  std::fprintf(stderr, "thesis: %s\n%s", reason != nullptr ? reason : "运行时内部错误", location);
  if (t_depth > 0) {
    Frame frames[kMaxFrames];
    int64_t count = 0, hidden = 0;
    collectFrames(t_depth, frames, count, hidden);
    writeChain(stderr, frames, count, hidden);
  }
  std::fflush(stderr);

  if (t_recoveryDepth > 0) {
    Recovery &slot = t_recovery[t_recoveryDepth - 1];
    // 「位置 运行时内部」= 运行时自己的缺陷，只有显式允许的恢复点才接。
    if (slot.allowInternal || (file != nullptr && line > 0)) {
      std::snprintf(t_last_message, sizeof t_last_message, "%s（%s:%lld）",
                    reason != nullptr ? reason : "运行时内部错误",
                    file != nullptr ? file : "运行时", static_cast<long long>(line));
      slot.recovered = true;
#ifdef _WIN32
      // 只恢复寄存器与栈指针：不展开、不调用析构、不碰 unwind 表。
      RtlRestoreContext(&slot.context, nullptr);
      std::_Exit(70);  // RtlRestoreContext 永不返回；写一行让编译器闭嘴。
#else
      longjmp(slot.env, 1);
#endif
    }
  }
  std::_Exit(70);
}

extern "C" void thesis_stack_init(void *base) { g_stack_base = static_cast<char *>(base); }

extern "C" void thesis_stack_bind(void *base, int64_t budget) {
  g_stack_base = static_cast<char *>(base);
  g_stack_budget = budget > 0 ? budget : kStackBudget;
}

extern "C" void thesis_stack_check(const char *file, int64_t line, const char *fn) {
  if (g_stack_base == nullptr) return;
  char probe = 0;
  if (g_stack_base - &probe > g_stack_budget) thesis_trap("栈溢出", file, line, fn);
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

namespace {

/// 有符号的 `recovered` 标志：`RtlRestoreContext` 之后要读的两个字段都必须是
/// `thread_local` 或数组元素，不能是被丢弃的栈帧里的局部变量。
///
/// 恢复点落在**本函数体内**，不经过任何辅助函数的返回值：`setjmp` 的两次返回
/// 必须由同一个函数直接观察，包一层之后 GCC/Clang 会把「非零」那条当成不可达，
/// 恢复就被静默当成正常返回（实测踩过）。
#ifdef _WIN32
/// `RtlRestoreContext` 回到这里时 `slot.recovered` 已经是 true。
///
/// 关键：恢复点落在 `RtlCaptureContext` **之后**，所以回来时不会再经过上面那次
/// 判断 —— 必须在这里重新读一次标志（`volatile` 读，防止编译器按「刚刚已经
/// 判断过」把它折叠成常量 true，那样 body 会再跑一遍）。
bool capture(Recovery &slot) {
  if (slot.recovered) return false;
  RtlCaptureContext(&slot.context);
  return !*static_cast<volatile bool *>(&slot.recovered);
}
#endif

/// 在 `body(ctx)` 外面架一个恢复点。返回 0 表示正常跑完，1 表示刚从一次陷阱
/// 恢复过来。恢复点的簿记放在 thread_local 数组里，不依赖跨 `longjmp` 的局部变量。
int protectBody(void (*body)(void *), void *ctx, bool allowInternal) {
  if (t_recoveryDepth >= kMaxRecoveries) {
    // 套得太深：宁可不隔离，也不越界写数组。
    body(ctx);
    return 0;
  }
  // `index` 在 setjmp 前后都不变，但 C 标准只保证 **volatile** 局部变量在
  // longjmp 之后的值是确定的，所以两个都标上。
  volatile int index = t_recoveryDepth;
  Recovery &slot = t_recovery[index];
  slot.frames = t_depth;
  slot.errDepth = t_err_depth;
  slot.errCount = t_err_count;
  slot.errHidden = t_err_hidden;
  slot.allowInternal = allowInternal;
  slot.recovered = false;
  // 恢复点**在这里**落地（寄存器与栈指针），所以恢复回来时会从这个函数继续。
  // `slot` / `index` 是数组元素与 volatile 局部，跨过恢复点仍然有效。
#ifdef _WIN32
  const bool firstPass = capture(slot);
#else
  const bool firstPass = setjmp(slot.env) == 0;
#endif
  if (firstPass) {
    ++t_recoveryDepth;
    body(ctx);
    --t_recoveryDepth;
    return 0;
  }
  // 恢复：内层被跳过的恢复点要一起丢掉，深度直接回到本层之前。
  t_recoveryDepth = index;
  t_depth = slot.frames;
  t_err_depth = slot.errDepth;
  t_err_count = slot.errCount;
  t_err_hidden = slot.errHidden;
  return 1;
}

}  // namespace

extern "C" int thesis_trap_protect(void (*body)(void *), void *ctx) {
  return protectBody(body, ctx, /*allowInternal=*/false);
}

extern "C" const char *thesis_trap_last_message(void) { return t_last_message; }

// ---- 调用链（4.6 / 6.5）----

extern "C" void thesis_frame_push(const char *file, const char *fn) {
  t_frames[frameSlot(t_depth)] = Frame{file, fn, 0};
  ++t_depth;
}

extern "C" void thesis_frame_pop(void) {
  if (t_depth > 0) --t_depth;
}

extern "C" void thesis_frame_line(int64_t line) {
  if (t_depth > 0) t_frames[frameSlot(t_depth - 1)].line = line;
}

extern "C" void thesis_err_note(int32_t tag) {
  if (tag != 0) return;              // 只有 Err 才记
  if (t_depth < t_err_depth) return; // 更浅的外层只是转手，保留最先出错那一层
  collectFrames(t_depth, t_err_frames, t_err_count, t_err_hidden);
  t_err_depth = t_depth;
}

extern "C" void thesis_err_chain_print(void) {
  writeChain(stderr, t_err_frames, t_err_count, t_err_hidden);
  std::fflush(stderr);
}