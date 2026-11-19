#include "http_server.h"

#include "net.h"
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

bool sendAll(net::Connection *connection, std::string_view bytes, net::Deadline deadline) {
  while (!bytes.empty()) {
    if (Clock::now() >= deadline) return false;
    const auto sent = net::send(connection, bytes.data(), bytes.size(), deadline);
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
  net::Listener *listener = nullptr;
  std::atomic<bool> stopping{false};
  bool started = false;
  std::atomic<bool> failed{false};
  std::atomic<uint64_t> accepted{0}, active{0}, peak{0}, requests{0}, errors{0};

  State(ServerOptions opts, Handler callback) : options(std::move(opts)), handler(std::move(callback)) {}

  void stop() noexcept {
    std::lock_guard<std::mutex> lock(lifecycle);
    stopping.store(true, std::memory_order_release);
    if (listener) net::close(listener);
  }

  void sendError(net::Connection *connection, int status) {
    errors.fetch_add(1, std::memory_order_relaxed);
    sendAll(connection, serialize_response(errorResponse(status), false), Clock::now() + options.write_timeout);
  }

  void connectionLoop(net::Connection *connection) {
    Parser parser(options.request_limits);
    std::array<char, 4096> buffer;
    std::string_view remaining;
    for (unsigned handled = 0; handled < options.max_requests_per_connection; ++handled) {
      if (stopping.load(std::memory_order_acquire)) return;
      auto deadline = Clock::now() + options.idle_timeout;
      bool received = false;
      for (;;) {
        if (remaining.empty()) {
          const auto read = net::recv(connection, buffer.data(), buffer.size(), deadline);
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
        requests.fetch_add(1, std::memory_order_relaxed);
        bool keep = false;
        std::string wire;
        try {
          auto response = handler(request);
          if (response.body.size() > options.max_response_bytes)
            throw std::length_error("HTTP handler response body limit");
          size_t headerSize = 0;
          for (const auto &header : response.headers) {
            if (header.first.size() > 32768 - headerSize) throw std::length_error("HTTP response header limit");
            headerSize += header.first.size();
            if (header.second.size() > 32768 - headerSize) throw std::length_error("HTTP response header limit");
            headerSize += header.second.size();
            if (headerSize > 32764) throw std::length_error("HTTP response header limit");
            headerSize += 4;
          }
          keep = request.keep_alive && handled + 1 < options.max_requests_per_connection &&
                 !stopping.load(std::memory_order_acquire);
          wire = serialize_response(response, keep, request.method == "HEAD");
        } catch (...) {
          errors.fetch_add(1, std::memory_order_relaxed);
          sendAll(connection, serialize_response(errorResponse(500), false, request.method == "HEAD"),
                  Clock::now() + options.write_timeout);
          return;
        }
        if (!sendAll(connection, wire, Clock::now() + options.write_timeout) || !keep) return;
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
      const auto current = active.fetch_add(1, std::memory_order_relaxed) + 1;
      auto old = peak.load(std::memory_order_relaxed);
      while (old < current && !peak.compare_exchange_weak(old, current, std::memory_order_relaxed)) {}
      try { connectionLoop(connection.get()); }
      catch (...) { errors.fetch_add(1, std::memory_order_relaxed); }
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
        blockingSlots.emplace_back([state = state_.get()] { state->slot(); });
      } else {
        auto *context = static_cast<State **>(thesis_task_context_new(sizeof(State *)));
        *context = state_.get();
        slots.push_back(thesis_spawn([](void *ctx, void *) { (*static_cast<State **>(ctx))->slot(); },
                                     context, 1, nullptr));
      }
    }
  } catch (...) {
    state_->failed.store(true, std::memory_order_release);
    stop();
  }
  for (auto &thread : blockingSlots) thread.join();
  for (void *task : slots) thesis_task_destroy(task);
  return !state_->failed.load(std::memory_order_acquire);
}

void Server::stop() noexcept { state_->stop(); }
ServerStats Server::stats() const noexcept {
  return {state_->accepted.load(), state_->active.load(), state_->peak.load(),
          state_->requests.load(), state_->errors.load()};
}
}
