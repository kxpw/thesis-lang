#pragma once

#include "http_server_protocol.h"
#include "task.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace thesis::tls { class Context; }

namespace thesis::http_server {
struct ServerOptions {
  std::string host = "127.0.0.1";
  int port = 8080;
  int backlog = 1024;
  unsigned max_connections = 1024;
  unsigned max_requests_per_connection = 1000;
  /// Zero means unlimited; otherwise reserve at most this many handler calls.
  uint64_t max_total_requests = 0;
  /// JIT descriptor domain propagated to every service task and thread.
  const void *type_domain = nullptr;
  ThesisTaskDomainExchange exchange_domain = nullptr;
  /// Optional authenticated TLS provider, shared by all connection sessions.
  std::shared_ptr<tls::Context> tls_context;
  size_t max_response_bytes = 256 * 1024;
  Limits request_limits{32 * 1024, 256 * 1024};
  std::chrono::milliseconds idle_timeout{15000};
  std::chrono::milliseconds request_timeout{10000};
  std::chrono::milliseconds write_timeout{10000};
};

struct ServerStats {
  uint64_t accepted = 0, active = 0, peak_active = 0, requests = 0, errors = 0;
  // 服务端自测延迟，按 2 的幂分桶，`*_us` 是所在桶的上界：
  //   work    —— 请求完整可用 → 响应字节备好（解析 + handler + 序列化）；
  //   latency —— 请求首个字节 → 响应全部字节交给内核（多了等写出的时间，
  //              连接多、压测端收得慢时这段是客户端背压）。
  // 用途是把「服务端花了多少」和「压测端排队/串行收发花了多少」分开——端到端
  // p99 里这两者混在一起，看不出该优化哪里。错误分支与 100-continue 不计入。
  uint64_t work_samples = 0;
  uint64_t work_mean_us = 0;
  uint64_t work_p50_us = 0;
  uint64_t work_p99_us = 0;
  uint64_t latency_samples = 0;
  uint64_t latency_mean_us = 0;
  uint64_t latency_p50_us = 0;
  uint64_t latency_p99_us = 0;
};

// Handler 在多个任务中并发调用。由调用方提供线程安全的处理器；不要在处理器内
// 使用阻塞 FFI，不要销毁 Server。stop 可以由其它线程调用。
using Handler = std::function<Response(const Request &)>;

class Server {
 public:
  explicit Server(ServerOptions options, Handler handler);
  ~Server();
  Server(const Server &) = delete;
  Server &operator=(const Server &) = delete;

  // 一次性实例；listen 成功但不会启动任务，port() 此时可用于同步测试驱动。
  bool listen();
  int port() const noexcept;
  // 启动 max_connections 个任务，各任务持有至多一条连接。只调用一次；
  // 在 stop 后等待所有任务完成才返回。不能与析构并发。
  bool serve();
  // 停止接受连接。已开始的请求按当前读写 deadline 收尾，空闲连接至多等待
  // idle_timeout。不允许开启下一请求；调用方的 Handler 须自行及时返回。
  void stop() noexcept;
  ServerStats stats() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
}
