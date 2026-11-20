#include "task.h"
#include "sched.h"
#include "trap.h"

#include <atomic>
#include <cstdlib>

namespace {

std::atomic<int64_t> liveTasks{0};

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
  return thesis_spawn_in_domain(entry, context, result_size, drop, nullptr, nullptr);
}

extern "C" void *thesis_spawn_in_domain(ThesisTaskEntry entry, void *context, int64_t result_size,
                                         ThesisTaskDrop drop, const void *value,
                                         ThesisTaskDomainExchange exchange) noexcept {
  const thesis::sched::TaskTypeDomain domain{value, exchange};
  auto *task = thesis::sched::createTask(entry, context, result_size, drop, domain);
  liveTasks.fetch_add(1, std::memory_order_relaxed);
  thesis::sched::submit(task);
  return task;
}

extern "C" void *thesis_join(void *handle) noexcept {
  if (!handle) taskTrap("join 拿到空任务句柄");
  return thesis::sched::join(static_cast<ThesisTaskBlock *>(handle));
}

extern "C" int64_t thesis_join_until(void *handle, void *clock, int64_t deadline_ms) noexcept {
  if (!handle) taskTrap("join_until 拿到空任务句柄");
  return thesis::sched::joinUntil(static_cast<ThesisTaskBlock *>(handle), clock, deadline_ms) ? 1 : 0;
}

extern "C" void thesis_task_cancel(void *handle) noexcept {
  if (handle) thesis::sched::cancel(static_cast<ThesisTaskBlock *>(handle));
}

extern "C" int64_t thesis_task_cancelled() noexcept {
  return thesis::sched::cancelled() ? 1 : 0;
}

extern "C" const std::atomic<bool> *thesis_task_cancel_token() noexcept {
  return thesis::sched::cancellationToken();
}

extern "C" void thesis_task_destroy(void *handle) noexcept {
  if (!handle) return;
  thesis::sched::destroy(static_cast<ThesisTaskBlock *>(handle));
  liveTasks.fetch_sub(1, std::memory_order_relaxed);
}

extern "C" int64_t thesis_live_tasks() noexcept {
  return liveTasks.load(std::memory_order_relaxed);
}
