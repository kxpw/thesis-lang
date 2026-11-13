// 运行时陷阱（ROADMAP 1.12）。
//
// 陷阱是程序缺陷，不是失败：它不进类型、不能被接住，发生时进程带着消息退出。
// 四种：整数除以零（含 %）、内存耗尽、栈溢出、运行时内部错误。退出码固定 70。
//
// 输出的前两行是契约：
//
//   thesis: 除以零
//     位置  ledger.ths:42，函数 average
//
// 「调用」那一行要调试信息，推迟到 4.6。
#pragma once

#include <cstdint>

extern "C" {

/// 报告一次陷阱并结束进程（退出码 70）。`file` 为 null 或 `line` 为 0 时
/// 打印「位置 运行时内部」——运行时自己的错误没有源码位置。
/// 在 thesis_test_protect 的恢复范围内时，改为记录消息并 longjmp 回去。
[[noreturn]] void thesis_trap(const char *reason, const char *file, int64_t line, const char *fn);

/// 程序入口调用一次，记下当前栈附近的位置，供 thesis_stack_check 比较。
void thesis_stack_init(void *base);

/// 每个用户函数的前言调用：已用栈超过预算就报「栈溢出」。
/// 传进来的 file/line/fn 是**这个函数**的位置——溢出就发生在这一层。
void thesis_stack_check(const char *file, int64_t line, const char *fn);

/// 测试驱动用：在恢复点里跑一个 example 体。返回 0 表示正常跑完，
/// 返回 1 表示刚从一次陷阱恢复过来（进程还活着，其余 example 继续报）。
int thesis_test_protect(void (*body)(void *), void *ctx);

/// 最近一次被恢复的陷阱消息（没有则空串）。
const char *thesis_trap_last_message(void);

}  // extern "C"