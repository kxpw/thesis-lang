#include "http_pool.h"

#include "collections.h"
#include "memory.h"
#include "net.h"
#include "tls.h"

#include <chrono>
#include <array>
#include <cstdlib>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
struct Transport {
  void *net = nullptr;
  void *tls = nullptr;
  ~Transport() {
    if (tls) thesis_tls_close(tls);
    else if (net) thesis_net_close_raw(nullptr, net);
  }
};
struct Idle {
  std::string origin;
  std::unique_ptr<Transport> transport;
  Clock::time_point returned;
};
struct Pool {
  std::mutex mutex;
  std::vector<Idle> idle;
  std::map<std::string, size_t> origins;
  size_t total = 0;
  uint64_t epoch = 0;
  Pool() { idle.reserve(32); }
  void remove(const std::string &origin) noexcept {
    if (--origins.at(origin) == 0) origins.erase(origin);
    --total;
  }
  void expire(std::array<std::unique_ptr<Transport>, 32> &retired) {
    const auto limit = Clock::now() - std::chrono::seconds(30);
    size_t removed = 0;
    for (size_t i = 0; i < idle.size();) {
      if (idle[i].returned > limit) { ++i; continue; }
      // Move ownership out before erasing. TLS shutdown may suspend, so the
      // retired transports must be destroyed after releasing the pool mutex.
      retired[removed++] = std::move(idle[i].transport);
      remove(idle[i].origin);
      idle.erase(idle.begin() + static_cast<std::ptrdiff_t>(i));
    }
  }
};
Pool &pool() {
  static Pool instance;
  return instance;
}
}

namespace thesis_http {
struct ConnectionLease::State {
  std::string origin;
  std::unique_ptr<Transport> transport;
  uint64_t epoch = 0;
  bool reserved = false, reused = false, reusable = false;
};

ConnectionLease::ConnectionLease(const Url &url, int64_t &error, int64_t timeoutMs) : state_(std::make_unique<State>()) {
  state_->transport = std::make_unique<Transport>();
  state_->origin = (url.tls ? "https://" : "http://") + asciiLower(url.host) + ":" + std::to_string(url.port);
  auto &p = pool();
  std::array<std::unique_ptr<Transport>, 32> retired;
  {
    std::lock_guard<std::mutex> lock(p.mutex);
    p.expire(retired);
    state_->epoch = p.epoch;
    for (size_t i = 0; i < p.idle.size(); ++i) {
      if (p.idle[i].origin != state_->origin) continue;
      state_->transport = std::move(p.idle[i].transport);
      p.idle.erase(p.idle.begin() + static_cast<std::ptrdiff_t>(i));
      state_->reserved = state_->reused = true;
      return;
    }
    const auto found = p.origins.find(state_->origin);
    if (p.total >= 64 || (found != p.origins.end() && found->second >= 8)) {
      error = -2; // Capacity exhaustion, distinct from TLS provider errors.
      return;
    }
    ++p.origins[state_->origin];
    ++p.total;
    state_->reserved = true;
  }
  void *host = thesis_text_from_utf8(url.host.data(), static_cast<int64_t>(url.host.size()));
  if (url.tls) state_->transport->tls = thesis_tls_connect_timeout(host, url.port, 1, timeoutMs, &error);
  else state_->transport->net = thesis_net_connect_timeout_raw(nullptr, host, url.port, timeoutMs, &error);
  thesis_release(host);
  static const bool registered = std::atexit(thesis_http_pool_clear) == 0;
  (void)registered;
}

ConnectionLease::~ConnectionLease() {
  if (!state_ || !state_->reserved) return;
  auto &p = pool();
  std::lock_guard<std::mutex> lock(p.mutex);
  if (state_->reusable && valid() && state_->epoch == p.epoch && p.idle.size() < 32) {
    p.idle.push_back({std::move(state_->origin), std::move(state_->transport), Clock::now()});
  } else {
    p.remove(state_->origin);
  }
}
void *ConnectionLease::net() const noexcept { return state_->transport ? state_->transport->net : nullptr; }
void *ConnectionLease::tls() const noexcept { return state_->transport ? state_->transport->tls : nullptr; }
bool ConnectionLease::valid() const noexcept { return net() || tls(); }
bool ConnectionLease::reused() const noexcept { return state_->reused; }
void ConnectionLease::reuse(bool permitted) noexcept { state_->reusable = permitted; }
void ConnectionLease::discard() noexcept {
  if (!state_->reserved) return;
  auto &p = pool();
  {
    std::lock_guard<std::mutex> lock(p.mutex);
    p.remove(state_->origin);
    state_->reserved = false;
  }
  state_->transport.reset();
}
}

extern "C" void thesis_http_pool_clear() noexcept {
  auto &p = pool();
  std::array<std::unique_ptr<Transport>, 32> retired;
  {
    std::lock_guard<std::mutex> lock(p.mutex);
    ++p.epoch;
    size_t i = 0;
    for (auto &idle : p.idle) {
      p.remove(idle.origin);
      retired[i++] = std::move(idle.transport);
    }
    p.idle.clear(); // Empty ownership shells; retain the bounded vector capacity.
  }
}
extern "C" int64_t thesis_http_pool_live() noexcept {
  auto &p = pool();
  std::lock_guard<std::mutex> lock(p.mutex);
  return static_cast<int64_t>(p.total);
}
extern "C" int64_t thesis_http_pool_idle() noexcept {
  auto &p = pool();
  std::lock_guard<std::mutex> lock(p.mutex);
  return static_cast<int64_t>(p.idle.size());
}
