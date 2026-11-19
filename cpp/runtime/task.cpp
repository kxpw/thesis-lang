#include "task.h"
#include "memory.h"
#include "sched.h"
#include "trap.h"

#include <atomic>
#include <cstdlib>
#include <new>
#include <thread>

namespace {

std::atomic<int64_t> liveTasks{0};

// A 期（一对一）的句柄。B 期用 `ThesisTaskBlock`（sched.h）；两条路只在
// `thesis_spawn` / `thesis_join` / `thesis_task_destroy` 三个入口分叉，
// `task.h` 的 ABI 与编译器发射的调用点一个字节都不动。
struct ThesisTask {
  std::thread worker;
  void *result = nullptr;
  ThesisTaskDrop drop = nullptr;
  bool joined = false;
};

/// 工作线程：跑编译器生成的入口，退出前排空本线程的释放队列。
///
/// 上下文和结果槽都在 `thesis_spawn` 里分配；上下文归工作线程释放，结果槽
/// 一直留到句柄销毁（父任务可能多次 `join`，结果要缓存）。
void taskBody(ThesisTask *task, ThesisTaskEntry entry, void *context,
              thesis::sched::TaskTypeDomain domain) noexcept {
  const void *previous = domain.exchange ? domain.exchange(domain.value) : nullptr;
  // 必须在第一次分配之前关掉采样：否则工作线程会截断主线程正在写的文件。
  thesis_memory_profile_disable_thread();
  entry(context, task->result);
  std::free(context);
  // 上下文里的实参是共享对象的引用，刚才的释放可能把对象归零；释放队列
  // 是线程本地的，工作线程必须在退出前自己排空（§5.5 / §12 第 8 步）。
  thesis_drain();
  if (domain.exchange) domain.exchange(previous);
}

[[noreturn]] void taskTrap(const char *reason) noexcept {
  thesis_trap(reason, nullptr, 0, nullptr);
}

void *spawnThread(ThesisTaskEntry entry, void *context, int64_t result_size,
                  ThesisTaskDrop drop, thesis::sched::TaskTypeDomain domain) noexcept {
  auto *task = new (std::nothrow) ThesisTask;
  if (!task) {
    std::free(context);
    taskTrap("内存耗尽");
  }
  // 清零是必要的：如果工作线程还没写结果就触发了陷阱（进程反正会退出），
  // 至少析构函数读到的不是未初始化内存。
  task->result = std::calloc(1, static_cast<size_t>(result_size));
  if (!task->result) {
    delete task;
    std::free(context);
    taskTrap("内存耗尽");
  }
  task->drop = drop;
  try {
    task->worker = std::thread(taskBody, task, entry, context, domain);
  } catch (...) {
    std::free(task->result);
    std::free(context);
    delete task;
    // 线程创建失败不许静默降级成「在父线程内联执行」：那会改变语义。
    taskTrap("无法创建任务线程");
  }
  return task;
}

}  // namespace

extern "C" void *thesis_task_context_new(int64_t bytes) noexcept {
  if (bytes < 0) taskTrap("任务上下文大小非法");
  void *block = std::malloc(bytes == 0 ? 1 : static_cast<size_t>(bytes));
  if (!block) taskTrap("内存耗尽");
  return block;
}

extern "C" void *thesis_spawn(ThesisTaskEntry entry, void *context, int64_t result_size,
                              ThesisTaskDrop drop) noexcept {
  return thesis_spawn_in_domain(entry, context, result_size, drop, nullptr, nullptr);
}

extern "C" void *thesis_spawn_in_domain(ThesisTaskEntry entry, void *context, int64_t result_size,
                                        ThesisTaskDrop drop, const void *value,
                                        ThesisTaskDomainExchange exchange) noexcept {
  if (!entry || result_size <= 0) taskTrap("运行时内部错误");
  const thesis::sched::TaskTypeDomain domain{value, exchange};
  if (thesis::sched::threadBackend()) {
    void *handle = spawnThread(entry, context, result_size, drop, domain);
    liveTasks.fetch_add(1, std::memory_order_relaxed);
    return handle;
  }
  // B 期：分配任务控制块 + 结果槽，交给 M:N 调度器。第一次 spawn 才会惰性
  // 启动工作线程；没有任务的程序仍然一个线程都不建。
  ThesisTaskBlock *task = thesis::sched::createTask(entry, context, result_size, drop, domain);
  liveTasks.fetch_add(1, std::memory_order_relaxed);
  thesis::sched::submit(task);
  return task;
}

extern "C" void *thesis_join(void *handle) noexcept {
  if (!handle) taskTrap("join 拿到空任务句柄");
  if (thesis::sched::threadBackend()) {
    auto *task = static_cast<ThesisTask *>(handle);
    if (!task->joined) {
      task->worker.join();
      task->joined = true;
    }
    return task->result;
  }
  return thesis::sched::join(static_cast<ThesisTaskBlock *>(handle));
}

extern "C" void thesis_task_destroy(void *handle) noexcept {
  if (!handle) return;
  if (thesis::sched::threadBackend()) {
    auto *task = static_cast<ThesisTask *>(handle);
    if (!task->joined) {
      task->worker.join();
      task->joined = true;
    }
    if (task->drop) task->drop(task->result);
    std::free(task->result);
    delete task;
    liveTasks.fetch_sub(1, std::memory_order_relaxed);
    return;
  }
  // 调度器负责「必要时等结束、drop 缓存结果、释放控制块」。
  thesis::sched::destroy(static_cast<ThesisTaskBlock *>(handle));
  liveTasks.fetch_sub(1, std::memory_order_relaxed);
}

extern "C" int64_t thesis_live_tasks() noexcept {
  return liveTasks.load(std::memory_order_relaxed);
}