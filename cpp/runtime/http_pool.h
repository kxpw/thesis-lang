#pragma once

#include "http.h"

#include <memory>
#include <string>

namespace thesis_http {
/// An exclusively leased transport. Returning a lease reuses it only after a
/// completely consumed, self-delimited response. No TLS session is used twice
/// concurrently. Pool bounds include connections being established.
class ConnectionLease {
public:
  ConnectionLease(const Url &url, int64_t &error, int64_t timeout_ms = 30000);
  ~ConnectionLease();
  ConnectionLease(const ConnectionLease &) = delete;
  ConnectionLease &operator=(const ConnectionLease &) = delete;
  void *net() const noexcept;
  void *tls() const noexcept;
  bool valid() const noexcept;
  bool reused() const noexcept;
  void reuse(bool permitted) noexcept;
  /// Closes this lease immediately and releases its capacity reservation.
  void discard() noexcept;
private:
  struct State;
  std::unique_ptr<State> state_;
};
}

extern "C" {
/// Drops all idle connections. Existing leases cannot repopulate the old pool.
void thesis_http_pool_clear() noexcept;
/// Counts active plus idle pooled transports, including connect reservations.
int64_t thesis_http_pool_live() noexcept;
/// Counts idle connections, bounded globally to 32.
int64_t thesis_http_pool_idle() noexcept;
}
