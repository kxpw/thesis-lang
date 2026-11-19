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
#include <windows.h>

#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

#include "sched.h"

namespace thesis::io {
namespace {
// 端口可能先由主线程初始化。第一次由任务调用时再次注册退出钩子，
// 使取消/唤醒先于已经构造的 Scheduler 的析构；shutdown 可重复调用。
bool registerTaskShutdown() noexcept {
  static const bool registered = std::atexit(thesis_io_poller_shutdown) == 0;
  return registered;
}

struct Waiter {
  Waiter(const std::atomic<bool> &closed, Clock::time_point deadline, bool task) noexcept
      : closed(closed), deadline(deadline), task(task) {}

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
    if (waiter.task && !registerTaskShutdown()) return Result::Failed;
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

struct Operation;
using Deadlines = std::multimap<Clock::time_point, Operation *>;
struct Operation {
  Operation(uintptr_t socket, const std::atomic<bool> &closed, bool task) noexcept
      : socket(socket), closed(closed), task(task) {}

  OVERLAPPED native{};
  const uintptr_t socket;
  const std::atomic<bool> &closed;
  const bool task;
  Completion completion{};
  Result cancellation = Result::Failed;  // Failed 表示尚未请求取消
  bool done = false;
  std::condition_variable cv;
  Deadlines::iterator deadline;
};

class CompletionPort {
 public:
  bool associate(uintptr_t socket) noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    if (stopping_) return false;
    if (port_ == nullptr) {
      port_ = ::CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
      if (port_ == nullptr) return false;
      try {
        thread_ = std::thread([this] { run(); });
      } catch (...) {
        ::CloseHandle(port_);
        port_ = nullptr;
        return false;
      }
    }
    return ::CreateIoCompletionPort(nativeHandle(socket), port_, 0, 0) == port_;
  }

  Completion submit(uintptr_t socket, const std::atomic<bool> &closed, std::mutex &socketMutex,
                    Submit issue, void *context, Clock::time_point deadline) noexcept {
    const bool task = thesis_sched_in_task() != 0;
    if (task && !registerTaskShutdown()) return {};
    std::unique_ptr<Operation> op(new (std::nothrow) Operation(socket, closed, task));
    if (!op) return {};

    // 全局锁序：原生句柄锁 → 端口锁。完成/超时/停止只获取端口锁。
    std::unique_lock<std::mutex> socketLock(socketMutex);
    std::unique_lock<std::mutex> lock(mu_);
    if (closed.load(std::memory_order_relaxed)) return {Result::Closed};
    if (stopping_) return {Result::Cancelled};
    if (port_ == nullptr) return {};
    if (deadline <= Clock::now()) return {Result::Timeout};

    op->deadline = deadlines_.end();
    try {
      pending_.emplace(&op->native, op.get());
      if (deadline != Clock::time_point::max()) {
        // 比线程目前可能等待的截止时间更早：唤醒它重算 GQCS 的阻塞时间。
        const bool earlier = deadlines_.empty() || deadline < deadlines_.begin()->first;
        op->deadline = deadlines_.emplace(deadline, op.get());
        if (earlier && !::PostQueuedCompletionStatus(port_, 0, 0, nullptr)) {
          remove(op.get());
          return {};
        }
      }
    } catch (...) {
      remove(op.get());
      return {};
    }
    const auto error = issue(context, &op->native);
    if (error != 0 && error != WSA_IO_PENDING) {
      // 只有同步投递失败不产生完成包。同步成功也由端口线程结算。
      remove(op.get());
      return {Result::Failed, 0, error};
    }
    socketLock.unlock();
    if (task) {
      lock.unlock();
      thesis_sched_park(op.get());  // 唤醒可先到：park 会消费 scheduler 许可
      lock.lock();
    } else {
      op->cv.wait(lock, [&] { return op->done; });
    }
    return op->completion;
  }

  void close(std::atomic<bool> &closed) noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    // close 与 CancelIoEx 串行。发布 closed 后，取消路径就不再使用即将
    // 被复用的 SOCKET 值；紧接着由 closesocket 取消该 socket 的所有待决操作。
    closed.store(true, std::memory_order_release);
  }

  int64_t started() noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    return !stopping_ && port_ != nullptr;
  }

