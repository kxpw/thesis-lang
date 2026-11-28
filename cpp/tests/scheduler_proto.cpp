// 工作包 6.3 的设计证据（不是语言运行时的一部分，也不改任何语法）。
//
// 6.1 的 A 期是一对一线程；B 期要 M:N：固定 P 个工作线程、每线程本地双端队列、
// 空闲时互相窃取、外部投递走全局队列。这个文件只验证那份队列设计本身：
//
//   1. 正确性：两万个任务恰好执行一次（全局队列 + 本地队列 + 窃取混合）；
//   2. 证据：统计窃取次数，并在 1 / 2 / 4 / 8 / 16 个 worker 下打印
//      CPU 密集型任务的耗时与加速比（只记录，不设门槛 —— CI 机器的核数
//      和负载不可控，硬门槛会变成无关失败）。
//
// 它不碰 `runtime/`、不链接编译器、不改变 `thesis` 的任何行为；即使删掉这个
// 文件，B 期的设计文档（specs/mn-scheduler-design.md）仍然成立。

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace {

struct Task {
  void (*run)(void *) = nullptr;
  void *argument = nullptr;
};

class WorkPool {
 public:
  explicit WorkPool(unsigned workers) : locals_(workers), locks_(workers) {
    for (unsigned i = 0; i < workers; ++i)
      threads_.emplace_back([this, i] { work(i); });
  }

  ~WorkPool() {
    stopping_.store(true, std::memory_order_release);
    for (auto &thread : threads_) thread.join();
  }

  WorkPool(const WorkPool &) = delete;
  WorkPool &operator=(const WorkPool &) = delete;

  /// 从非 worker 线程投递：进全局 MPSC 队列，空闲 worker 先看这里再偷。
  void submit(Task task) {
    {
      std::lock_guard<std::mutex> guard(globalLock_);
      global_.push_back(task);
    }
    pending_.fetch_add(1, std::memory_order_relaxed);
  }

  /// 从 worker 里投递（模拟 `spawn`）：压自己的本地队列尾部。
  void submitLocal(Task task) {
    const unsigned index = currentWorker();
    if (index == kNoWorker) { submit(task); return; }
    {
      std::lock_guard<std::mutex> guard(locks_[index]);
      locals_[index].push_back(task);
    }
    pending_.fetch_add(1, std::memory_order_relaxed);
  }

  void wait() {
    while (pending_.load(std::memory_order_acquire) != 0) std::this_thread::yield();
  }

  unsigned long long steals() const { return steals_.load(std::memory_order_relaxed); }
  unsigned long long localRuns() const { return localRuns_.load(std::memory_order_relaxed); }
  unsigned long long globalRuns() const { return globalRuns_.load(std::memory_order_relaxed); }

 private:
  static constexpr unsigned kNoWorker = std::numeric_limits<unsigned>::max();
  static thread_local unsigned workerIndex_;

  static unsigned currentWorker() { return workerIndex_; }

  void work(unsigned index) {
    workerIndex_ = index;
    while (!stopping_.load(std::memory_order_acquire)) {
      Task task;
      bool have = false;
      {
        std::lock_guard<std::mutex> guard(locks_[index]);
        if (!locals_[index].empty()) {
          task = locals_[index].back();  // LIFO：缓存热
          locals_[index].pop_back();
          have = true;
          ++localRuns_;
        }
      }
      if (have) { run(task); continue; }
      {
        std::lock_guard<std::mutex> guard(globalLock_);
        if (!global_.empty()) {
          task = global_.front();
          global_.pop_front();
          have = true;
          ++globalRuns_;
        }
      }
      if (have) { run(task); continue; }
      if (steal(index, task)) {
        ++steals_;
        run(task);
        continue;
      }
      std::this_thread::yield();
    }
    workerIndex_ = kNoWorker;
  }

  bool steal(unsigned index, Task &task) {
    const unsigned count = static_cast<unsigned>(locals_.size());
    for (unsigned offset = 1; offset < count; ++offset) {
      const unsigned victim = (index + offset) % count;
      std::vector<Task> taken;
      {
        std::lock_guard<std::mutex> guard(locks_[victim]);
        std::deque<Task> &queue = locals_[victim];
        if (queue.empty()) continue;
        // 偷一半，从队头拿最老的：批量窃取摊薄锁竞争。
        const size_t take = std::max<size_t>(1, queue.size() / 2);
        taken.reserve(take);
        for (size_t i = 0; i < take; ++i) {
          taken.push_back(queue.front());
          queue.pop_front();
        }
      }
      // 先放掉受害者的锁再动自己的队列：锁顺序固定，不会与另一个窃贼死锁。
      {
        std::lock_guard<std::mutex> guard(locks_[index]);
        task = taken.front();
        for (size_t i = taken.size(); i-- > 1;) locals_[index].push_front(taken[i]);
      }
      return true;
    }
    return false;
  }

  void run(Task task) {
    task.run(task.argument);
    pending_.fetch_sub(1, std::memory_order_release);
  }

  std::vector<std::deque<Task>> locals_;
  std::vector<std::mutex> locks_;
  std::deque<Task> global_;
  std::mutex globalLock_;
  std::vector<std::thread> threads_;
  std::atomic<bool> stopping_{false};
  std::atomic<unsigned long long> pending_{0};
  std::atomic<unsigned long long> steals_{0};
  std::atomic<unsigned long long> localRuns_{0};
  std::atomic<unsigned long long> globalRuns_{0};
};

thread_local unsigned WorkPool::workerIndex_ = WorkPool::kNoWorker;

struct Counter {
  std::atomic<unsigned long long> value{0};
};

void increment(void *argument) {
  static_cast<Counter *>(argument)->value.fetch_add(1, std::memory_order_relaxed);
}

struct Spin {
  unsigned long long iterations = 0;
};

void spin(void *argument) {
  auto *work = static_cast<Spin *>(argument);
  volatile unsigned long long sum = 0;
  for (unsigned long long i = 0; i < work->iterations; ++i) sum += i;
  (void)sum;
}

struct SpinJob {
  Spin *work = nullptr;
  Counter *done = nullptr;
};

void spinAndCount(void *argument) {
  auto *job = static_cast<SpinJob *>(argument);
  spin(job->work);
  job->done->value.fetch_add(1, std::memory_order_relaxed);
}

int failures = 0;
void require(bool condition, const char *message) {
  if (!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL %s\n", message);
  }
}

/// 两万个任务混着走：一半从主线程投全局队列；一个扇出任务在 worker 上把另一半
/// 压进自己的本地队列（模拟 `spawn` 子任务），于是其它 worker 会来窃取。
void correctness() {
  constexpr unsigned workers = 4;
  constexpr unsigned long long total = 20000;
  WorkPool pool(workers);
  Counter counter;
  for (unsigned long long i = 0; i < total / 2; ++i) pool.submit(Task{increment, &counter});
  std::atomic<unsigned> fansDone{0};
  struct Fan {
    WorkPool *pool;
    Counter *counter;
    unsigned long long each;
    std::atomic<unsigned> *done;
  } fan{&pool, &counter, total / 2 / workers, &fansDone};
  // 每个 worker 各领一个扇出任务（从全局队列取到后压自己的本地队列），
  // 四个一起提交正好补上另一半任务，其它 worker 会来窃取。
  // 先等四个扇出任务都把本地任务压完，再 wait：否则 wait 可能在这四个
  // 生产者还没提交完时看到 pending == 0，提前返回。
  for (unsigned i = 0; i < workers; ++i)
    pool.submit(Task{+[](void *raw) {
      auto *state = static_cast<Fan *>(raw);
      for (unsigned long long i = 0; i < state->each; ++i)
        state->pool->submitLocal(Task{increment, state->counter});
      state->done->fetch_add(1, std::memory_order_release);
    }, &fan});
  while (fansDone.load(std::memory_order_acquire) != workers) std::this_thread::yield();
  pool.wait();
  require(counter.value.load() == total,
          "every submitted task runs exactly once (global + local + steal)");
  std::printf("原型正确性：%llu 个任务各执行一次；本地队列 %llu，全局 %llu，窃取 %llu 次\n",
              static_cast<unsigned long long>(total), pool.localRuns(), pool.globalRuns(),
              pool.steals());
}

void scaling() {
  constexpr size_t tasks = 256;
  constexpr unsigned long long iterations = 200000;
  std::printf("原型吞吐（%zu 个 CPU 任务，只记录，不设门槛）\n", tasks);
  std::printf("  %-8s %10s %10s\n", "workers", "ms", "speedup");
  double single = 0;
  for (unsigned workers : {1u, 2u, 4u, 8u, 16u}) {
    WorkPool pool(workers);
    std::vector<Spin> spins(tasks, Spin{iterations});
    std::vector<Counter> done(tasks);
    std::vector<SpinJob> jobs;
    jobs.reserve(tasks);
    for (size_t i = 0; i < tasks; ++i) jobs.push_back(SpinJob{&spins[i], &done[i]});
    const auto start = std::chrono::steady_clock::now();
    for (auto &job : jobs) pool.submit(Task{spinAndCount, &job});
    pool.wait();
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - start).count();
    if (workers == 1) single = ms;
    const double speedup = single > 0 ? single / ms : 0;
    std::printf("  %-8u %10.2f %10.2f\n", workers, ms, speedup);
    for (const auto &slot : done)
      require(slot.value.load() == 1, "CPU task runs exactly once");
  }
}

}  // namespace

int main() {
  correctness();
  scaling();
  if (failures != 0) {
    std::printf("%d 项失败\n", failures);
    return 1;
  }
  std::printf("固定线程池原型通过（设计证据，不是语言运行时）\n");
  return 0;
}
