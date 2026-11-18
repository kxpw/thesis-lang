// 任务运行期（6.1 A 期）：一对一线程的 `spawn` / `join`。
//
// 语言层的规则见 specs/concurrency-syntax-design.md 规则一/二/三/五/十，
// 内存侧的约定见 concurrency-memory-design.md §7/§8/§12。
//
// 编译器的责任（emit_tasks.cpp）：
//   * 把实参按值拷进一块上下文（堆上，自有所有权）；
//   * 启动前对每个跨界的实参对象图调用 `thesis_share`；
//   * 生成一个 `void (ctx, result)` 的入口 thunk，它调用被 spawn 的函数，
//     把结果写进 result 槽，再释放上下文里的实参；
//   * 生成一个 `void (result)` 的析构函数，句柄销毁时释放缓存的结果。
//
// 运行期的责任（这个文件）：
//   * `thesis_spawn` 启动一个 `std::thread`，句柄保存线程与结果槽；
//   * `thesis_join` 等待线程结束并返回结果槽（结果的所有权仍在句柄里，
//     调用方拿到的是额外 retain 的一份，见 emit_tasks.cpp）；
//   * `thesis_task_destroy` 在函数出口等待、释放缓存结果、销毁句柄；
//   * 工作线程退出前排空本线程的释放队列，并且不写内存采样文件。
//
// 线程创建失败是运行时错误（`thesis_trap`），不许静默降级。
#pragma once

#include <cstdint>

extern "C" {

/// 任务入口：`context` 是编译器打包的实参，`result` 是运行期分配的结果槽。
using ThesisTaskEntry = void (*)(void *context, void *result);
/// 结果槽的析构：句柄销毁时调用，负责释放缓存的返回值。
using ThesisTaskDrop = void (*)(void *result);

/// 一块由任务拥有的上下文存储（malloc）；`thesis_spawn` 在工作线程结束时释放。
void *thesis_task_context_new(int64_t bytes) noexcept;

/// 启动一个任务。`context` 的所有权交给运行期；`result_size` 必须 > 0。
/// 返回不透明句柄（语言里的 `Task<T>`）。
void *thesis_spawn(ThesisTaskEntry entry, void *context, int64_t result_size,
                   ThesisTaskDrop drop) noexcept;

/// 等任务结束，返回结果槽指针。可以多次调用：线程只 join 一次，结果槽在
/// `thesis_task_destroy` 之前一直有效。
void *thesis_join(void *handle) noexcept;

/// 带截止时刻的等待（并发 B 期切片）：等到任务结束或 `deadline_ms`（绝对 Unix
/// 毫秒，由 `Clock` 给出）为止。返回 1 = 任务已结束，0 = 到点了。
///
/// 返回 0 之前会先置取消位，再等任务**真的收尾**（设计稿规则十四说的
/// 「None 时任务已被取消并收尾」）。所以被取消的任务必须能看见取消位：
/// A 期只有阻塞在通道 send / recv 上的任务能被叫醒；阻塞在能力调用或纯计算
/// 里的任务看不见取消，`join_until` 会一直等到它自己结束。边界写在
/// specs/verifications/CONCURRENCY-B.md。
int64_t thesis_join_until(void *handle, void *clock, int64_t deadline_ms) noexcept;

/// 给任务置取消位。已结束的任务上是 no-op。
void thesis_task_cancel(void *handle) noexcept;

/// 当前线程正在跑的任务是否已被取消。不在任务线程里时返回 0。
/// 通道的 send / recv 用它把取消变成 `false` / `None`。
int64_t thesis_task_cancelled() noexcept;

/// 销毁句柄：必要时等待任务结束，调用 `drop` 释放缓存结果，再释放结果槽和句柄。
/// 空句柄是 no-op。
void thesis_task_destroy(void *handle) noexcept;

/// 进程里还活着的任务句柄数（测试用；正常程序在函数出口应为 0）。
int64_t thesis_live_tasks() noexcept;
}
