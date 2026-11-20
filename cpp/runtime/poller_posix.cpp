#include "poller.h"

#ifndef _WIN32
#include "sched.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <vector>
#ifdef __linux__
#include <sys/epoll.h>
#else
#include <sys/event.h>
#endif

namespace thesis::io {
namespace {
struct Waiter;
using Deadlines = std::multimap<Clock::time_point, Waiter *>;
struct Waiter {
  uintptr_t socket;
  const std::atomic<bool> &closed;
  Interest interest;
  Clock::time_point deadline;
  sched::WaitNode node;
  Result result = Result::Failed;
  bool done = false;
  Deadlines::iterator deadlineEntry{};
  bool hasDeadline = false;
};

class Poller {
 public:
  Result wait(uintptr_t socket, const std::atomic<bool> &closed, Interest interest,
              Clock::time_point deadline) noexcept {
    if (thesis_sched_in_task()) {
      // Constructed-before-scheduler native use must not put poller shutdown
      // after the scheduler's destructor while tasks are still parked.
      static const bool registered = std::atexit(thesis_io_poller_shutdown) == 0;
      if (!registered) return Result::Failed;
    }
    Waiter waiter{socket, closed, interest, deadline, {}};
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (closed.load(std::memory_order_acquire)) return Result::Closed;
      if (deadline <= Clock::now()) return Result::Timeout;
      if (stopping_ || !start()) return Result::Failed;
      try {
        groups_[socket].push_back(&waiter);
        if (deadline != Clock::time_point::max()) {
          waiter.deadlineEntry = deadlines_.emplace(deadline, &waiter);
          waiter.hasDeadline = true;
        }
      } catch (...) { remove(waiter); return Result::Failed; }
      if (!arm(socket)) { remove(waiter); return Result::Failed; }
      wake();
    }
    const bool completed = sched::wait(waiter.node, true);
    std::lock_guard<std::mutex> lock(mu_);
    if (!waiter.done) {
      remove(waiter);
      waiter.result = completed ? Result::Failed : Result::Cancelled;
      wake();
    }
    return waiter.result;
  }

  void close(std::atomic<bool> &closed) noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    closed.store(true, std::memory_order_release);
    for (auto group = groups_.begin(); group != groups_.end();) {
      auto &waiters = group->second;
      waiters.erase(std::remove_if(waiters.begin(), waiters.end(), [&](Waiter *waiter) {
        if (&waiter->closed != &closed) return false;
        settle(*waiter, Result::Closed);
        return true;
      }), waiters.end());
      if (waiters.empty()) { disarm(group->first); group = groups_.erase(group); }
      else { arm(group->first); ++group; }
    }
    wake();
  }

  int64_t size() noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    int64_t size = 0;
    for (const auto &group : groups_) size += static_cast<int64_t>(group.second.size());
    return size;
  }
  int64_t started() noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    return descriptor_ >= 0 && !stopping_;
  }
  void stop() noexcept {
    std::lock_guard<std::mutex> joining(joinMu_);
    {
      std::lock_guard<std::mutex> lock(mu_);
      stopping_ = true;
      for (auto &group : groups_)
        for (Waiter *waiter : group.second) settle(*waiter, Result::Cancelled);
      groups_.clear();
      wake();
    }
    if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> lock(mu_);
    for (int &fd : wake_) { if (fd >= 0) ::close(fd); fd = -1; }
    if (descriptor_ >= 0) ::close(descriptor_);
    descriptor_ = -1;
  }

 private:
  bool start() noexcept {
    if (descriptor_ >= 0) return true;
#ifdef __linux__
    descriptor_ = ::epoll_create1(EPOLL_CLOEXEC);
#else
    descriptor_ = ::kqueue();
    if (descriptor_ >= 0 && ::fcntl(descriptor_, F_SETFD, FD_CLOEXEC) < 0) return cleanupStart();
#endif
    if (descriptor_ < 0 || ::pipe(wake_.data()) != 0) return cleanupStart();
    for (const int fd : wake_) {
      const int flags = ::fcntl(fd, F_GETFL);
      if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
          ::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) return cleanupStart();
    }