  int64_t size() noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    return static_cast<int64_t>(pending_.size());
  }

  int64_t completions() const noexcept { return completions_.load(std::memory_order_relaxed); }

  void stop() noexcept {
    std::lock_guard<std::mutex> joining(joinMu_);
    {
      std::lock_guard<std::mutex> lock(mu_);
      stopping_ = true;
      if (port_ == nullptr) return;
      for (auto &entry : pending_) cancel(entry.second, Result::Cancelled);
      // 有未完成操作时，真实完成包会把收包线程唤醒。
      // 没有操作时，只需中断空闲的 GQCS；关闭的端口不会再承载任何 OVERLAPPED。
      if (pending_.empty() && !::PostQueuedCompletionStatus(port_, 0, 0, nullptr)) {
        ::CloseHandle(port_);
        port_ = nullptr;
      }
    }
    if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> lock(mu_);
    if (port_ != nullptr) ::CloseHandle(port_);
    port_ = nullptr;
  }

 private:
  static HANDLE nativeHandle(uintptr_t socket) noexcept { return reinterpret_cast<HANDLE>(socket); }

  void removeDeadline(Operation *op) noexcept {
    if (op->deadline != deadlines_.end()) {
      deadlines_.erase(op->deadline);
      op->deadline = deadlines_.end();
    }
  }

  void remove(Operation *op) noexcept {
    removeDeadline(op);
    pending_.erase(&op->native);
  }

  void cancel(Operation *op, Result reason) noexcept {
    removeDeadline(op);
    if (op->cancellation != Result::Failed || op->closed.load(std::memory_order_relaxed)) return;
    op->cancellation = reason;
    // ERROR_NOT_FOUND 也不能释放内存：操作可能刚好完成，真实完成包仍会到达。
    ::CancelIoEx(nativeHandle(op->socket), &op->native);
  }

  void settle(Operation *op, DWORD bytes, DWORD error) noexcept {
    remove(op);
    completions_.fetch_add(1, std::memory_order_relaxed);
    Result result = Result::Failed;
    if (op->closed.load(std::memory_order_relaxed)) result = Result::Closed;
    else if (error == 0) result = Result::Ready;  // 取消与成功竞争时不能丢弃已传输的字节
    else if (error == ERROR_OPERATION_ABORTED)
      result = op->cancellation == Result::Failed ? Result::Cancelled : op->cancellation;
    op->completion = {result, bytes, error};
    op->done = true;
    if (op->task) thesis_sched_wake(op);
    else op->cv.notify_one();
  }

  void run() noexcept {
    std::unique_lock<std::mutex> lock(mu_);
    while (!stopping_ || !pending_.empty()) {
      const auto now = Clock::now();
      while (!deadlines_.empty() && deadlines_.begin()->first <= now)
        cancel(deadlines_.begin()->second, Result::Timeout);
      DWORD timeout = INFINITE;
      if (!deadlines_.empty()) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadlines_.begin()->first - now);
        timeout = static_cast<DWORD>(remaining.count() < INFINITE ? remaining.count() : INFINITE - 1);
      }
      const HANDLE port = port_;
      lock.unlock();
      DWORD bytes = 0;
      ULONG_PTR key = 0;
      OVERLAPPED *completed = nullptr;
      const BOOL ok = ::GetQueuedCompletionStatus(port, &bytes, &key, &completed, timeout);
      const DWORD error = ok ? 0 : ::GetLastError();
      lock.lock();
      if (completed != nullptr) {
        auto entry = pending_.find(completed);
        if (entry != pending_.end()) settle(entry->second, bytes, error);
      }
    }
  }

  std::mutex mu_, joinMu_;
  HANDLE port_ = nullptr;
  std::thread thread_;
  std::map<OVERLAPPED *, Operation *> pending_;
  Deadlines deadlines_;
  std::atomic<int64_t> completions_{0};
  bool stopping_ = false;
};

CompletionPort &completionPort() noexcept {
  static CompletionPort *const instance = [] {
    auto *p = new CompletionPort;
    std::atexit(thesis_io_poller_shutdown);
    return p;
  }();
  return *instance;
}
}  // namespace

Backend backend() noexcept {
  static const Backend selected = [] {
    const char *env = std::getenv("THESIS_IO");
    if (env && std::strcmp(env, "block") == 0) return Backend::Block;
    if (env && std::strcmp(env, "poll") == 0) return Backend::Poll;
    return Backend::Iocp;
  }();
  return selected;
}

bool enabled() noexcept { return backend() != Backend::Block; }

Result wait(uintptr_t socket, const std::atomic<bool> &closed, Interest interest,
            Clock::time_point deadline) noexcept {
  return poller().wait(socket, closed, interest, deadline);
}

void closeWaits(std::atomic<bool> &closed) noexcept { poller().close(closed); }

bool associate(uintptr_t socket) noexcept { return completionPort().associate(socket); }
Completion overlapped(uintptr_t socket, const std::atomic<bool> &closed, std::mutex &socketMutex,
                      Submit submit, void *context, Clock::time_point deadline) noexcept {
  return completionPort().submit(socket, closed, socketMutex, submit, context, deadline);
}
void closeOverlapped(std::atomic<bool> &closed) noexcept { completionPort().close(closed); }
}

extern "C" int64_t thesis_io_poller_started() noexcept {
  using namespace thesis::io;
  switch (backend()) {
    case Backend::Iocp: return completionPort().started();
    case Backend::Poll: return poller().started();
    default: return 0;
  }
}
extern "C" int64_t thesis_io_waiters() noexcept {
  using namespace thesis::io;
  switch (backend()) {
    case Backend::Iocp: return completionPort().size();
    case Backend::Poll: return poller().size();
    default: return 0;
  }
}
extern "C" int64_t thesis_io_iocp_completions() noexcept {
  using namespace thesis::io;
  return backend() == Backend::Iocp ? completionPort().completions() : 0;
}
extern "C" void thesis_io_poller_shutdown() noexcept {
  using namespace thesis::io;
  switch (backend()) {
    case Backend::Iocp: completionPort().stop(); break;
    case Backend::Poll: poller().stop(); break;
    default: break;
  }
}
#else
namespace thesis::io {
Backend backend() noexcept { return Backend::Block; }
bool enabled() noexcept { return false; }
Result wait(uintptr_t, const std::atomic<bool> &, Interest, Clock::time_point) noexcept {
  return Result::Failed;
}
void closeWaits(std::atomic<bool> &closed) noexcept { closed.store(true, std::memory_order_release); }
}
extern "C" int64_t thesis_io_poller_started() noexcept { return 0; }
extern "C" int64_t thesis_io_waiters() noexcept { return 0; }
extern "C" int64_t thesis_io_iocp_completions() noexcept { return 0; }
extern "C" void thesis_io_poller_shutdown() noexcept {}
#endif
