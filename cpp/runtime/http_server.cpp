#include "http_server.h"
#include "http_stream.h"

#include "net.h"
#include "memory.h"
#include "poller.h"
#include "sched.h"
#include "task.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace thesis::http_server {
namespace {
namespace net = thesis::http_transport;
using Clock = std::chrono::steady_clock;
using Connection = std::unique_ptr<net::Connection, decltype(static_cast<void (*)(net::Connection *)>(net::destroy))>;

bool sendAll(Stream &connection, std::string_view bytes, net::Deadline deadline) {
  while (!bytes.empty()) {
    if (Clock::now() >= deadline) return false;
    const auto sent = connection.send(bytes.data(), bytes.size(), deadline);
    if (sent.status != net::Status::ok || sent.bytes == 0 || sent.bytes > bytes.size()) return false;
    bytes.remove_prefix(sent.bytes);
  }
  return true;
}

Response errorResponse(int status) {
  Response response;
  response.status = status;
  response.headers.emplace_back("Content-Type", "text/plain; charset=utf-8");
  response.body = std::to_string(status) + "\n";
  return response;
}
}

struct Server::State {
  ServerOptions options;
  Handler handler;
  mutable std::mutex lifecycle;
  std::mutex connectionsMutex;
  std::vector<net::Connection *> connections;
  net::Listener *listener = nullptr;
  std::atomic<bool> stopping{false};
  bool started = false;
  std::atomic<bool> failed{false};
  std::atomic<uint64_t> accepted{0}, active{0}, peak{0}, requests{0}, errors{0};
  std::atomic<uint64_t> reservations{0};
  // 两套直方图，bucket i 覆盖 [2^i, 2^(i+1)) 微秒：
  //   work    —— 解析到响应字节备好（纯服务端工作）；
  //   latency —— 再加上写出全部字节的等待。连接多、压测端收得慢时，后者包含
  //              客户端背压，不是服务端成本，所以两个数要分开看。
  static constexpr unsigned kLatencyBuckets = 40;
  std::atomic<uint64_t> work[kLatencyBuckets] = {};
  std::atomic<uint64_t> workSamples{0};
  std::atomic<uint64_t> workTotal{0};
  std::atomic<uint64_t> latency[kLatencyBuckets] = {};
  std::atomic<uint64_t> latencySamples{0};
  std::atomic<uint64_t> latencyTotal{0};

  State(ServerOptions opts, Handler callback) : options(std::move(opts)), handler(std::move(callback)) {
    connections.reserve(std::min<unsigned>(options.max_connections, 16384));
  }

  static unsigned bucketFor(int64_t micros) noexcept {
    if (micros < 0) micros = 0;
    unsigned bucket = 0;
    while (bucket + 1 < kLatencyBuckets && (int64_t{1} << bucket) <= micros) ++bucket;
    return bucket;
  }

  static void record(std::atomic<uint64_t> *buckets, std::atomic<uint64_t> &samples,
                     std::atomic<uint64_t> &total, int64_t micros) noexcept {
    buckets[bucketFor(micros)].fetch_add(1, std::memory_order_relaxed);
    samples.fetch_add(1, std::memory_order_relaxed);
    total.fetch_add(static_cast<uint64_t>(micros < 0 ? 0 : micros), std::memory_order_relaxed);
  }

  void recordWork(int64_t micros) noexcept { record(work, workSamples, workTotal, micros); }
  void recordLatency(int64_t micros) noexcept { record(latency, latencySamples, latencyTotal, micros); }

  /// 桶上界（微秒）；没有样本时返回 0 —— 宁可报「没有」也不报假的小值。
  static uint64_t percentileOf(const std::atomic<uint64_t> *buckets, uint64_t total,
                               double q) noexcept {
    if (total == 0) return 0;
    uint64_t want = static_cast<uint64_t>(q * static_cast<double>(total));
    if (want >= total) want = total - 1;
    uint64_t seen = 0;
    for (unsigned i = 0; i < kLatencyBuckets; ++i) {
      seen += buckets[i].load(std::memory_order_relaxed);
      if (seen > want) return uint64_t{1} << std::min(i + 1, kLatencyBuckets - 1);
    }
    return 0;
  }

  void stop() noexcept {
    std::lock_guard<std::mutex> lock(lifecycle);
    stopping.store(true, std::memory_order_release);
    if (listener) net::close(listener);
  }

  void cancelConnections() noexcept {
    stop();
    // Registration, removal and close share this mutex. No borrower can be
    // destroyed while close runs, and close itself never waits for completion.
    std::lock_guard<std::mutex> lock(connectionsMutex);
    for (auto *connection : connections) net::close(connection);
  }

  void sendError(Stream &connection, int status) {
    errors.fetch_add(1, std::memory_order_relaxed);
    sendAll(connection, serialize_response(errorResponse(status), false), Clock::now() + options.write_timeout);
  }

  bool reserveRequest() noexcept {
    if (options.max_total_requests == 0) return true;
    auto current = reservations.load(std::memory_order_relaxed);
    while (current < options.max_total_requests) {
      if (reservations.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) {
        // Closing the listener wakes accepts, but never closes active connections.
        if (current + 1 == options.max_total_requests) stop();
        return true;
      }
    }
    return false;
  }

