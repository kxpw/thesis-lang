// 运行时陷阱（ROADMAP 1.12）。
//
// 陷阱是程序缺陷，不是失败：它不进类型，**普通程序里也不能被接住**——发生时
// 进程带着消息退出，退出码固定 70。四种：整数除以零（含 %）、内存耗尽、
// 栈溢出、运行时内部错误。
//
// 唯一的例外是长命服务的**一次请求**（ROADMAP 6.3 的 per-request 隔离）：
// 服务在 handler 外面架一个恢复点，带源码位置的陷阱（除以零 / 越界 / 栈溢出）
// 只废掉这次请求，进程继续服务。代价见 `thesis_trap_protect` 的注释。
//
// 输出的前两行是契约：
//
//   thesis: 除以零
//     位置  ledger.ths:42，函数 average
//
// 「调用」那一行要调试信息，推迟到 4.6。
#pragma once

// 调用链（ROADMAP 4.6 / 6.5）。
//
// 每个 thesis 函数在入口登记一帧、在出口注销；每次调用用户函数之前把**本帧**
// 的行号更新成那条调用语句的行号。陷阱发生时按「由内到外」把帧表打出来，
// 所以「位置」行是缺陷本身的位置，「调用」行是它怎么走到这里的。
//
// 为什么是运行期的一张固定表而不是 LLVM 调试信息：Release 构建默认丢弃行号表，
// 而这两行输出是**程序行为**的一部分（1.12/6.5 的验收），不能随构建配置漂移。
// 帧表只有三种操作（push / pop / set-line），每个都是几条机器指令。
//
// 帧表是线程局部的：并发落地（6.1）后每个线程各有一份，陷阱只打印本线程的。

#include <cstdint>

extern "C" {

/// 报告一次陷阱并结束进程（退出码 70）。`file` 为 null 或 `line` 为 0 时
/// 打印「位置 运行时内部」——运行时自己的错误没有源码位置。
/// 在 thesis_trap_protect 的恢复范围内时，改为记录消息并回到恢复点。
[[noreturn]] void thesis_trap(const char *reason, const char *file, int64_t line, const char *fn);

/// 程序入口调用一次，记下当前栈附近的位置，供 thesis_stack_check 比较。
void thesis_stack_init(void *base);

/// B 期（6.3）：任务跑在**另一块栈**上（Windows Fiber / 手写切换）时，把
/// 「本栈的顶」和「本栈的预算」重新绑一遍。`thesis_stack_init` 记的是主线程
/// 栈上的地址；不重绑的话，递归函数的入口检查会拿两块互不相干的栈相减，
/// 要么永远不报、要么立刻误报。
///
/// 基准与预算都是**线程局部**的：工作线程/任务栈各有一份，互不影响；没绑过
/// 的线程（A 期的一对一线程）不做检查——比拿主线程的基准误判安全。
/// `budget <= 0` 时退回默认预算。
void thesis_stack_bind(void *base, int64_t budget);

/// 每个用户函数的前言调用：已用栈超过预算就报「栈溢出」。
/// 传进来的 file/line/fn 是**这个函数**的位置——溢出就发生在这一层。
void thesis_stack_check(const char *file, int64_t line, const char *fn);

/// 长命服务用：在恢复点里跑**一次请求**的 handler。返回 1 表示这次请求触发
/// 了陷阱、已被隔离（服务继续跑），调用方负责回一个 500。
///
/// 只接**带源码位置**的陷阱（除以零、越界、栈溢出）：那是程序缺陷，能定位，
/// 而且发生点不持有运行时的锁或半写入的结构。没有源码位置的陷阱（运行时内部
/// 错误、内存耗尽）照旧终止整个进程 —— 继续跑等于假装没事。
///
/// 代价：被跳过的那些帧所拥有的引用计数对象不会再被释放（没有展开就没有
/// 逐帧析构）。一次陷阱泄漏一次请求的分配，消息里会打出这次泄漏的大小。
/// 见 specs/http-service-design.md §「Per-request trap isolation」。
///
/// 跨 JIT 帧的 `longjmp` 要能工作，JIT 产物必须把自己的 `.pdata` 注册给系统
/// （见 `jit.cpp` 的 `PdataMemoryManager`）；没有那张表，MSVC 的展开会死在
/// `STATUS_UNWIND_CONSOLIDATE`。
int thesis_trap_protect(void (*body)(void *), void *ctx);

/// 最近一次被恢复的陷阱消息（没有则空串）。
const char *thesis_trap_last_message(void);

// ---- 调用链（4.6 / 6.5）----

/// 函数入口：登记一帧。`file` / `fn` 指向模块里的常量，生命周期是整条进程。
void thesis_frame_push(const char *file, const char *fn);

/// 函数出口：注销最近的一帧（`push` / `pop` 严格配对）。
void thesis_frame_pop(void);

/// 调用之前：把**当前帧**的行号记成这条调用语句的行号。没有帧时什么都不做。
void thesis_frame_line(int64_t line);

/// 返回 `Result` 的函数在出口调用：`tag == 0`（`Err`）时把当前帧表记成
/// 「最近一次错误的调用链」。更深的记录不会被更浅的覆盖，所以最先出错的那层
/// 留下来的是完整链，外层只是转手。
void thesis_err_note(int32_t tag);

/// `main` 把 `Err(e)` 渲染到 stderr 之后调用：打印最近一次错误的调用链。
/// 没有记录（例如错误由运行期直接构造）时什么都不打。
void thesis_err_chain_print(void);

}  // extern "C"