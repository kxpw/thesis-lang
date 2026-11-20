#pragma once

#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace thesis::tls_client {
namespace detail {
inline std::atomic<uintptr_t> nextToken{1};
inline uintptr_t token() {
  auto current = nextToken.load(std::memory_order_relaxed);
  while (current != std::numeric_limits<uintptr_t>::max())
    if (nextToken.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) return current;
  throw std::overflow_error("TLS client token range exhausted");
}
}
/// Opaque tokens never dereference caller pointers and never reuse IDs.
/// Removed controls remain alive while operations hold their shared leases.
template <class Entry> class Registry {
 public:
  /// Publish only a fully initialized connection.
  void *publish(std::shared_ptr<Entry> entry) {
    const auto id = detail::token();
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.emplace(id, std::move(entry));
    return reinterpret_cast<void *>(id);
  }
  /// Acquire a control lease; registry locks never cover network waits.
  std::shared_ptr<Entry> get(void *handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = entries_.find(reinterpret_cast<uintptr_t>(handle));
    return found == entries_.end() ? nullptr : found->second;
  }
  /// Remove ownership atomically before initiating cancellation/cleanup.
  std::shared_ptr<Entry> remove(void *handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = entries_.find(reinterpret_cast<uintptr_t>(handle));
    if (found == entries_.end()) return nullptr;
    auto entry = std::move(found->second);
    entries_.erase(found);
    return entry;
  }
  /// Registered live controls, excluding removed in-flight leases.
  int64_t size() {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int64_t>(entries_.size());
  }
 private:
  std::mutex mutex_;
  std::unordered_map<uintptr_t, std::shared_ptr<Entry>> entries_;
};
/// Fail fast on concurrent mutable use rather than blocking a scheduler worker.
template <class Entry> class Operation {
 public:
  /// Close may exclusively acquire an entry it has already marked closed.
  explicit Operation(std::shared_ptr<Entry> entry, bool closing = false) : entry_(std::move(entry)) {
    if (!entry_ || (!closing && entry_->closed.load(std::memory_order_acquire))) return;
    acquired_ = !entry_->busy.test_and_set(std::memory_order_acquire);
    if (acquired_ && !closing && entry_->closed.load(std::memory_order_acquire)) {
      entry_->busy.clear(std::memory_order_release);
      acquired_ = false;
    }
  }
  ~Operation() { if (acquired_) entry_->busy.clear(std::memory_order_release); }
  Operation(const Operation &) = delete;
  Operation &operator=(const Operation &) = delete;
  /// Whether this lease owns the session's mutable operation.
  explicit operator bool() const noexcept { return acquired_; }
  /// Control remains valid until this lease is released.
  Entry *get() const noexcept { return acquired_ ? entry_.get() : nullptr; }
 private:
  std::shared_ptr<Entry> entry_;
  bool acquired_ = false;
};
} // namespace thesis::tls_client
