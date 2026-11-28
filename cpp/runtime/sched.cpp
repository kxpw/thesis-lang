// M:N 调度器（工作包 6.3 B 期）。设计稿：specs/mn-scheduler-design.md。
//
// 固定 worker 池、工作窃取、虚拟栈、安全点与分批释放。I/O 轮询在 poller.cpp；
// 永久对象冻结不在这里。
//
// 三条必须守住的边界：
//
//   1. **任务同一时刻只在一个 worker 上**。工作窃取只搬未启动的任务，
//      已有纤程的任务恢复时仍在原 worker 上执行。
//   2. **待释放队列跟随不可迁移的纤程，记账留在 worker**。切换时同时切换 JIT
//      类型域；任务公布完成前在原域彻底排空，不能把队列留给别的类型表。
//   3. **不开任务的程序不建线程**（目标 2）。工作线程在第一次 `spawn` 时惰性
//      启动，此前 `thesis_sched_stats()` 报 `workers == 0`。
//
// 关于栈后端：设计稿 §3.2 的第一版是手写切换（x86-64 SysV / Win64 各一份），
// 要求自己维护 TEB 的 StackBase/StackLimit，否则 SEH 与栈溢出检查会误判。
// 本分支按任务约定先用 **Windows Fiber** 当后端：系统替我们管 TEB、guard page
// 与「按需提交」，代价是每次切换多绕一层系统代码。`THESIS_VIRTUAL_STACK=0`
// 把栈预算退回系统默认值，用作对照与逃生。Fiber 按 worker **池化复用**：
// 十万次创建销毁不能十万次 VirtualAlloc。

#if defined(__APPLE__) && !defined(_XOPEN_SOURCE)
// macOS hides the ucontext routines unless an X/Open feature level is requested;
// the scheduler's POSIX fiber backend needs swapcontext/makecontext.
#define _XOPEN_SOURCE 700
#endif

#include "sched.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winnt.h>
#else
#include <ucontext.h>
#endif

#include "clock.h"
#include "memory.h"
#include "trap.h"

namespace thesis::sched_detail {
struct Worker;
struct FiberCtx;
struct JoinWaiter;
}  // namespace thesis::sched_detail

// ---------------------------------------------------------------------------
// 任务控制块（设计 §2.1）
// ---------------------------------------------------------------------------
//
// 字段与设计稿一一对应，只有三处实现上的补充：
//   * `refs`：句柄一份、正在派发它的 worker 一份。父任务 `join` 完立刻销毁句柄
//     时，worker 可能还在返回路径上，靠这个计数避免「刚唤醒就被 free」。
//   * `owner`/`fiber`：栈绑定在**创建它的 worker** 上。挂起过的任务不能搬到别的
//     线程继续跑（同一个栈不能同时出现在两个线程上），所以唤醒时投回原 worker
//     的队列。这是第一版的取舍，风险记在 verifications/PHASE-6.3-B.md。
//   * `waitToken`：`park` 时的 token，唤醒时清空，便于断言「没有孤儿等待」。

enum : uint32_t {
  kTaskRunnable = 0,
  kTaskRunning = 1,
  kTaskParked = 2,
  kTaskDone = 3,
};

struct ThesisTaskBlock {
  std::atomic<uint32_t> state{kTaskRunnable};
  std::atomic<int32_t> refs{1};
  ThesisTaskEntry entry = nullptr;
  ThesisTaskDrop drop = nullptr;
  void *context = nullptr;
  thesis::sched::TaskTypeDomain domain{};
  void *result = nullptr;
  int64_t resultBytes = 0;
  void *waitToken = nullptr;
  thesis::sched_detail::FiberCtx *fiber = nullptr;
  thesis::sched_detail::Worker *owner = nullptr;
  // g_waitMu protects these lists and links. Each join has its own stack node.
  std::list<thesis::sched_detail::JoinWaiter *> joiners;
  thesis::sched::WaitNode *activeWait = nullptr;
  std::atomic<bool> cancelled{false};
  std::thread thread;
  std::once_flag threadJoined;
  uint32_t generation = 0;
  bool started = false;
  // 设计 §2.1 的 stack_lo/stack_hi。栈由 Fiber 管，这两个值在任务第一次跑起来
  // 时从 TEB 读回来（StackLimit/StackBase），用于记账与断言。
  void *stack_lo = nullptr;
  void *stack_hi = nullptr;
};