#ifdef __linux__
    epoll_event control{};
    control.events = EPOLLIN;
    control.data.fd = wake_[0];
    if (::epoll_ctl(descriptor_, EPOLL_CTL_ADD, wake_[0], &control) < 0) return cleanupStart();
#else
    struct kevent control;
    EV_SET(&control, wake_[0], EVFILT_READ, EV_ADD, 0, 0, nullptr);
    if (::kevent(descriptor_, &control, 1, nullptr, 0, nullptr) < 0) return cleanupStart();
#endif
    try { thread_ = std::thread([this] { run(); }); }
    catch (...) { return cleanupStart(); }
    return true;
  }
  bool cleanupStart() noexcept {
    for (int &fd : wake_) { if (fd >= 0) ::close(fd); fd = -1; }
    if (descriptor_ >= 0) ::close(descriptor_);
    descriptor_ = -1;
    return false;
  }
  void wake() noexcept {
    if (wake_[1] >= 0) { const char byte = 1; (void)::write(wake_[1], &byte, 1); }
  }
  bool arm(uintptr_t socket) noexcept {
    const auto found = groups_.find(socket);
    if (found == groups_.end()) return true;
    bool read = false, write = false;
    for (Waiter *waiter : found->second) {
      read |= waiter->interest == Interest::Read;
      write |= waiter->interest == Interest::Write;
    }
#ifdef __linux__
    epoll_event event{};
    event.events = (read ? EPOLLIN : 0U) | (write ? EPOLLOUT : 0U);
    event.data.fd = static_cast<int>(socket);
    if (::epoll_ctl(descriptor_, EPOLL_CTL_MOD, static_cast<int>(socket), &event) == 0) return true;
    return errno == ENOENT && ::epoll_ctl(descriptor_, EPOLL_CTL_ADD, static_cast<int>(socket), &event) == 0;
#else
    struct kevent events[2];
    EV_SET(&events[0], socket, EVFILT_READ, read ? EV_ADD : EV_DELETE, 0, 0, nullptr);
    EV_SET(&events[1], socket, EVFILT_WRITE, write ? EV_ADD : EV_DELETE, 0, 0, nullptr);
    // EV_DELETE on an absent filter is harmless; apply filters separately.
    for (int i = 0; i < 2; ++i)
      if (::kevent(descriptor_, &events[i], 1, nullptr, 0, nullptr) < 0 && errno != ENOENT) return false;
    return true;
#endif
  }
  void disarm(uintptr_t socket) noexcept {
#ifdef __linux__
    (void)::epoll_ctl(descriptor_, EPOLL_CTL_DEL, static_cast<int>(socket), nullptr);
#else
    for (const short filter : {EVFILT_READ, EVFILT_WRITE}) {
      struct kevent event;
      EV_SET(&event, socket, filter, EV_DELETE, 0, 0, nullptr);
      (void)::kevent(descriptor_, &event, 1, nullptr, 0, nullptr);
    }
#endif
  }
  void removeDeadline(Waiter &waiter) noexcept {
    if (waiter.hasDeadline) {
      deadlines_.erase(waiter.deadlineEntry);
      waiter.hasDeadline = false;
    }
  }
  void remove(Waiter &waiter) noexcept {
    removeDeadline(waiter);
    const auto found = groups_.find(waiter.socket);
    if (found == groups_.end()) return;
    auto &group = found->second;
    group.erase(std::remove(group.begin(), group.end(), &waiter), group.end());
    if (group.empty()) { disarm(waiter.socket); groups_.erase(found); }
    else arm(waiter.socket);
  }
  void settle(Waiter &waiter, Result result) noexcept {
    removeDeadline(waiter);
    waiter.done = true;
    waiter.result = result;
    sched::notify(waiter.node);
  }
  int timeout() noexcept {
    if (deadlines_.empty()) return -1;
    const auto ms = std::chrono::ceil<std::chrono::milliseconds>(
        deadlines_.begin()->first - Clock::now()).count();
    return static_cast<int>(std::clamp<int64_t>(ms, 0, INT_MAX));
  }
  void run() noexcept {
    for (;;) {
      int delay;
      { std::lock_guard<std::mutex> lock(mu_); if (stopping_) return; delay = timeout(); }
#ifdef __linux__
      epoll_event events[64];
      const int count = ::epoll_wait(descriptor_, events, 64, delay);
#else
      struct kevent events[64];
      timespec limit{delay < 0 ? 0 : delay / 1000, delay < 0 ? 0 : (delay % 1000) * 1000000L};
      const int count = ::kevent(descriptor_, nullptr, 0, events, 64, delay < 0 ? nullptr : &limit);
#endif
      const bool failed = count < 0 && errno != EINTR;
      if (count < 0 && !failed) continue;
      std::lock_guard<std::mutex> lock(mu_);
      if (stopping_) return;
      for (int i = 0; i < count; ++i) {
#ifdef __linux__
        const uintptr_t socket = static_cast<uintptr_t>(events[i].data.fd);
        const bool read = (events[i].events & (EPOLLIN | EPOLLHUP | EPOLLERR)) != 0;
        const bool write = (events[i].events & (EPOLLOUT | EPOLLHUP | EPOLLERR)) != 0;
#else
        const uintptr_t socket = events[i].ident;
        const bool read = events[i].filter == EVFILT_READ || (events[i].flags & (EV_EOF | EV_ERROR));
        const bool write = events[i].filter == EVFILT_WRITE || (events[i].flags & (EV_EOF | EV_ERROR));
#endif
        if (socket == static_cast<uintptr_t>(wake_[0])) {
          char bytes[128]; while (::read(wake_[0], bytes, sizeof(bytes)) > 0) {}
          continue;
        }
        const auto found = groups_.find(socket);
        if (found == groups_.end()) continue;
        auto &group = found->second;
        group.erase(std::remove_if(group.begin(), group.end(), [&](Waiter *waiter) {
          if (!(waiter->interest == Interest::Read ? read : write)) return false;
          settle(*waiter, Result::Ready);
          return true;
        }), group.end());
        if (group.empty()) { disarm(socket); groups_.erase(found); }
        else arm(socket);
      }
      if (failed) {
        for (auto &group : groups_) {
          for (Waiter *waiter : group.second) settle(*waiter, Result::Failed);
          disarm(group.first);
        }
        groups_.clear();
      } else {
        const auto now = Clock::now();
        while (!deadlines_.empty() && deadlines_.begin()->first <= now) {
          Waiter *waiter = deadlines_.begin()->second;
          remove(*waiter);
          settle(*waiter, Result::Timeout);
        }
      }
    }
  }
  std::mutex mu_, joinMu_;
  std::map<uintptr_t, std::vector<Waiter *>> groups_;
  Deadlines deadlines_;
  int descriptor_ = -1;
  std::array<int, 2> wake_{{-1, -1}};
  std::thread thread_;
  bool stopping_ = false;
};

