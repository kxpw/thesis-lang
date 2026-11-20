// M:N 调度器（工作包 6.3 B 期）与虚拟栈。
//
// 设计稿：specs/mn-scheduler-design.md §2（形状）、§2.1（任务控制块）、
// §2.2（四个原语）、§3（虚拟栈）、§4（安全点）。
//
// 这一层只回答一个问题：**哪个线程在跑哪个任务**。
//
//   ┌────────── 全局注入队列（MPSC：非工作线程投递） ──────────┐
//   │  spawn from 主线程 / I/O 完成 / 定时器                     │
//   └───────┬──────────────┬──────────────┬────────────────────┘
//           ▼              ▼              ▼
//      worker0(local)  worker1(local)  workerP-1(local)     ← 空闲时互相窃取
//           ▼              ▼              ▼
//        当前任务        当前任务        当前任务            （每线程同时只跑一个）
//
// 任务体是一个函数指针，控制块持有结果槽和上下文。两个后端共用
// task.h 的 ABI 以及这里的任务完成、等待与取消协议。
//
// 两个环境变量，只做基准与逃生开关，不进语言语义：
//   THESIS_SCHED=thread     退回 A 期的一对一线程实现（task.cpp 里的老路）
//   THESIS_WORKERS=N        工作线程数（默认 min(16, hardware_concurrency)）
//   THESIS_VIRTUAL_STACK=0  不用 256 KiB 预留 / 8 KiB 初始提交的虚拟栈预算
//
// 线程数：**不开任务的程序一个线程都不建**（目标 2：单线程零开销）。工作
// 线程在第一次 `spawn` 时惰性启动，此前 `thesis_sched_stats()` 报 0。
#pragma once

#include <condition_variable>
#include <cstdint>

#include "task.h"

/// 任务控制块（设计 §2.1）。定义在 sched.cpp；task.cpp 只拿不透明指针。
struct ThesisTaskBlock;

namespace thesis::sched {
struct TaskTypeDomain {
  const void *value = nullptr;
  ThesisTaskDomainExchange exchange = nullptr;
};
}  // namespace thesis::sched

/// 调度器统计快照（`thesis_sched_stats` 填充）。全部是**累计值**，除了
/// `live_tasks` / `stack_*` 是当前值。测试用它把「窃取发生了」「线程数对」
/// 「栈预算没漏」这几件事钉死。
struct ThesisSchedStats {
  int64_t workers = 0;          ///< 实际工作线程数（惰性启动前是 0）
  int64_t steals = 0;           ///< 成功窃取次数（每批算一次）
  int64_t steals_taken = 0;     ///< 通过窃取拿到的任务数（一批可能多个）
  int64_t yields = 0;           ///< 让出次数（安全点 + 显式 yield）
  int64_t parks = 0;            ///< 挂起次数
  int64_t wakes = 0;            ///< 唤醒次数（含「人还没挂起」的许可记账）
  int64_t local_runs = 0;       ///< 从本地队列取到并跑完的任务数
  int64_t global_runs = 0;      ///< 从全局队列取到并跑完的任务数
  int64_t live_tasks = 0;       ///< 当前活着的任务控制块（= thesis_live_tasks）
  int64_t fibers = 0;           ///< 当前活着的栈（忙 + 空闲池）
  int64_t stack_reserved = 0;   ///< 预留的虚拟地址字节数（按申请值记账）
  int64_t stack_committed = 0;  ///< 初始提交字节数（按申请值记账）
};

extern "C" {

// ---- §2.2 四个原语里的挂起/唤醒 + §4 安全点 ----
//
// park/wake/yield 由运行期及 C++ 测试直接调用；安全点由编译器发射。

/// 挂起当前任务，直到 `token` 被 `thesis_sched_wake` 唤醒。
///
/// 只允许在任务里调用：不在任务里（主线程、工作线程的调度循环里）时是
/// **no-op**——那种线程没有可以挂起的任务栈，静默返回比崩掉好，测试会断言它。
///
/// 语义是「一道闸门」：如果这个 token 上已经攒了一次唤醒（唤醒先于挂起
/// 到达），本次调用立刻返回，不丢唤醒。见 `thesis_sched_wake`。
void thesis_sched_park(void *token) noexcept;

/// 唤醒挂在 `token` 上的任务。
///
/// 是**广播**：把当前所有停放者一次性放回可运行队列。没有停放者时记一次
/// 许可，让**下一次** `park` 立刻返回——「唤醒不丢」靠这个，而不是靠调用方
/// 自己加锁判断先后。
void thesis_sched_wake(void *token) noexcept;

/// 让另一个可运行任务优先执行；若没有，则恢复当前任务。
/// 不在任务里时是 no-op。
void thesis_sched_yield() noexcept;

/// 当前线程是否正在跑任务（在任务栈上）。
int64_t thesis_sched_in_task() noexcept;

/// 填充统计快照。**不会**启动工作线程（没 spawn 过就是全 0）。
void thesis_sched_stats(ThesisSchedStats *out) noexcept;

/// 安全点（设计 §4）：发现本地/全局有其它可运行任务时协作让出；否则有待
/// 释放对象时处理一批。不在任务里直接返回。编译器在可能使用任务的程序中
/// 从函数入口和循环回边调用此原语。
void thesis_safepoint() noexcept;

/// 工作线程数（惰性启动前 0）。基准与测试用。
int64_t thesis_sched_workers() noexcept;
}

namespace thesis::sched {

/// 单次等待的栈节点。调用者登记后才能通知，返回后须先从登记处摘除再销毁。
/// 字段由调度器保护。通知可早于 wait；返回 false 表示取消先完成结算。
struct WaitNode {
  bool notified = false;
  bool cancellable = false;
  ThesisTaskBlock *task = nullptr;
  std::condition_variable cv;
};
bool wait(WaitNode &node, bool cancellable) noexcept;
void notify(WaitNode &node) noexcept;

/// `THESIS_SCHED=thread`：退回一对一实现。只读一次，进程内不变。
bool threadBackend() noexcept;

/// 任务控制块的生命周期。`createTask` 在 OOM 时直接 trap（和 A 期一致：
/// 线程创建失败不许静默降级）。结果槽 `result_size` 字节，已清零。
ThesisTaskBlock *createTask(ThesisTaskEntry entry, void *context, int64_t result_size,
                            ThesisTaskDrop drop, TaskTypeDomain domain = {}) noexcept;

/// 交给调度器：本线程是 worker 就压本地队列尾部，否则进全局队列。
/// 第一次调用会惰性启动工作线程。
void submit(ThesisTaskBlock *task) noexcept;

/// 等任务结束并返回结果槽。任务里调用会**挂起当前任务**（不占住 worker），
/// 主线程/外部线程调用用条件变量等。
void *join(ThesisTaskBlock *task) noexcept;
bool joinUntil(ThesisTaskBlock *task, void *clock, int64_t deadline) noexcept;
void cancel(ThesisTaskBlock *task) noexcept;
bool cancelled() noexcept;
/// Borrow the current task's cancellation flag for synchronous native adapters.
/// Null outside a task; observers must finish before the current task returns.
const std::atomic<bool> *cancellationToken() noexcept;

/// 请求取消并等结束，调 `drop` 释放结果、释放控制块。空指针是 no-op。
void destroy(ThesisTaskBlock *task) noexcept;

/// 排空调用者的释放队列（§3.3）。
void drain() noexcept;

}  // namespace thesis::sched
