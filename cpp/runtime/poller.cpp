#include "poller.h"

#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>

#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "sched.h"

namespace thesis::io {
namespace {
struct Waiter {
  const std::atomic<bool> &closed;
  Clock::time_point deadline;
  bool task;
  Result result = Result::Failed;
  bool done = false;
  std::condition_variable cv;
};

class Poller {
 public:
  Result wait(uintptr_t socket, const std::atomic<bool> &closed, Interest interest,
              Clock::time_point deadline) noexcept {
    Waiter waiter{closed, deadline, thesis_sched_in_task() != 0};
    std::unique_lock<std::mutex> lock(mu_);
    if (closed.load(std::memory_order_relaxed)) return Result::Closed;
    if (stopping_) return Result::Failed;
    try {
      if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
      // 登记时完成分配；轮询线程和 close 不在唤醒路径上分配这两张表。
      if (fds_.size() == fds_.capacity() || waiters_.size() == waiters_.capacity()) {
        const size_t capacity = fds_.size() * 2 + 16;
        fds_.reserve(capacity);
        waiters_.reserve(capacity);
      }
      waiters_.push_back(&waiter);
      fds_.push_back({static_cast<SOCKET>(socket),
                      static_cast<short>(interest == Interest::Read ? POLLRDNORM : POLLWRNORM), 0});
    } catch (...) {
      return Result::Failed;
    }
    cv_.notify_one();
    if (waiter.task) {
      lock.unlock();
      // scheduler 的 permit 覆盖「先完成、后 park」；回来仍取锁读取结算结果。
      thesis_sched_park(&waiter);
      lock.lock();
    } else {
      waiter.cv.wait(lock, [&] { return waiter.done; });
    }
    return waiter.result;
  }

  void close(std::atomic<bool> &closed) noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    closed.store(true, std::memory_order_release);
    // 把等待记录从表中移除后，调用方才能关闭 socket；不把旧 fd 留给 WSAPoll。
    size_t kept = 0;
    for (size_t i = 0; i < waiters_.size(); ++i) {
      Waiter *waiter = waiters_[i];
      if (&waiter->closed == &closed) {
        settle(waiter, Result::Closed);
      } else {
        fds_[kept] = fds_[i];
        waiters_[kept++] = waiter;
      }
    }
    fds_.resize(kept);
    waiters_.resize(kept);
  }

  int64_t started() noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    return !stopping_ && thread_.joinable();
  }

  int64_t size() noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    return static_cast<int64_t>(waiters_.size());
  }

  void stop() noexcept {
    std::lock_guard<std::mutex> joining(joinMu_);
    {
      std::lock_guard<std::mutex> lock(mu_);
      stopping_ = true;
      for (Waiter *waiter : waiters_) settle(waiter, Result::Failed);
      waiters_.clear();
      fds_.clear();
    }
    cv_.notify_one();
    if (thread_.joinable()) thread_.join();
  }

 private:
  static void settle(Waiter *waiter, Result result) noexcept {
    waiter->result = result;
    waiter->done = true;
    if (waiter->task) thesis_sched_wake(waiter);
    else waiter->cv.notify_one();
  }

  void run() noexcept {
    std::unique_lock<std::mutex> lock(mu_);
    while (!stopping_) {
      cv_.wait(lock, [&] { return stopping_ || !waiters_.empty(); });
      if (stopping_) break;
      // 只在锁内做零超时探测，使 close 与 WSAPoll 互斥；等待期间释放锁。
      const int ready = ::WSAPoll(fds_.data(), static_cast<ULONG>(fds_.size()), 0);
      const auto now = Clock::now();
      size_t kept = 0;
      auto delay = Clock::duration(std::chrono::milliseconds(1));
      for (size_t i = 0; i < waiters_.size(); ++i) {
        Waiter *waiter = waiters_[i];
        if (ready == SOCKET_ERROR) settle(waiter, Result::Failed);
        else if (fds_[i].revents & POLLNVAL) settle(waiter, Result::Closed);
        else if (waiter->deadline <= now) settle(waiter, Result::Timeout);
        // HUP/ERR 让调用方重试原始调用（读到 EOF 或取到真实系统错误）。
        else if (ready > 0 && fds_[i].revents != 0) settle(waiter, Result::Ready);
        else {
          if (waiter->deadline != Clock::time_point::max() && waiter->deadline - now < delay)
            delay = waiter->deadline - now;
          fds_[kept] = fds_[i];
          fds_[kept].revents = 0;
          waiters_[kept++] = waiter;
        }
      }
      fds_.resize(kept);
      waiters_.resize(kept);
      if (kept != 0) cv_.wait_for(lock, delay);
    }
  }

  std::mutex mu_, joinMu_;
  std::condition_variable cv_;
  std::thread thread_;
  std::vector<WSAPOLLFD> fds_;
  std::vector<Waiter *> waiters_;
  bool stopping_ = false;
};

Poller &poller() noexcept {
  // 线程在退出时 join；控制对象仍可供正在退出的 worker 读取停止状态。
  static Poller *const instance = [] {
    auto *p = new Poller;
    std::atexit([] { thesis_io_poller_shutdown(); });
    return p;
  }();
  return *instance;
}
}

bool enabled() noexcept {
  static const bool enabled = [] {
    const char *env = std::getenv("THESIS_IO");
    return env == nullptr || std::strcmp(env, "block") != 0;
  }();
  return enabled;
}

Result wait(uintptr_t socket, const std::atomic<bool> &closed, Interest interest,
            Clock::time_point deadline) noexcept {
  return poller().wait(socket, closed, interest, deadline);
}

void closeWaits(std::atomic<bool> &closed) noexcept { poller().close(closed); }
}

extern "C" int64_t thesis_io_poller_started() noexcept { return thesis::io::poller().started(); }
extern "C" int64_t thesis_io_waiters() noexcept { return thesis::io::poller().size(); }
extern "C" void thesis_io_poller_shutdown() noexcept { thesis::io::poller().stop(); }
#else
namespace thesis::io {
bool enabled() noexcept { return false; }
Result wait(uintptr_t, const std::atomic<bool> &, Interest, Clock::time_point) noexcept {
  return Result::Failed;
}
void closeWaits(std::atomic<bool> &closed) noexcept { closed.store(true, std::memory_order_release); }
}
extern "C" int64_t thesis_io_poller_started() noexcept { return 0; }
extern "C" int64_t thesis_io_waiters() noexcept { return 0; }
extern "C" void thesis_io_poller_shutdown() noexcept {}
#endif