  void connectionLoop(net::Connection *transport) {
    Stream connection(transport, options.tls_context);
    if (!connection.handshake(Clock::now() + options.request_timeout)) {
      errors.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    Parser parser(options.request_limits);
    std::array<char, 4096> buffer;
    std::string_view remaining;
    for (unsigned handled = 0; handled < options.max_requests_per_connection; ++handled) {
      if (stopping.load(std::memory_order_acquire)) return;
      auto deadline = Clock::now() + options.idle_timeout;
      bool received = false;
      Clock::time_point requestStart{};
      for (;;) {
        if (remaining.empty()) {
          const auto read = connection.recv(buffer.data(), buffer.size(), deadline);
          if (read.status == net::Status::timeout) {
            if (received && !stopping.load(std::memory_order_acquire)) sendError(connection, 408);
            return;
          }
          if (read.status != net::Status::ok || read.bytes == 0 || read.bytes > buffer.size()) {
            if (read.status == net::Status::eof && received && !stopping.load(std::memory_order_acquire))
              sendError(connection, 400);
            return;
          }
          remaining = std::string_view(buffer.data(), read.bytes);
        }
        if (!received) {
          if (stopping.load(std::memory_order_acquire)) return;
          received = true;
          requestStart = Clock::now();
          deadline = Clock::now() + options.request_timeout;
        }
        if (Clock::now() >= deadline) { sendError(connection, 408); return; }
        const auto parsed = parser.feed(remaining);
        if (parsed.consumed > remaining.size()) throw std::logic_error("HTTP parser consumption");
        remaining.remove_prefix(parsed.consumed);
        if (parsed.event == ParseEvent::need_more) {
          if (!remaining.empty()) throw std::logic_error("HTTP parser stalled");
          continue;
        }
        if (parsed.event == ParseEvent::continue_100) {
          if (!sendAll(connection, continue_response, std::min(deadline, Clock::now() + options.write_timeout))) return;
          continue;
        }
        if (parsed.event == ParseEvent::error) { sendError(connection, parsed.status); return; }
        const auto request = parser.take_request();
        const auto workStart = Clock::now();
        bool keep = false;
        std::string wire;
        try {
          if (!reserveRequest()) { sendError(connection, 503); return; }
          requests.fetch_add(1, std::memory_order_relaxed);
          auto response = handler(request);
          validate_response_limits(response, options.max_response_bytes);
          keep = request.keep_alive && handled + 1 < options.max_requests_per_connection &&
                 !stopping.load(std::memory_order_acquire);
          wire = serialize_response(response, keep, request.method == "HEAD");
        } catch (...) {
          errors.fetch_add(1, std::memory_order_relaxed);
          sendAll(connection, serialize_response(errorResponse(500), false, request.method == "HEAD"),
                  Clock::now() + options.write_timeout);
          return;
        }
        recordWork(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - workStart).count());
        if (!sendAll(connection, wire, Clock::now() + options.write_timeout) || !keep) return;
        recordLatency(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - requestStart).count());
        break;
      }
    }
  }

  void slot() noexcept {
    while (!stopping.load(std::memory_order_acquire)) {
      net::Connection *raw = nullptr;
      const auto status = net::accept(listener, raw);
      Connection connection(raw, static_cast<void (*)(net::Connection *)>(net::destroy));
      if (status != net::Status::ok || !connection) {
        if (!stopping.load(std::memory_order_acquire)) {
          errors.fetch_add(1, std::memory_order_relaxed);
          failed.store(true, std::memory_order_release);
          stop();
        }
        return;
      }
      if (stopping.load(std::memory_order_acquire)) return;
      accepted.fetch_add(1, std::memory_order_relaxed);
      {
        std::lock_guard<std::mutex> lock(connectionsMutex);
        if (stopping.load(std::memory_order_acquire)) return;
        connections.push_back(connection.get());
      }
      const auto current = active.fetch_add(1, std::memory_order_relaxed) + 1;
      auto old = peak.load(std::memory_order_relaxed);
      while (old < current && !peak.compare_exchange_weak(old, current, std::memory_order_relaxed)) {}
      try { connectionLoop(connection.get()); }
      catch (...) { errors.fetch_add(1, std::memory_order_relaxed); }
      {
        std::lock_guard<std::mutex> lock(connectionsMutex);
        connections.erase(std::remove(connections.begin(), connections.end(), connection.get()), connections.end());
      }
      connection.reset();
      active.fetch_sub(1, std::memory_order_relaxed);
    }
  }
};

