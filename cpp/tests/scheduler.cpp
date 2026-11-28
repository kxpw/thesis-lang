// M:N 调度器（工作包 6.3 B 期）的运行时契约测试。
//
// 这一层只碰 `runtime/task.h` 的 ABI 与 `runtime/sched.h` 的原语，不经过编译器。
// 覆盖四件事：
//   1. 20 000 个任务恰好各执行一次（全局投递 + 本地扇出）；
//   2. 嵌套 spawn / join：任务内 join 会挂起当前任务，不占住唯一 worker；
//   3. park / wake 往返 1 000 次不丢唤醒；
//   4. 活对象 / live_tasks 回基线，统计字段合理。
//
// `--stress` 用 4 个 worker 跑同一组断言；ctest 里是两个条目，同一二进制。
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "../runtime/memory.h"
#include "../runtime/sched.h"
#include "../runtime/task.h"

namespace {

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

struct ValueContext {
  int64_t value = 0;
};

std::atomic<int64_t> executions{0};

void valueEntry(void *context, void *result) {
  auto *ctx = static_cast<ValueContext *>(context);
  executions.fetch_add(1, std::memory_order_relaxed);
  *static_cast<int64_t *>(result) = ctx->value;
}

void *spawnValue(int64_t value) {
  auto *context = static_cast<ValueContext *>(thesis_task_context_new(sizeof(ValueContext)));
  context->value = value;
  return thesis_spawn(valueEntry, context, sizeof(int64_t), nullptr);
}

int64_t joinValue(void *handle) {
  void *result = thesis_join(handle);
  return *static_cast<int64_t *>(result);
}

// ---- 1. 20 000 个任务 ------------------------------------------------------

void exactOnceSuite() {
  const int64_t count = 20000;
  const int64_t objectsBefore = thesis_live_objects();
  executions.store(0, std::memory_order_relaxed);
  std::vector<void *> handles;
  handles.reserve(static_cast<size_t>(count));
  for (int64_t i = 0; i < count; ++i) handles.push_back(spawnValue(i));
  int64_t sum = 0;
  for (void *handle : handles) sum += joinValue(handle);
  for (void *handle : handles) thesis_task_destroy(handle);
  thesis_drain();
  check(sum == count * (count - 1) / 2, "20 000 个任务的结果和不正确");
  check(executions.load() == count, "任务没有恰好各执行一次");
  check(thesis_live_tasks() == 0, "销毁后 live_tasks 应归零");
  check(thesis_live_objects() == objectsBefore, "任务结束后活对象应回基线");
  ThesisSchedStats stats{};
  thesis_sched_stats(&stats);
  check(stats.workers >= 1, "至少应有一个工作线程");
  check(stats.local_runs + stats.global_runs >= count, "调度器应跑过全部任务");
  check(thesis_sched_in_task() == 0, "主线程不在任务里");
}

// ---- 2. 嵌套 spawn / join --------------------------------------------------

struct NestedContext {
  int64_t count = 0;
};

void nestedEntry(void *context, void *result) {
  auto *ctx = static_cast<NestedContext *>(context);
  int64_t total = 0;
  std::vector<void *> handles;
  handles.reserve(static_cast<size_t>(ctx->count));
  for (int64_t i = 0; i < ctx->count; ++i) handles.push_back(spawnValue(i));
  for (void *handle : handles) {
    total += joinValue(handle);
    thesis_task_destroy(handle);
  }
  *static_cast<int64_t *>(result) = total;
}

std::atomic<int64_t> independentRan{0};
int64_t g_parkToken = 0;

void independentEntry(void *context, void *result) {
  (void)context;
  independentRan.fetch_add(1, std::memory_order_relaxed);
  *static_cast<int64_t *>(result) = 1;
}

void parkEntry(void *context, void *result) {
  auto *ctx = static_cast<ValueContext *>(context);
  thesis_sched_park(&g_parkToken);
  *static_cast<int64_t *>(result) = ctx->value;
}

void parkEntry(void *context, void *result);

void *spawnParkingValue(int64_t value) {
  auto *context = static_cast<ValueContext *>(thesis_task_context_new(sizeof(ValueContext)));
  context->value = value;
  return thesis_spawn(parkEntry, context, sizeof(int64_t), nullptr);
}

void parentJoinEntry(void *context, void *result) {
  (void)context;
  void *child = spawnParkingValue(7);
  int64_t childResult = joinValue(child);
  thesis_task_destroy(child);
  *static_cast<int64_t *>(result) = childResult;
}

void nestedSuite() {
  const int64_t objectsBefore = thesis_live_objects();
  independentRan.store(0, std::memory_order_relaxed);
  auto *context = static_cast<NestedContext *>(thesis_task_context_new(sizeof(NestedContext)));
  context->count = 1000;
  void *parent = thesis_spawn(nestedEntry, context, sizeof(int64_t), nullptr);
  check(joinValue(parent) == 1000 * 999 / 2, "嵌套任务的结果和不正确");
  thesis_task_destroy(parent);

  // 任务内 join：父任务 spawn 一个挂起的子任务，再 join 它。父任务挂起后，
  // 唯一 worker 必须能跑独立任务——否则 join 把 worker 占死了。
  auto *parkContext = static_cast<ValueContext *>(thesis_task_context_new(sizeof(ValueContext)));
  parkContext->value = 99;
  ThesisSchedStats beforeJoin{};
  thesis_sched_stats(&beforeJoin);
  void *parkParent = thesis_spawn(parentJoinEntry, parkContext, sizeof(int64_t), nullptr);
  bool parked = false;
  for (int i = 0; i < 2000; ++i) {
    ThesisSchedStats stats{};
    thesis_sched_stats(&stats);
    if (stats.parks > beforeJoin.parks) {
      parked = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  check(parked, "任务内 join 应产生一次 park");

  void *independent = thesis_spawn(independentEntry, nullptr, sizeof(int64_t), nullptr);
  bool ranWhileParked = false;
  for (int i = 0; i < 2000; ++i) {
    if (independentRan.load() != 0) {
      ranWhileParked = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  check(ranWhileParked, "父任务挂起期间 worker 应能运行独立任务");

  thesis_sched_wake(&g_parkToken);
  check(joinValue(parkParent) == 7, "任务内 join 的结果不正确");
  thesis_task_destroy(parkParent);
  thesis_task_destroy(independent);
  thesis_drain();
  check(thesis_live_tasks() == 0, "嵌套测试结束后 live_tasks 应归零");
  check(thesis_live_objects() == objectsBefore, "嵌套测试结束后活对象应回基线");
}

// ---- 3. park / wake 1 000 次 ----------------------------------------------

int64_t g_tokens[1000];

struct TokenContext {
  int64_t index = 0;
};

void tokenParkEntry(void *context, void *result) {
  auto *ctx = static_cast<TokenContext *>(context);
  thesis_sched_park(&g_tokens[ctx->index]);
  *static_cast<int64_t *>(result) = ctx->index;
}

void parkSuite() {
  const int64_t count = 1000;
  ThesisSchedStats base{};
  thesis_sched_stats(&base);
  std::vector<void *> handles;
  handles.reserve(static_cast<size_t>(count));
  for (int64_t i = 0; i < count; ++i) {
    auto *context = static_cast<TokenContext *>(thesis_task_context_new(sizeof(TokenContext)));
    context->index = i;
    handles.push_back(thesis_spawn(tokenParkEntry, context, sizeof(int64_t), nullptr));
  }
  // 等它们都挂起：轮询 parks 计数，而不是固定 sleep。
  bool allParked = false;
  for (int i = 0; i < 5000; ++i) {
    ThesisSchedStats stats{};
    thesis_sched_stats(&stats);
    if (stats.parks - base.parks >= count) {
      allParked = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  check(allParked, "1 000 个任务应全部挂起");
  for (int64_t i = 0; i < count; ++i) thesis_sched_wake(&g_tokens[i]);
  int64_t sum = 0;
  for (void *handle : handles) sum += joinValue(handle);
  for (void *handle : handles) thesis_task_destroy(handle);
  thesis_drain();
  check(sum == count * (count - 1) / 2, "park/wake 之后结果和不正确");
  check(thesis_live_tasks() == 0, "park 测试结束后 live_tasks 应归零");

  // 主线程上 park 是 no-op：没有可以挂起的任务栈。
  thesis_sched_park(&g_tokens[0]);
  check(thesis_sched_in_task() == 0, "主线程不在任务里");
}

// A long loop has no idle thief with one worker. External submission and
// external wake must each request progress from the worker already running it.
struct FairnessProbe {
  std::atomic<bool> started{false};
  std::atomic<bool> peerRan{false};
  int token = 0;
};

void fairnessLoop(void *context, void *result) {
  auto &probe = **static_cast<FairnessProbe **>(context);
  probe.started.store(true, std::memory_order_release);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!probe.peerRan.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline)
    thesis_safepoint();
  *static_cast<int64_t *>(result) = probe.peerRan.load(std::memory_order_acquire);
}

void fairnessPeer(void *context, void *) {
  (**static_cast<FairnessProbe **>(context)).peerRan.store(true, std::memory_order_release);
}

void fairnessWaiter(void *context, void *result) {
  auto &probe = **static_cast<FairnessProbe **>(context);
  thesis_sched_park(&probe.token);
  fairnessPeer(context, result);
}

void *spawnFairnessProbe(ThesisTaskEntry entry, FairnessProbe &probe) {
  auto **ctx = static_cast<FairnessProbe **>(thesis_task_context_new(sizeof(FairnessProbe *)));
  *ctx = &probe;
  return thesis_spawn(entry, ctx, sizeof(int64_t), nullptr);
}

void singleWorkerFairnessSuite() {
  for (bool wake : {false, true}) {
    FairnessProbe probe;
    // On one worker, the previously injected waiter must park before the
    // subsequently injected loop signals that it is running.
    void *peer = wake ? spawnFairnessProbe(fairnessWaiter, probe) : nullptr;
    void *loop = spawnFairnessProbe(fairnessLoop, probe);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!probe.started.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    check(probe.started.load(std::memory_order_acquire), "CPU 循环应已在唯一 worker 上运行");
    if (wake) thesis_sched_wake(&probe.token);
    else peer = spawnFairnessProbe(fairnessPeer, probe);
    check(joinValue(loop) == 1, wake ? "外部 wake 应能让唯一 worker 的长循环让出"
                                    : "外部 spawn 应能让唯一 worker 的长循环让出");
    thesis_task_destroy(loop);
    thesis_task_destroy(peer);
  }
}

}  // namespace

int main(int argc, char **argv) {
  if (thesis::sched::threadBackend()) {
    std::printf("thread backend: M:N scheduler tests skipped\n");
    return 0;
  }
  const bool stress = argc > 1 && std::strcmp(argv[1], "--stress") == 0;
  // 必须在第一次 spawn 之前设置：Scheduler 惰性启动，THESIS_WORKERS 只读一次。
#ifdef _WIN32
  _putenv_s("THESIS_WORKERS", stress ? "4" : "1");
  _putenv_s("THESIS_SCHED", "");
#else
  setenv("THESIS_WORKERS", stress ? "4" : "1", 1);
  unsetenv("THESIS_SCHED");
#endif
  exactOnceSuite();
  nestedSuite();
  parkSuite();
  if (!stress) singleWorkerFairnessSuite();
  if (failures != 0) {
    std::fprintf(stderr, "scheduler: %d 项失败\n", failures);
    return 1;
  }
  std::printf("scheduler: 全部通过（%s）\n", stress ? "4 workers" : "1 worker");
  return 0;
}