Poller &poller() noexcept {
  static Poller *const instance = [] {
    auto *value = new Poller;
    std::atexit(thesis_io_poller_shutdown);
    return value;
  }();
  return *instance;
}
}
Backend backend() noexcept {
  static const Backend selected = [] {
    const char *mode = std::getenv("THESIS_IO");
    return mode && std::strcmp(mode, "block") == 0 ? Backend::Block : Backend::Poll;
  }();
  return selected;
}
bool enabled() noexcept { return backend() == Backend::Poll; }
Result wait(uintptr_t socket, const std::atomic<bool> &closed, Interest interest,
            Clock::time_point deadline) noexcept {
  return enabled() ? poller().wait(socket, closed, interest, deadline) : Result::Failed;
}
void closeWaits(std::atomic<bool> &closed) noexcept {
  if (enabled()) poller().close(closed);
  else closed.store(true, std::memory_order_release);
}
}
extern "C" int64_t thesis_io_poller_started() noexcept { return thesis::io::enabled() ? thesis::io::poller().started() : 0; }
extern "C" int64_t thesis_io_waiters() noexcept { return thesis::io::enabled() ? thesis::io::poller().size() : 0; }
extern "C" int64_t thesis_io_iocp_completions() noexcept { return 0; }
extern "C" void thesis_io_poller_shutdown() noexcept { if (thesis::io::enabled()) thesis::io::poller().stop(); }
#endif