Server::Server(ServerOptions options, Handler handler) : state_(new State(std::move(options), std::move(handler))) {
  const auto &opt = state_->options;
  using namespace std::chrono_literals;
  if (!state_->handler || opt.port < 0 || opt.port > 65535 || opt.backlog <= 0 ||
      opt.max_connections == 0 || opt.max_connections > 16384 || opt.max_requests_per_connection == 0 ||
      opt.max_response_bytes == 0 || opt.max_response_bytes > 8 * 1024 * 1024 ||
      opt.request_limits.max_header_bytes == 0 || opt.request_limits.max_header_bytes > 64 * 1024 ||
      opt.request_limits.max_body_bytes > 8 * 1024 * 1024 ||
      opt.request_limits.max_trailer_bytes > 64 * 1024 ||
      opt.request_limits.max_chunk_line_bytes > 4096 ||
      opt.request_limits.max_chunk_metadata_bytes > 1024 * 1024 ||
      opt.idle_timeout <= 0ms || opt.request_timeout <= 0ms || opt.write_timeout <= 0ms ||
      opt.idle_timeout > 1h || opt.request_timeout > 1h || opt.write_timeout > 1h)
    throw std::invalid_argument("invalid HTTP server options");
}

Server::~Server() {
  stop();
  if (state_->listener) net::destroy(state_->listener);
}

bool Server::listen() {
  std::lock_guard<std::mutex> lock(state_->lifecycle);
  if (state_->listener || state_->stopping.load(std::memory_order_acquire)) return false;
  const auto &opt = state_->options;
  state_->listener = net::listen(opt.host.c_str(), opt.port, opt.backlog);
  return state_->listener != nullptr;
}

int Server::port() const noexcept {
  std::lock_guard<std::mutex> lock(state_->lifecycle);
  return state_->listener ? net::local_port(state_->listener) : -1;
}

bool Server::serve() {
  const auto *callerCancellation = thesis_task_cancel_token();
  // The bounded blocking backend does not use Fibers; an idle connection
  // consumes one OS thread. Keep it separate from the asynchronous M:N path.
  const bool threads = thesis::io::backend() == thesis::io::Backend::Block || thesis::sched::threadBackend();
  if (threads && state_->options.max_connections > 256) return false;
  std::vector<void *> slots;
  std::vector<std::thread> blockingSlots;
  if (threads) blockingSlots.reserve(state_->options.max_connections);
  slots.reserve(state_->options.max_connections);
  {
    std::lock_guard<std::mutex> lock(state_->lifecycle);
    if (!state_->listener || state_->started || state_->stopping.load(std::memory_order_acquire)) return false;
    state_->started = true;
  }
  try {
    for (unsigned i = 0; i < state_->options.max_connections; ++i) {
      if (state_->stopping.load(std::memory_order_acquire)) break;
      if (threads) {
        blockingSlots.emplace_back([state = state_.get()] {
          const auto exchange = state->options.exchange_domain;
          const void *previous = exchange ? exchange(state->options.type_domain) : nullptr;
          state->slot();
          thesis_drain();
          if (exchange) (void)exchange(previous);
        });
      } else {
        auto *context = static_cast<State **>(thesis_task_context_new(sizeof(State *)));
        *context = state_.get();
        slots.push_back(thesis_spawn_in_domain(
            [](void *ctx, void *) { (*static_cast<State **>(ctx))->slot(); }, context, 1,
            nullptr, state_->options.type_domain, state_->options.exchange_domain));
      }
    }
  } catch (...) {
    state_->failed.store(true, std::memory_order_release);
    state_->cancelConnections();
  }
  std::atomic<bool> observerDone{false};
  std::thread observer;
  if (callerCancellation) {
    try {
      observer = std::thread([&] {
        while (!observerDone.load(std::memory_order_acquire)) {
          if (callerCancellation->load(std::memory_order_acquire)) {
            state_->cancelConnections();
            // Keep every task handle alive until the observer has joined.
            // Transport waits register cancellation nodes in these tasks.
            for (void *task : slots) thesis_task_cancel(task);
            return;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
      });
    } catch (...) {
      state_->failed.store(true, std::memory_order_release);
      state_->cancelConnections();
      for (void *task : slots) thesis_task_cancel(task);
    }
  }
  for (auto &thread : blockingSlots) thread.join();
  for (void *task : slots) (void)thesis_join(task);
  observerDone.store(true, std::memory_order_release);
  if (observer.joinable()) observer.join();
  for (void *task : slots) thesis_task_destroy(task);
  return !state_->failed.load(std::memory_order_acquire);
}

void Server::stop() noexcept { state_->stop(); }
ServerStats Server::stats() const noexcept {
  ServerStats out{};
  out.accepted = state_->accepted.load();
  out.active = state_->active.load();
  out.peak_active = state_->peak.load();
  out.requests = state_->requests.load();
  out.errors = state_->errors.load();
  out.latency_samples = state_->latencySamples.load();
  if (out.latency_samples != 0)
    out.latency_mean_us = state_->latencyTotal.load() / out.latency_samples;
    out.work_samples = state_->workSamples.load();
  if (out.work_samples != 0) out.work_mean_us = state_->workTotal.load() / out.work_samples;
  out.work_p50_us = State::percentileOf(state_->work, out.work_samples, 0.50);
  out.work_p99_us = State::percentileOf(state_->work, out.work_samples, 0.99);
  out.latency_p50_us = State::percentileOf(state_->latency, out.latency_samples, 0.50);
  out.latency_p99_us = State::percentileOf(state_->latency, out.latency_samples, 0.99);
  return out;
}
}
