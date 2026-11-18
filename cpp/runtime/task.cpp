#include "task.h"
#include "clock.h"
#include "memory.h"
#include "trap.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <new>
#include <thread>

namespace {

std::atomic<int64_t> liveTasks{0};

/// 阻塞原语查取消位时多久回头看一眼。2ms 是「取消看起来是立刻的」与
/// 「不空转」的折中：6.1 一个任务一个线程，没有调度器能叫醒它，只能轮询。
constexpr auto kCancelPoll = std::chrono::milliseconds(2);

struct ThesisTask {
  std::thread worker;
  void *result = nullptr;
  ThesisTaskDrop drop = nullptr;
  /// 工作线程收尾（入口返回、释放队列排空）后置位，`join_until` 靠它区分
  /// 「做完了」与「到点了」——不能只看线程是否可 join，否则两者分不开。
  std::atomic<bool> done{false};
  /// 取消位。只有阻塞在通道 send / recv 上的代码会看它（见 channel.cpp）。
  std::atomic<bool> cancelled{false};
  std::mutex mutex;
  std::condition_variable finished;
  bool joined = false;
};

/// 当前线程在跑哪个任务。通道的阻塞循环靠它查取消位；主线程里是 null。
thread_local ThesisTask *currentTask = nullptr;

/// 工作线程：跑编译器生成的入口，退出前排空本线程的释放队列。
///
/// 上下文和结果槽都在 `thesis_spawn` 里分配；上下文归工作线程释放，结果槽
/// 一直留到句柄销毁（父任务可能多次 `join`，结果要缓存）。
void taskBody(ThesisTask *task, ThesisTaskEntry entry, void *context) noexcept {
  // 必须在第一次分配之前关掉采样：否则工作线程会截断主线程正在写的文件。
  thesis_memory_profile_disable_thread();
  currentTask = task;
  entry(context, task->result);
  currentTask = nullptr;
  std::free(context);
  // 上下文里的实参是共享对象的引用，刚才的释放可能把对象归零；释放队列
  // 是线程本地的，工作线程必须在退出前自己排空（§5.5 / §12 第 8 步）。
  thesis_drain();
  // 收尾之后才置 done：`join_until` 返回 1 时，任务的所有副作用都已经落地。
  {
    std::lock_guard<std::mutex> lock(task->mutex);
    task->done.store(true, std::memory_order_release);
  }
  task->finished.notify_all();
}

[[noreturn]] void taskTrap(const char *reason) noexcept {
  thesis_trap(reason, nullptr, 0, nullptr);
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
  if (!entry || result_size <= 0) taskTrap("运行时内部错误");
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
    task->worker = std::thread(taskBody, task, entry, context);
  } catch (...) {
    std::free(task->result);
    std::free(context);
    delete task;
    // 线程创建失败不许静默降级成「在父线程内联执行」：那会改变语义。
    taskTrap("无法创建任务线程");
  }
  liveTasks.fetch_add(1, std::memory_order_relaxed);
  return task;
}

extern "C" void *thesis_join(void *handle) noexcept {
  if (!handle) taskTrap("join 拿到空任务句柄");
  auto *task = static_cast<ThesisTask *>(handle);
  if (!task->joined) {
    task->worker.join();
    task->joined = true;
  }
  return task->result;
}

extern "C" int64_t thesis_join_until(void *handle, void *clock, int64_t deadline_ms) noexcept {
  if (!handle) taskTrap("join_until 拿到空任务句柄");
  auto *task = static_cast<ThesisTask *>(handle);
  bool finishedInTime = false;
  {
    std::unique_lock<std::mutex> lock(task->mutex);
    for (;;) {
      if (task->done.load(std::memory_order_acquire)) {
        finishedInTime = true;
        break;
      }
      const int64_t now = thesis_clock_now_millis(clock);
      if (deadline_ms <= now) break;
      const int64_t remaining = deadline_ms - now;
      const auto slice = remaining < kCancelPoll.count() ? std::chrono::milliseconds(remaining)
                                                         : kCancelPoll;
      task->finished.wait_for(lock, slice, [task] {
        return task->done.load(std::memory_order_acquire);
      });
    }
  }
  if (!finishedInTime) {
    // 设计稿规则十四：返回 None 之前先置取消位，再等任务**真的收尾**。
    // 看不见取消位的任务（纯计算、能力调用）在这里会被一直等到自己结束；
    // 边界写在 specs/verifications/CONCURRENCY-B.md。
    task->cancelled.store(true, std::memory_order_release);
    std::unique_lock<std::mutex> lock(task->mutex);
    task->finished.wait(lock, [task] {
      return task->done.load(std::memory_order_acquire);
    });
  }
  if (!task->joined) {
    task->worker.join();
    task->joined = true;
  }
  return finishedInTime ? 1 : 0;
}

extern "C" void thesis_task_cancel(void *handle) noexcept {
  if (!handle) return;
  static_cast<ThesisTask *>(handle)->cancelled.store(true, std::memory_order_release);
}

extern "C" int64_t thesis_task_cancelled() noexcept {
  if (!currentTask) return 0;
  return currentTask->cancelled.load(std::memory_order_acquire) ? 1 : 0;
}

extern "C" void thesis_task_destroy(void *handle) noexcept {
  if (!handle) return;
  auto *task = static_cast<ThesisTask *>(handle);
  if (!task->joined) {
    // 函数出口等价于「父任务不再等这个孩子」：先取消，免得一个阻塞在
    // 通道上的任务让出口永远回不去（结构化并发的收尾规则）。
    task->cancelled.store(true, std::memory_order_release);
    task->worker.join();
    task->joined = true;
  }
  if (task->drop) task->drop(task->result);
  std::free(task->result);
  delete task;
  liveTasks.fetch_sub(1, std::memory_order_relaxed);
}

extern "C" int64_t thesis_live_tasks() noexcept {
  return liveTasks.load(std::memory_order_relaxed);
}