namespace thesis::sched_detail {

// ---------------------------------------------------------------------------
// 环境开关（只做基准与逃生，不进语言语义）
// ---------------------------------------------------------------------------

/// 栈预算。<commit, reserve> 是交给操作系统的申请值；`budget` 是运行时自己
/// 在函数入口查的那条线（比预留小，留出陷阱打印与返回路径的余量）。
struct StackConfig {
  int64_t commit = 0;
  int64_t reserve = 0;
  int64_t budget = 0;
};

StackConfig stackConfig() {
  const char *env = std::getenv("THESIS_VIRTUAL_STACK");
  // 只有显式写 0 才关：没设、或者设成别的，都用虚拟栈预算。
  if (env != nullptr && std::strcmp(env, "0") == 0)
    return StackConfig{0, 0, 768 * 1024};  // 系统默认栈（1 MiB 预留），预算留 768 KiB
  // 256 KiB 预留 / 4 KiB 初始提交。十万任务 = 25.6 GiB 虚拟地址，只记账不占 RSS。
  //
  // 初始提交从 8 KiB 降到 4 KiB：Windows 每个 Fiber 栈**固定**多提交 12 KiB
  // `PAGE_GUARD`（VirtualQuery 实测，见 specs/verifications/PHASE-6.3-B.md），
  // 所以 4 KiB 是操作系统肯给的最小值，再往下写也按 4 KiB 提交。栈按需增长，
  // 预留 256 KiB 不变，`budget` 也就仍然按 192 KiB 校验。
  return StackConfig{4 * 1024, 256 * 1024, 192 * 1024};
}

int configuredWorkers() {
  long count = 0;
  const char *env = std::getenv("THESIS_WORKERS");
  if (env != nullptr && *env != '\0') count = std::strtol(env, nullptr, 10);
  if (count < 1) {
    unsigned hardware = std::thread::hardware_concurrency();
    if (hardware == 0) hardware = 1;
    count = hardware > 16 ? 16 : static_cast<long>(hardware);
  }
  if (count > 64) count = 64;  // 超出物理核数的部分不再线性，别让人误设
  return static_cast<int>(count);
}

// ---------------------------------------------------------------------------
// 全局状态
// ---------------------------------------------------------------------------
//
// 全部是调度器自己的状态（不变量 I6：运行时没有别的全局可变状态）。每个
// 计数器都是原子；worker 自己的计数（窃取/让出）在各自结构里。

/// 空闲 worker 的等待点。不是忙等：没有工作就睡在条件变量上，最迟 1 ms 自查
/// 一次（防漏通知，而不是主路径）。设计 §5.2「空闲 worker 不忙等」。
std::mutex g_sleepMu;
std::condition_variable g_sleepCv;

std::atomic<bool> g_stop{false};

/// 全局注入队列（MPSC）：非 worker 线程（主线程、将来的 I/O 完成、定时器）投递。
std::mutex g_injectMu;
std::deque<ThesisTaskBlock *> g_inject;
std::atomic<bool> g_injectReady{false};

/// park/wake 的闸门表。**这一把锁同时保护任务状态的「完成」跃迁**，所以
/// 「join 检查已完成 → 登记等待」与「完成 → 唤醒等待者」是原子的，不会丢唤醒。
std::mutex g_waitMu;

struct WaitQueue {
  std::vector<ThesisTaskBlock *> waiters;
  /// 唤醒先于挂起时攒下的许可。设计取舍：让 `thesis_sched_wake` 可以在
  /// `park` 之前调用而不丢，调用方不需要自己配一把锁去判先后。
  int64_t permits = 0;
};
std::unordered_map<void *, WaitQueue> g_tokens;

// Join completion and deadline expiry share g_waitMu, but use separate
// registrations from IOCP tokens. Both lists hold stack nodes only until settlement.
struct JoinWaiter {
  thesis::sched::WaitNode node;
  ThesisTaskBlock *target = nullptr;
  void *clock = nullptr;
  int64_t deadline = 0;
  bool timedOut = false;
  std::list<JoinWaiter *>::iterator joinLink;
  std::list<JoinWaiter *>::iterator timerLink;
};
std::list<JoinWaiter *> g_timers;
std::condition_variable g_timerCv;

thread_local ThesisTaskBlock *t_threadTask = nullptr;

std::atomic<int64_t> g_steals{0};
std::atomic<int64_t> g_stealsTaken{0};
std::atomic<int64_t> g_yields{0};
std::atomic<int64_t> g_parks{0};
std::atomic<int64_t> g_wakes{0};
std::atomic<int64_t> g_localRuns{0};
std::atomic<int64_t> g_globalRuns{0};
std::atomic<int64_t> g_fibers{0};
std::atomic<int64_t> g_stackReserved{0};
std::atomic<int64_t> g_stackCommitted{0};
std::atomic<uint32_t> g_generation{0};

/// 本线程是不是 worker（不是就说明我们在主线程/外部线程上）。
thread_local Worker *t_worker = nullptr;

struct Worker {
  uint32_t index = 0;
  /// 本地双端队列的锁。自己的压/取也在锁内：一次**无竞争**的 mutex 约 20 ns，
  /// 比 Chase-Lev 那套原子协议好验证；窃取只在空闲时发生，竞争极小。
  /// 换成无锁双端队列是纯局部改动（替换下面四个函数），不必动别处。
  std::mutex mu;
  std::deque<ThesisTaskBlock *> local;
  /// 空闲纤程（栈）复用池。10 万任务创建/销毁时，栈的 VirtualAlloc 次数收敛到
  /// 「同时活着的任务数」这个量级。
  std::vector<FiberCtx *> spare;
  ThesisTaskBlock *current = nullptr;
  void *scheduler = nullptr;  // 本线程的主纤程
  std::atomic<bool> localReady{false};
  // Defer requeueing a yielding fiber until a different runnable task can be selected.
  ThesisTaskBlock *yielded = nullptr;
  bool lastRunWasGlobal = false;
  uint32_t ticks = 0;
};

struct FiberCtx {
  Worker *owner = nullptr;
  void *scheduler = nullptr;
  ThesisTaskBlock *pending = nullptr;
  bool firstRun = false;
  int64_t budget = 0;
#ifdef _WIN32
  void *handle = nullptr;
#else
  ucontext_t ctx;
  void *stackMemory = nullptr;
  size_t stackSize = 0;
#endif
  thesis::memory::ReleaseQueue releases;
};

/// 空闲池上限：一个 worker 最多留这么多块栈。超出的直接销毁，避免「曾经有
/// 十万任务同时跑」的峰值把虚拟地址一直攥在手里。
constexpr size_t kMaxSpareFibers = 64;

// ---------------------------------------------------------------------------
// 前向声明
// ---------------------------------------------------------------------------

[[noreturn]] void trapNow(const char *reason) noexcept;
void notifySleepers() noexcept;
void enqueueRunnable(ThesisTaskBlock *task) noexcept;
void switchAway(Worker *worker) noexcept;
void switchInto(FiberCtx *ctx) noexcept;
void runBody(ThesisTaskBlock *task) noexcept;
void finishTask(ThesisTaskBlock *task) noexcept;
void *joinTask(ThesisTaskBlock *task) noexcept;
FiberCtx *acquireFiber(Worker *worker) noexcept;
void recycleFiber(Worker *worker, FiberCtx *ctx) noexcept;
FiberCtx *createFiber(Worker *worker) noexcept;
void destroyFiber(FiberCtx *ctx) noexcept;
void freeBlock(ThesisTaskBlock *task) noexcept;

[[noreturn]] void trapNow(const char *reason) noexcept {
  thesis_trap(reason, nullptr, 0, nullptr);
}

void notifySleepers() noexcept { g_sleepCv.notify_all(); }

// ---------------------------------------------------------------------------
// 栈后端：Windows Fiber（POSIX 用 ucontext 顶上，语义相同）
// ---------------------------------------------------------------------------

/// 绑上这一块栈的预算：让 `thesis_stack_check` 认「当前任务的栈」而不是主线程的。
///
/// 为什么必须做：`thesis_stack_init` 在 `main` 里记的是主线程栈上的一个地址，
/// 而任务跑在另一块栈上。不重新绑的话，一次递归函数的入口检查会拿两块互不相干
/// 的地址相减，要么永远不报、要么立刻误报「栈溢出」。
void bindStackBudget(FiberCtx *ctx, ThesisTaskBlock *task) noexcept {
#ifdef _WIN32
  // 在纤程自己的栈上读 TEB：StackBase/StackLimit 已经被 SwitchToFiber 换成这块
  // 栈的真实上下界，正是设计 §3.2 要维护的那两个字段（系统替我们维护）。
  auto *tib = reinterpret_cast<NT_TIB *>(NtCurrentTeb());
  task->stack_hi = reinterpret_cast<void *>(tib->StackBase);
  task->stack_lo = reinterpret_cast<void *>(tib->StackLimit);
  thesis_stack_bind(reinterpret_cast<char *>(tib->StackBase), ctx->budget);
#else
  char probe = 0;
  task->stack_hi = static_cast<void *>(&probe + 1);
  task->stack_lo = static_cast<void *>(static_cast<char *>(&probe) - ctx->budget);
  thesis_stack_bind(&probe, ctx->budget);
#endif
}

/// 任务被切回来时重新绑一次预算：中间可能跑过别的任务（把线程局部的栈基准
/// 改成了它们那块栈），所以每次恢复都要按「我现在在哪块栈上」重来一次。
/// 代价是一次 TEB 读 + 两次写，相对一次切换可以忽略。
void rebindStack(ThesisTaskBlock *task) noexcept {
  if (task->fiber != nullptr) bindStackBudget(task->fiber, task);
}

#ifdef _WIN32
/// 纤程入口。**永远不返回**：任务跑完就切回调度器；下次被切进来时从
/// `SwitchToFiber` 之后继续（回到循环头取下一个任务）——这块栈因此可以复用。
VOID CALLBACK fiberMain(LPVOID parameter) {
  auto *ctx = static_cast<FiberCtx *>(parameter);
  for (;;) {
    ThesisTaskBlock *task = ctx->pending;
    ctx->pending = nullptr;
    bindStackBudget(ctx, task);
    ctx->firstRun = false;
    runBody(task);
    // 到这里任务已经跑完（`runBody` 里唤醒过等待者），**不再碰 task**：
    // 父任务可能已经销毁句柄。
    SwitchToFiber(ctx->scheduler);
  }
}
#else
/// POSIX 版本的纤程入口（ucontext）。同样的循环：任务跑完切回调度器，
/// 下次被切进来时从 swapcontext 之后继续。
void fiberMainPosix(FiberCtx *ctx) {
  for (;;) {
    ThesisTaskBlock *task = ctx->pending;
    ctx->pending = nullptr;
    bindStackBudget(ctx, task);
    ctx->firstRun = false;
    runBody(task);
    swapcontext(&ctx->ctx, static_cast<ucontext_t *>(ctx->scheduler));
  }
}
#endif

FiberCtx *createFiber(Worker *worker) noexcept {
  auto *ctx = new (std::nothrow) FiberCtx;
  if (ctx == nullptr) trapNow("内存耗尽");
  const StackConfig config = stackConfig();
  ctx->owner = worker;
  ctx->scheduler = worker->scheduler;
  ctx->budget = config.budget;
#ifdef _WIN32
  // FIBER_FLAG_FLOAT_SWITCH：切换时连浮点状态一起保存/恢复（x64 上是空操作，
  // x86 上必须，否则任务之间会串 x87 状态）。
  void *handle = CreateFiberEx(static_cast<SIZE_T>(config.commit),
                               static_cast<SIZE_T>(config.reserve),
                               FIBER_FLAG_FLOAT_SWITCH, fiberMain, ctx);
  if (handle == nullptr) {
    const DWORD code = GetLastError();
    delete ctx;
    // 预留失败（地址空间不足/提交限制）是运行时错误：不许静默降级成线程栈，
    // 那会改变规模上限却看不出来。
    trapNow(code == ERROR_NOT_ENOUGH_MEMORY || code == ERROR_COMMITMENT_LIMIT
                ? "无法创建任务栈（虚拟地址或提交额度不足）"
                : "无法创建任务栈");
  }
  ctx->handle = handle;
#else
  const size_t size = static_cast<size_t>(config.reserve > 0 ? config.reserve : 1024 * 1024);
  ctx->stackMemory = std::malloc(size);
  if (ctx->stackMemory == nullptr) {
    delete ctx;
    trapNow("无法创建任务栈（内存不足）");
  }
  ctx->stackSize = size;
  if (getcontext(&ctx->ctx) != 0) {
    std::free(ctx->stackMemory);
    delete ctx;
    trapNow("无法创建任务栈");
  }
  ctx->ctx.uc_stack.ss_sp = ctx->stackMemory;
  ctx->ctx.uc_stack.ss_size = size;
  ctx->ctx.uc_link = nullptr;
  makecontext(&ctx->ctx, reinterpret_cast<void (*)()>(&fiberMainPosix), 1,
              reinterpret_cast<uintptr_t>(ctx));
#endif
  g_fibers.fetch_add(1, std::memory_order_relaxed);
  g_stackReserved.fetch_add(config.reserve, std::memory_order_relaxed);
  g_stackCommitted.fetch_add(config.commit, std::memory_order_relaxed);
  return ctx;
}

void destroyFiber(FiberCtx *ctx) noexcept {
  if (ctx == nullptr) return;
  const StackConfig config = stackConfig();
#ifdef _WIN32
  if (ctx->handle != nullptr) DeleteFiber(ctx->handle);
#else
  std::free(ctx->stackMemory);
#endif
  delete ctx;
  g_fibers.fetch_sub(1, std::memory_order_relaxed);
  g_stackReserved.fetch_sub(config.reserve, std::memory_order_relaxed);
  g_stackCommitted.fetch_sub(config.commit, std::memory_order_relaxed);
}

FiberCtx *acquireFiber(Worker *worker) noexcept {
  if (!worker->spare.empty()) {
    FiberCtx *ctx = worker->spare.back();
    worker->spare.pop_back();
    return ctx;
  }
  return createFiber(worker);
}

void recycleFiber(Worker *worker, FiberCtx *ctx) noexcept {
  ctx->pending = nullptr;
  ctx->firstRun = false;
  if (!ctx->releases.entries.empty() || ctx->releases.draining)
    trapNow("任务完成时释放队列未排空");
  // A wide graph may have grown this queue; do not retain arbitrary storage
  // on each idle fiber in the pool.
  if (ctx->releases.entries.capacity() > 256) {
    thesis::memory::ReleaseQueue empty;
    ctx->releases.entries.swap(empty.entries);
  }
  if (worker->spare.size() < kMaxSpareFibers) {
    worker->spare.push_back(ctx);
    return;
  }
  destroyFiber(ctx);
}

#ifdef _WIN32
/// 从当前任务切回本线程的调度循环。任务自己的栈还在，下次切回来继续。
void switchAway(Worker *worker) noexcept { SwitchToFiber(worker->scheduler); }

/// 把当前 worker 切进某个任务的栈；任务结束/挂起时它自己切回来。
void switchInto(FiberCtx *ctx) noexcept { SwitchToFiber(ctx->handle); }
#else
void switchAway(Worker *worker) noexcept {
  auto *taskCtx = reinterpret_cast<ucontext_t *>(&worker->current->fiber->ctx);
  swapcontext(taskCtx, static_cast<ucontext_t *>(worker->scheduler));
}

void switchInto(FiberCtx *ctx) noexcept {
  swapcontext(static_cast<ucontext_t *>(ctx->scheduler), &ctx->ctx);
}
#endif

// ---------------------------------------------------------------------------
// 队列：本地双端队列 + 全局注入队列 + 批量窃取
// ---------------------------------------------------------------------------

void pushLocal(Worker *worker, ThesisTaskBlock *task) noexcept {
  std::lock_guard<std::mutex> guard(worker->mu);
  worker->local.push_back(task);
  worker->localReady.store(true, std::memory_order_relaxed);
}

void pushGlobal(ThesisTaskBlock *task) noexcept {
  std::lock_guard<std::mutex> guard(g_injectMu);
  g_inject.push_back(task);
  g_injectReady.store(true, std::memory_order_relaxed);
}

ThesisTaskBlock *popGlobal() noexcept {
  std::lock_guard<std::mutex> guard(g_injectMu);
  if (g_inject.empty()) return nullptr;
  ThesisTaskBlock *task = g_inject.front();
  g_inject.pop_front();
  g_injectReady.store(!g_inject.empty(), std::memory_order_relaxed);
  return task;
}

ThesisTaskBlock *popLocal(Worker *worker, bool oldest) noexcept {
  std::lock_guard<std::mutex> guard(worker->mu);
  if (worker->local.empty()) return nullptr;
  ThesisTaskBlock *task = oldest ? worker->local.front() : worker->local.back();
  if (oldest) worker->local.pop_front();
  else worker->local.pop_back();
  worker->localReady.store(!worker->local.empty(), std::memory_order_relaxed);
  return task;
}

/// 唤醒/完成后把任务放回可运行队列。
///
/// 首要选择是**原 worker 的本地队列**：任务的栈绑在那个 worker 上（同一块栈
/// 不能同时被两个线程跑），所以不能随便让别的 worker 抢。
void enqueueRunnable(ThesisTaskBlock *task) noexcept {
  if (task->owner != nullptr) {
    pushLocal(task->owner, task);
  } else {
    pushGlobal(task);
  }
  notifySleepers();
}

/// 窃取一次：从受害者队头（最老的一端）**一次搬一半**，避免每个任务一次原子
/// 操作。先搬进临时数组、放掉受害者的锁，再把其余的压到自己队列的头部；
/// 第一个直接返回给调用方跑（省一次入队出队）。
ThesisTaskBlock *stealBatch(Worker *self, const std::vector<Worker *> &all) noexcept {
  const size_t count = all.size();
  if (count < 2) return nullptr;
  for (size_t offset = 1; offset < count; ++offset) {
    Worker *victim = all[(self->index + offset) % static_cast<uint32_t>(count)];
    std::vector<ThesisTaskBlock *> taken;
    {
      std::lock_guard<std::mutex> guard(victim->mu);
      if (victim->local.empty()) continue;
      // **只偷队头那一段「还没绑定栈」的任务**。
      //
      // 已经跑过一次（`fiber != nullptr`）的任务绑在它的 owner 栈上，同一块栈
      // 不能同时在两个线程上；唤醒也只投回 owner 的本地队列。本地队列是混合的
      // （新 spawn 的在尾部、唤醒的在尾部、也可能有更早的未绑定任务在头部），
      // 所以按**前缀**截取：遇到第一个绑定过的就停，不越过它去偷后面的。
      // 保守，但正确 —— 跳过队头会让「最早的任务」饿死，越过绑定任务则会崩。
      const size_t want = std::max<size_t>(1, victim->local.size() / 2);
      size_t take = 0;
      while (take < want && take < victim->local.size() &&
             victim->local[take]->fiber == nullptr)
        ++take;
      if (take == 0) continue;
      taken.reserve(take);
      for (size_t i = 0; i < take; ++i) {
        taken.push_back(victim->local.front());
        victim->local.pop_front();
      }
      victim->localReady.store(!victim->local.empty(), std::memory_order_relaxed);
    }
    if (taken.empty()) continue;
    ThesisTaskBlock *first = taken.front();
    if (taken.size() > 1) {
      std::lock_guard<std::mutex> guard(self->mu);
      // 倒着压到头部：保持它们原来的先后（最早的还在最前）。
      for (size_t i = taken.size(); i-- > 1;) self->local.push_front(taken[i]);
      self->localReady.store(true, std::memory_order_relaxed);
    }
    g_steals.fetch_add(1, std::memory_order_relaxed);
    g_stealsTaken.fetch_add(static_cast<int64_t>(taken.size()), std::memory_order_relaxed);
    return first;
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// 任务执行
// ---------------------------------------------------------------------------

/// 在任务栈上跑用户代码。返回前唤醒等待它的任务/线程，然后由纤程入口切回。
void runBody(ThesisTaskBlock *task) noexcept {
  task->state.store(kTaskRunning, std::memory_order_relaxed);
  task->entry(task->context, task->result);
  // 上下文里的实参归任务（A 期语义）：编译器生成的 thunk 已经释放了被调方
  // 收养之外的那些，这里释放上下文块本身。
  std::free(task->context);
  task->context = nullptr;
  // Stay inside the task/domain until every descriptor callback has completed.
  // Between batches let ready peers run without publishing kTaskDone yet.
  while (thesis_drain_pending()) thesis_safepoint();
  finishTask(task);
}

ThesisTaskBlock *currentFiberTask() noexcept {
  return t_worker != nullptr ? t_worker->current : nullptr;
}

ThesisTaskBlock *currentTask() noexcept {
  return t_worker != nullptr ? t_worker->current : t_threadTask;
}

// Settle a wait under g_waitMu. Clear the active link before publishing the
// wakeup so a concurrent notifier or canceller cannot enqueue the same fiber.
void settleWait(sched::WaitNode &node, bool notified) noexcept {
  if (node.notified || (node.cancellable && node.task == nullptr)) return;
  node.notified = notified;
  auto *task = node.task;
  node.task = nullptr;
  if (task != nullptr) task->activeWait = nullptr;
  if (task != nullptr && task->fiber != nullptr) {
    task->state.store(kTaskRunnable, std::memory_order_release);
    g_wakes.fetch_add(1, std::memory_order_relaxed);
    enqueueRunnable(task);
  } else {
    // Notify while holding the mutex that protects the predicate and node lifetime.
    node.cv.notify_one();
  }
}

bool waitLocked(sched::WaitNode &node, bool cancellable,
                std::unique_lock<std::mutex> &lock) noexcept {
  auto *current = currentTask();
  if (node.notified) return true;
  if (current != nullptr && cancellable && current->cancelled.load(std::memory_order_relaxed)) {
    node.cancellable = true;  // Mark settled before a late notification can arrive.
    return false;
  }
  if (current != nullptr) {
    node.cancellable = cancellable;
    node.task = current;
    current->activeWait = &node;
  }
  if (currentFiberTask() == nullptr) {
    node.cv.wait(lock, [&] { return node.notified || (current != nullptr && node.task == nullptr); });
  } else {
    current->state.store(kTaskParked, std::memory_order_release);
    g_parks.fetch_add(1, std::memory_order_relaxed);
    lock.unlock();
    switchAway(t_worker);
    rebindStack(current);
    lock.lock();
  }
  return node.notified;
}

void cancelLocked(ThesisTaskBlock *task) noexcept {
  if (task->state.load(std::memory_order_relaxed) == kTaskDone) return;
  task->cancelled.store(true, std::memory_order_release);
  auto *node = task->activeWait;
  if (node != nullptr && node->cancellable) settleWait(*node, false);
}

void finishTask(ThesisTaskBlock *task) noexcept {
  std::lock_guard<std::mutex> guard(g_waitMu);
  task->state.store(kTaskDone, std::memory_order_release);
  while (!task->joiners.empty()) {
    auto &waiter = *task->joiners.front();
    task->joiners.pop_front();
    if (waiter.target != nullptr) {
      g_timers.erase(waiter.timerLink);
      g_timerCv.notify_one();
    }
    settleWait(waiter.node, true);
  }
}

void freeBlock(ThesisTaskBlock *task) noexcept {
  delete task;
}

void threadMain(ThesisTaskBlock *task) noexcept {
  thesis_memory_profile_disable_thread();
  t_threadTask = task;
  const auto domain = task->domain;
  const void *previous = domain.exchange != nullptr ? domain.exchange(domain.value) : nullptr;
  task->state.store(kTaskRunning, std::memory_order_relaxed);
  task->entry(task->context, task->result);
  std::free(task->context);
  task->context = nullptr;
  thesis_drain();
  if (domain.exchange != nullptr) (void)domain.exchange(previous);
  t_threadTask = nullptr;
  finishTask(task);
}

void joinThread(ThesisTaskBlock *task) noexcept {
  if (sched::threadBackend())
    std::call_once(task->threadJoined, [task] { task->thread.join(); });
}

void *joinTask(ThesisTaskBlock *task) noexcept {
  if (task == currentTask()) trapNow("任务不能等待自己");
  {
    std::unique_lock<std::mutex> lock(g_waitMu);
    if (task->state.load(std::memory_order_relaxed) != kTaskDone) {
      JoinWaiter waiter;
      task->joiners.push_back(&waiter);
      (void)waitLocked(waiter.node, false, lock);
    }
  }
  joinThread(task);
  return task->result;
}

// Clock decides expiry; a relative CV wait only schedules the next check.
// The bounded intervals follow wall-clock adjustments and fake-clock advances.
class Timer {
 public:
  static void ensureStarted() { static Timer timer; }

 private:
  Timer() : thread_([this] { run(); }) {}

  ~Timer() {
    {
      std::lock_guard<std::mutex> lock(g_waitMu);
      stop_ = true;
      g_timerCv.notify_one();
    }
    thread_.join();
  }

  void run() noexcept {
    std::unique_lock<std::mutex> lock(g_waitMu);
    while (!stop_) {
      if (g_timers.empty()) {
        g_timerCv.wait(lock, [this] { return stop_ || !g_timers.empty(); });
        continue;
      }
      uint64_t delay = 1000;
      for (auto it = g_timers.begin(); it != g_timers.end();) {
        auto &waiter = **it;
        const int64_t now = thesis_clock_now_millis(waiter.clock);
        if (now < waiter.deadline) {
          // With deadline > now the unsigned difference is exact even across zero.
          const auto remaining = static_cast<uint64_t>(waiter.deadline) - static_cast<uint64_t>(now);
          delay = std::min(delay, remaining);
          if (waiter.clock != nullptr) delay = std::min<uint64_t>(delay, 2);
          ++it;
          continue;
        }
        auto *target = waiter.target;
        it = g_timers.erase(it);
        target->joiners.erase(waiter.joinLink);
        waiter.timedOut = true;
        cancelLocked(target);
        settleWait(waiter.node, true);
      }
      if (!g_timers.empty()) g_timerCv.wait_for(lock, std::chrono::milliseconds(delay));
    }
  }

  bool stop_ = false;
  std::thread thread_;
};

bool joinTaskUntil(ThesisTaskBlock *task, void *clock, int64_t deadline) noexcept {
  if (task == currentTask()) trapNow("任务不能等待自己");
  bool timedOut = false;
  {
    std::unique_lock<std::mutex> lock(g_waitMu);
    // Already completed takes precedence over an expired deadline.
    if (task->state.load(std::memory_order_relaxed) != kTaskDone) {
      if (thesis_clock_now_millis(clock) >= deadline) {
        cancelLocked(task);
        timedOut = true;
      } else {
        try {
          Timer::ensureStarted();
        } catch (...) {
          lock.unlock();
          trapNow("无法创建定时器线程");
        }
        JoinWaiter waiter;
        waiter.target = task;
        waiter.clock = clock;
        waiter.deadline = deadline;
        waiter.joinLink = task->joiners.insert(task->joiners.end(), &waiter);
        waiter.timerLink = g_timers.insert(g_timers.end(), &waiter);
        g_timerCv.notify_one();
        (void)waitLocked(waiter.node, false, lock);
        timedOut = waiter.timedOut;
      }
    }
  }
  if (timedOut) (void)joinTask(task);  // Return only after the cancelled task finishes cleanup.
  else joinThread(task);
  return !timedOut;
}

/// 把任务派发到它自己的栈上跑，直到它结束或挂起。
void runTask(Worker *worker, ThesisTaskBlock *task) noexcept {
  const bool fresh = task->fiber == nullptr;
  if (fresh) {
    task->fiber = acquireFiber(worker);
    task->owner = worker;
    task->started = false;
  }
  FiberCtx *ctx = task->fiber;
  // 只有「第一次派发」才交任务给纤程入口；恢复的任务停在 `runBody` 里面，
  // 它读不到、也不需要 `pending`（在这里塞进去会让同一个任务跑第二遍）。
  ctx->pending = fresh ? task : nullptr;
  ctx->firstRun = !task->started;
  task->started = true;
  task->state.store(kTaskRunning, std::memory_order_relaxed);
  worker->current = task;
  // 派发引用：从切进去到切回来之间，就算父任务同时销毁句柄，控制块也不会被
  // 提前释放。
  task->refs.fetch_add(1, std::memory_order_relaxed);
  const auto domain = task->domain;
  const void *previousDomain = domain.exchange != nullptr ? domain.exchange(domain.value) : nullptr;
  auto *previousQueue = thesis::memory::exchangeReleaseQueue(&ctx->releases);
  switchInto(ctx);
  // Back on the scheduler stack: restore the scheduler queue/domain, never
  // process a fiber's pending releases under another task's type table.
  (void)thesis::memory::exchangeReleaseQueue(previousQueue);
  if (domain.exchange != nullptr) (void)domain.exchange(previousDomain);
  worker->current = nullptr;
  if (task->state.load(std::memory_order_acquire) == kTaskDone) {
    // 栈已经清空（任务跑完了），回收进空闲池；挂起的任务保留自己的栈。
    recycleFiber(worker, ctx);
    task->fiber = nullptr;
  }
  if (task->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) freeBlock(task);
}

void idleWait() noexcept {
  std::unique_lock<std::mutex> lock(g_sleepMu);
  g_sleepCv.wait_for(lock, std::chrono::milliseconds(1));
}

}  // namespace thesis::sched_detail

namespace thesis::sched_detail {

/// 全部 worker 的只读表：`start()` 填好之后不再变，工作窃取从这里选目标。
std::vector<Worker *> *g_allWorkers = nullptr;

/// worker 主循环：本地 → 全局 → 窃取；都没有就睡 1 ms 再自查。
void workerMain(Worker *worker) noexcept {
  t_worker = worker;
  // 工作线程不许写内存采样文件（否则会截断主线程正在写的那个）；A 期在任务
  // 线程里做的是同一件事。
  thesis_memory_profile_disable_thread();
#ifdef _WIN32
  worker->scheduler = ConvertThreadToFiber(nullptr);
  if (worker->scheduler == nullptr && GetLastError() == ERROR_ALREADY_FIBER)
    worker->scheduler = GetCurrentFiber();
  if (worker->scheduler == nullptr) trapNow("无法把工作线程转成纤程");
#else
  ucontext_t schedulerContext{};
  worker->scheduler = &schedulerContext;
#endif
  const std::vector<Worker *> all = *g_allWorkers;  // 只读快照
  for (;;) {
    ThesisTaskBlock *task = nullptr;
    int source = 0;  // 0 = 本地队列，1 = 全局队列，2 = 窃取
    // A yield alternates priority between injection and local work. Normal
    // dispatch keeps LIFO locality, with periodic probes for old work.
    auto *yielded = worker->yielded;
    worker->yielded = nullptr;
    const auto tick = (++worker->ticks) & 15u;
    if (yielded != nullptr ? !worker->lastRunWasGlobal : tick == 0) {
      task = popGlobal();
      if (task != nullptr) source = 1;
    }
    if (task == nullptr) {
      task = popLocal(worker, yielded != nullptr || tick == 8);
      if (task != nullptr) source = 0;
    }
    if (task == nullptr) {
      task = popGlobal();
      if (task != nullptr) source = 1;
    }
    if (yielded != nullptr) {
      if (task == nullptr) task = yielded;
      else pushLocal(worker, yielded);
    }
    if (task == nullptr) {
      task = stealBatch(worker, all);
      if (task != nullptr) source = 2;
    }
    if (task == nullptr) {
      if (g_stop.load(std::memory_order_acquire)) break;
      idleWait();
      continue;
    }
    worker->lastRunWasGlobal = source == 1;
    runTask(worker, task);
    if (source == 0)
      g_localRuns.fetch_add(1, std::memory_order_relaxed);
    else
      g_globalRuns.fetch_add(1, std::memory_order_relaxed);
  }
  // 退出前销毁空闲栈（真实申请的虚拟地址要还回去），再排空释放队列。
  for (FiberCtx *ctx : worker->spare) destroyFiber(ctx);
  worker->spare.clear();
  thesis_drain();
#ifdef _WIN32
  ConvertFiberToThread();
#endif
  t_worker = nullptr;
}

// ---------------------------------------------------------------------------
// 调度器对象：惰性启动 + 退出时收尾
// ---------------------------------------------------------------------------

class Scheduler {
 public:
  static Scheduler &instance() {
    static Scheduler scheduler;
    return scheduler;
  }

  /// 第一次 `spawn` 时启动；之后是空操作（`call_once` 保证一次）。
  void ensureStarted() {
    std::call_once(startOnce_, [this] { start(); });
  }

  int workerCount() const { return count_; }

  std::vector<Worker *> &workers() { return all_; }

 private:
  void start();
  ~Scheduler();

  std::once_flag startOnce_;
  std::vector<std::unique_ptr<Worker>> owned_;
  std::vector<Worker *> all_;
  std::vector<std::thread> threads_;
  int count_ = 0;
};

void Scheduler::start() {
  count_ = configuredWorkers();
  all_.reserve(static_cast<size_t>(count_));
  for (int i = 0; i < count_; ++i) {
    auto worker = std::make_unique<Worker>();
    worker->index = static_cast<uint32_t>(i);
    all_.push_back(worker.get());
    owned_.push_back(std::move(worker));
  }
  g_allWorkers = &all_;
  threads_.reserve(static_cast<size_t>(count_));
  for (int i = 0; i < count_; ++i) {
    Worker *worker = all_[static_cast<size_t>(i)];
    try {
      threads_.emplace_back(workerMain, worker);
    } catch (...) {
      // 线程创建失败不许静默降级（A 期的同一条规矩）。
      g_stop.store(true, std::memory_order_release);
      notifySleepers();
      for (std::thread &thread : threads_)
        if (thread.joinable()) thread.join();
      threads_.clear();
      trapNow("无法创建工作线程");
    }
  }
}

Scheduler::~Scheduler() {
  if (threads_.empty()) return;
  g_stop.store(true, std::memory_order_release);
  notifySleepers();
  for (std::thread &thread : threads_)
    if (thread.joinable()) thread.join();
  threads_.clear();
}

}  // namespace thesis::sched_detail

// ---------------------------------------------------------------------------
// 对外 API
// ---------------------------------------------------------------------------

using thesis::sched_detail::Scheduler;
using thesis::sched_detail::Worker;

extern "C" void thesis_sched_park(void *token) noexcept {
  Worker *worker = thesis::sched_detail::t_worker;
  ThesisTaskBlock *current = worker != nullptr ? worker->current : nullptr;
  // 不在任务里就没有可以挂起的栈：静默返回（测试会断言这一点）。
  if (current == nullptr) return;
  bool parked = false;
  {
    std::lock_guard<std::mutex> guard(thesis::sched_detail::g_waitMu);
    auto &queue = thesis::sched_detail::g_tokens[token];
    if (queue.permits > 0) {
      // 唤醒先到：这次 park 立刻过，不阻塞。
      if (--queue.permits == 0 && queue.waiters.empty())
        thesis::sched_detail::g_tokens.erase(token);
    } else {
      current->waitToken = token;
      current->state.store(kTaskParked, std::memory_order_release);
      queue.waiters.push_back(current);
      parked = true;
    }
  }
  if (!parked) return;
  thesis::sched_detail::g_parks.fetch_add(1, std::memory_order_relaxed);
  thesis::sched_detail::switchAway(worker);
  thesis::sched_detail::rebindStack(current);
  current->waitToken = nullptr;
  current->state.store(kTaskRunning, std::memory_order_relaxed);
}

extern "C" void thesis_sched_wake(void *token) noexcept {
  std::vector<ThesisTaskBlock *> batch;
  {
    std::lock_guard<std::mutex> guard(thesis::sched_detail::g_waitMu);
    auto found = thesis::sched_detail::g_tokens.find(token);
    if (found == thesis::sched_detail::g_tokens.end() ||
        found->second.waiters.empty()) {
      // 没有停放者：记一次许可，下一次 park 立刻返回。
      if (found == thesis::sched_detail::g_tokens.end())
        thesis::sched_detail::g_tokens[token].permits = 1;
      else
        ++found->second.permits;
      thesis::sched_detail::g_wakes.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    // 有停放者：广播，一次性全放回去。
    batch.swap(found->second.waiters);
    if (found->second.permits == 0) thesis::sched_detail::g_tokens.erase(found);
  }
  thesis::sched_detail::g_wakes.fetch_add(1, std::memory_order_relaxed);
  for (ThesisTaskBlock *task : batch) {
    task->state.store(kTaskRunnable, std::memory_order_release);
    thesis::sched_detail::enqueueRunnable(task);
  }
}

extern "C" void thesis_sched_yield() noexcept {
  Worker *worker = thesis::sched_detail::t_worker;
  ThesisTaskBlock *current = worker != nullptr ? worker->current : nullptr;
  if (current == nullptr) return;
  // Process at most one batch before letting another task run; remaining
  // objects stay with this fiber and its type domain until it resumes.
  if (thesis_drain_pending()) thesis_drain_step(0, 0);
  current->state.store(kTaskRunnable, std::memory_order_release);
  worker->yielded = current;
  thesis::sched_detail::g_yields.fetch_add(1, std::memory_order_relaxed);
  thesis::sched_detail::switchAway(worker);
  thesis::sched_detail::rebindStack(current);
  current->state.store(kTaskRunning, std::memory_order_relaxed);
}

extern "C" int64_t thesis_sched_in_task() noexcept {
  Worker *worker = thesis::sched_detail::t_worker;
  return worker != nullptr && worker->current != nullptr ? 1 : 0;
}

extern "C" void thesis_safepoint() noexcept {
  Worker *worker = thesis::sched_detail::t_worker;
  if (worker == nullptr || worker->current == nullptr) return;
  // The mutex protects the actual dequeue. These hints are only for deciding
  // whether to yield, and producers set them even when there is only one worker.
  if (worker->localReady.load(std::memory_order_relaxed) ||
      thesis::sched_detail::g_injectReady.load(std::memory_order_relaxed)) {
    thesis_sched_yield();
  } else if (thesis_drain_pending()) {
    thesis_drain_step(0, 0);
  }
}

extern "C" int64_t thesis_sched_workers() noexcept {
  // 不启动线程：没 spawn 过就是 0（目标 2 的可测形式）。
  if (thesis::sched_detail::g_allWorkers == nullptr) return 0;
  return static_cast<int64_t>(thesis::sched_detail::g_allWorkers->size());
}

extern "C" void thesis_sched_stats(ThesisSchedStats *out) noexcept {
  if (out == nullptr) return;
  using namespace thesis::sched_detail;
  out->workers = thesis_sched_workers();
  out->steals = g_steals.load(std::memory_order_relaxed);
  out->steals_taken = g_stealsTaken.load(std::memory_order_relaxed);
  out->yields = g_yields.load(std::memory_order_relaxed);
  out->parks = g_parks.load(std::memory_order_relaxed);
  out->wakes = g_wakes.load(std::memory_order_relaxed);
  out->local_runs = g_localRuns.load(std::memory_order_relaxed);
  out->global_runs = g_globalRuns.load(std::memory_order_relaxed);
  out->live_tasks = thesis_live_tasks();
  out->fibers = g_fibers.load(std::memory_order_relaxed);
  out->stack_reserved = g_stackReserved.load(std::memory_order_relaxed);
  out->stack_committed = g_stackCommitted.load(std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// 任务控制块的生命周期（task.cpp 用）
// ---------------------------------------------------------------------------

namespace thesis::sched {
using thesis::sched_detail::Scheduler;

bool threadBackend() noexcept {
  static const bool useThreads = [] {
    const char *env = std::getenv("THESIS_SCHED");
    if (env != nullptr && std::strcmp(env, "thread") == 0) return true;
#if defined(__APPLE__) && defined(__aarch64__)
    // Apple's ucontext routines are not usable for fiber switching on arm64;
    // the one-to-one thread backend preserves spawn/join semantics.
    return true;
#endif
    return false;
  }();
  return useThreads;
}

ThesisTaskBlock *createTask(ThesisTaskEntry entry, void *context, int64_t result_size,
                            ThesisTaskDrop drop, TaskTypeDomain domain) noexcept {
  if (entry == nullptr || result_size <= 0) thesis::sched_detail::trapNow("运行时内部错误");
  auto *task = new (std::nothrow) ThesisTaskBlock;
  if (task == nullptr) {
    std::free(context);
    thesis::sched_detail::trapNow("内存耗尽");
  }
  // 清零：工作线程还没写结果就触发陷阱时（进程反正会退出），析构读到的不是
  // 未初始化内存。
  task->result = std::calloc(1, static_cast<size_t>(result_size));
  if (task->result == nullptr) {
    delete task;
    std::free(context);
    thesis::sched_detail::trapNow("内存耗尽");
  }
  task->resultBytes = result_size;
  task->entry = entry;
  task->context = context;
  task->drop = drop;
  task->domain = domain;
  task->generation = thesis::sched_detail::g_generation.fetch_add(1) + 1;
  return task;
}

void submit(ThesisTaskBlock *task) noexcept {
  if (task == nullptr) return;
  if (threadBackend()) {
    try {
      task->thread = std::thread(thesis::sched_detail::threadMain, task);
    } catch (...) {
      std::free(task->context);
      std::free(task->result);
      delete task;
      thesis::sched_detail::trapNow("无法创建任务线程");
    }
    return;
  }
  // 惰性启动：第一次 spawn 才建工作线程。
  Scheduler::instance().ensureStarted();
  if (thesis::sched_detail::t_worker != nullptr) {
    thesis::sched_detail::pushLocal(thesis::sched_detail::t_worker, task);
    thesis::sched_detail::notifySleepers();
  } else {
    thesis::sched_detail::pushGlobal(task);
    thesis::sched_detail::notifySleepers();
  }
}

bool wait(WaitNode &node, bool cancellable) noexcept {
  std::unique_lock<std::mutex> lock(sched_detail::g_waitMu);
  return sched_detail::waitLocked(node, cancellable, lock);
}

void notify(WaitNode &node) noexcept {
  std::lock_guard<std::mutex> lock(sched_detail::g_waitMu);
  sched_detail::settleWait(node, true);
}

void *join(ThesisTaskBlock *task) noexcept { return sched_detail::joinTask(task); }

bool joinUntil(ThesisTaskBlock *task, void *clock, int64_t deadline) noexcept {
  return sched_detail::joinTaskUntil(task, clock, deadline);
}

void cancel(ThesisTaskBlock *task) noexcept {
  std::lock_guard<std::mutex> lock(sched_detail::g_waitMu);
  sched_detail::cancelLocked(task);
}

bool cancelled() noexcept {
  const auto *task = sched_detail::currentTask();
  return task != nullptr && task->cancelled.load(std::memory_order_acquire);
}

const std::atomic<bool> *cancellationToken() noexcept {
  const auto *task = sched_detail::currentTask();
  return task == nullptr ? nullptr : &task->cancelled;
}

void destroy(ThesisTaskBlock *task) noexcept {
  if (task == nullptr) return;
  cancel(task);
  (void)sched_detail::joinTask(task);
  if (task->drop != nullptr) task->drop(task->result);
  std::free(task->result);
  task->result = nullptr;
  if (task->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) thesis::sched_detail::freeBlock(task);
}

void drain() noexcept { thesis_drain(); }

}  // namespace thesis::sched
