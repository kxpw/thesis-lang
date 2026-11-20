#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "../runtime/http_server.h"
#include "../runtime/task.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace thesis::http_server;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void require(bool value, const char *why) {
  if (!value) { std::fprintf(stderr, "HTTP integration: %s\n", why); std::exit(1); }
}

struct Client {
  SOCKET socket = INVALID_SOCKET;
  std::string pending;
  explicit Client(int port) {
    socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket == INVALID_SOCKET) return;
    DWORD timeout = 6000;
    ::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
    ::setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
    BOOL noDelay = TRUE;
    ::setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&noDelay), sizeof(noDelay));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<unsigned short>(port));
    if (::connect(socket, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
      ::closesocket(socket);
      socket = INVALID_SOCKET;
    }
  }
  ~Client() { if (socket != INVALID_SOCKET) ::closesocket(socket); }
  Client(const Client &) = delete;
  Client &operator=(const Client &) = delete;
  bool send(std::string_view wire) {
    while (!wire.empty()) {
      const int n = ::send(socket, wire.data(), static_cast<int>(wire.size()), 0);
      if (n <= 0) return false;
      wire.remove_prefix(n);
    }
    return true;
  }
  bool pull() {
    char buffer[4096];
    const int n = ::recv(socket, buffer, sizeof(buffer), 0);
    if (n <= 0) return false;
    pending.append(buffer, n);
    return pending.size() < 1024 * 1024;
  }
  struct Reply { int status = 0; std::string headers, body; };
  Reply receive(bool head = false) {
    size_t end;
    while ((end = pending.find("\r\n\r\n")) == std::string::npos)
      if (!pull()) return {};
    if (end < 12 || pending.compare(0, 9, "HTTP/1.1 ") != 0) return {};
    Reply response;
    response.status = std::atoi(pending.c_str() + 9);
    response.headers = pending.substr(0, end + 4);
    pending.erase(0, end + 4);
    if (head || response.status < 200 || response.status == 204 || response.status == 304) return response;
    const auto length = response.headers.find("\r\nContent-Length: ");
    if (length == std::string::npos) return {};
    const size_t bytes = std::strtoul(response.headers.c_str() + length + 18, nullptr, 10);
    while (pending.size() < bytes) if (!pull()) return {};
    response.body = pending.substr(0, bytes);
    pending.erase(0, bytes);
    return response;
  }
  bool closed() {
    char c;
    return pending.empty() && ::recv(socket, &c, 1, 0) == 0;
  }
};

Response route(const Request &request) {
  if (request.target == "/broken") return {200, {{"X", "invalid\r\nvalue"}}, {}};
  if (request.target == "/echo") return {200, {{"Content-Type", "application/octet-stream"}}, request.body};
  return {200, {{"Content-Type", "text/plain"}}, "ok\n"};
}

class RunningServer {
 public:
  Server server;
  std::thread thread;
  bool ok = false;
  explicit RunningServer(ServerOptions options) : server(std::move(options), route) {
    require(server.listen(), "listen to real loopback");
    thread = std::thread([&] { ok = server.serve(); });
  }
  void stop() {
    server.stop();
    thread.join();
    require(ok, "stop server normally");
    require(server.stats().active == 0 && thesis_live_tasks() == 0, "no lingering connection/tasks");
  }
};

const std::string health = "GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n";

void protocolSuite() {
  ServerOptions opt;
  opt.port = 0;
  opt.max_connections = 4;
  opt.max_requests_per_connection = 3;
  opt.request_limits.max_body_bytes = 16;
  opt.idle_timeout = 350ms;
  opt.request_timeout = 350ms;
  RunningServer running(opt);
  const auto port = running.server.port();
  {
    Client c(port);
    require(c.send("POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\nExpect: 100-continue\r\n\r\n"), "send expect headers");
    require(c.receive().status == 100, "receive 100 before request body");
    const std::string body("x\0z", 3);
    const std::string pipeline = body + "HEAD /health HTTP/1.1\r\nHost: localhost\r\n\r\n" + health;
    require(c.send(pipeline), "send body and pipeline");
    auto reply = c.receive();
    require(reply.status == 200 && reply.body == body, "binary fixed body");
    reply = c.receive(true);
    require(reply.status == 200 && reply.headers.find("Content-Length: 3\r\n") != std::string::npos, "HEAD preserves length");
    reply = c.receive();
    require(reply.status == 200 && reply.body == "ok\n" &&
            reply.headers.find("Connection: close") != std::string::npos && c.closed(), "request count cap closes stream");
  }
  {
    Client c(port);
    require(c.send("POST /echo HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nAB\r\n"), "first chunk");
    require(c.send("1\r\nC\r\n0\r\nX-Sum: yes\r\n\r\n"), "last chunk and trailer");
    require(c.receive().body == "ABC", "dechunked body");
  }
  for (const auto &[wire, status] : std::vector<std::pair<std::string, int>>{
      {"POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n" + health, 400},
      {"POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 17\r\nExpect: 100-continue\r\n\r\n", 413},
      {"GET /broken HTTP/1.1\r\nHost: localhost\r\n\r\n", 500}}) {
    Client c(port);
    require(c.send(wire), "send invalid request");
    const auto reply = c.receive();
    require(reply.status == status && reply.headers.find("Connection: close") != std::string::npos && c.closed(), "invalid message closes");
  }
  {
    Client slow(port);
    require(slow.send("GET / HTTP/1.1\r\nHost: local"), "send a partial header");
    // A different connection must make progress even with only one OS worker.
    Client peer(port);
    require(peer.send(health) && peer.receive().body == "ok\n", "serve a peer while first request waits");
    require(slow.receive().status == 408 && slow.closed(), "absolute request deadline");
  }
  {
    Client idle(port);
    require(idle.send(health) && idle.receive().status == 200 && idle.closed(), "idle keep-alive deadline");
  }
  running.stop();

  // A full slot budget must not create tasks in response to more connections.
  opt.max_connections = 1;
  opt.idle_timeout = 2s;
  RunningServer bounded(opt);
  {
    Client first(bounded.server.port());
    require(first.send(health) && first.receive().status == 200, "occupy sole connection slot");
    Client queued(bounded.server.port());
    require(queued.send(health), "queue an additional request");
    WSAPOLLFD fd{queued.socket, POLLRDNORM, 0};
    require(::WSAPoll(&fd, 1, 30) == 0, "no response while the sole slot is occupied");
    require(first.send("GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n") &&
            first.receive().status == 200 && first.closed(), "explicit close frees the slot");
    require(queued.receive().status == 200 && bounded.server.stats().peak_active == 1,
            "queued connection served without exceeding the cap");
  }
  bounded.stop();
}

void loadSuite(int clients, int rounds) {
  ServerOptions opt;
  opt.port = 0;
  opt.max_connections = static_cast<unsigned>(clients);
  opt.max_requests_per_connection = static_cast<unsigned>(rounds + 1);
  opt.idle_timeout = 30000ms;
  RunningServer running(opt);
  const int port = running.server.port();
  std::vector<std::unique_ptr<Client>> connections;
  connections.reserve(clients);
  for (int i = 0; i < clients; ++i) {
    connections.emplace_back(new Client(port));
    require(connections.back()->socket != INVALID_SOCKET, "establish load-test client");
  }
  const auto until = Clock::now() + 10s;
  while (running.server.stats().active != static_cast<unsigned>(clients) && Clock::now() < until)
    std::this_thread::sleep_for(1ms);
  require(running.server.stats().active == static_cast<unsigned>(clients), "all requested HTTP connections active simultaneously");
  std::vector<int64_t> elapsed(static_cast<size_t>(clients)), samples;
  samples.reserve(static_cast<size_t>(clients) * rounds);
  double sendSeconds = 0, recvSeconds = 0;
  const auto start = Clock::now();
  for (int r = 0; r < rounds; ++r) {
    std::vector<Clock::time_point> sent;
    sent.reserve(clients);
    const auto roundStart = Clock::now();
    for (auto &client : connections) {
      sent.push_back(Clock::now());
      require(client->send(health), "send load-test request");
    }
    const auto sendEnd = Clock::now();
    sendSeconds += std::chrono::duration<double>(sendEnd - roundStart).count();
    // Observe sockets as they become readable; do not charge an early response for
    // draining all earlier socket indices serially.
    std::vector<WSAPOLLFD> poll;
    for (auto &client : connections) poll.push_back({client->socket, POLLRDNORM, 0});
    int left = clients;
    while (left != 0) {
      require(::WSAPoll(poll.data(), static_cast<ULONG>(poll.size()), 6000) > 0, "HTTP load reply readiness");
      for (int i = 0; i < clients; ++i) {
        if (poll[i].events == 0 || poll[i].revents == 0) continue;
        const auto reply = connections[i]->receive();
        require(reply.status == 200 && reply.body == "ok\n", "correct HTTP load reply");
        elapsed[i] = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - sent[i]).count();
        poll[i].events = 0;
        --left;
      }
    }
    recvSeconds += std::chrono::duration<double>(Clock::now() - sendEnd).count();
    samples.insert(samples.end(), elapsed.begin(), elapsed.end());
  }
  const auto seconds = std::chrono::duration<double>(Clock::now() - start).count();
  std::sort(samples.begin(), samples.end());
  const auto peak = running.server.stats().peak_active;
  const auto stats = running.server.stats();
  std::printf(
      "HTTP/1.1 established=%d requests=%zu peak=%llu throughput=%.0f/s p50=%lldus p99=%lldus\n",
      clients, samples.size(), static_cast<unsigned long long>(peak), samples.size() / seconds,
      static_cast<long long>(samples[(samples.size() - 1) / 2]),
      static_cast<long long>(samples[(samples.size() - 1) * 99 / 100]));
  // 端到端 p99 里混着压测端自己的串行发送/收包，所以同时给出服务端口径。
  std::printf(
      "  server-side work: samples=%llu mean=%lluus p50<=%lluus p99<=%lluus | latency(+write) "
      "mean=%lluus p50<=%lluus p99<=%lluus | client phases: send=%.0fms recv=%.0fms of %.0fms\n",
      static_cast<unsigned long long>(stats.work_samples),
      static_cast<unsigned long long>(stats.work_mean_us),
      static_cast<unsigned long long>(stats.work_p50_us),
      static_cast<unsigned long long>(stats.work_p99_us),
      static_cast<unsigned long long>(stats.latency_mean_us),
      static_cast<unsigned long long>(stats.latency_p50_us),
      static_cast<unsigned long long>(stats.latency_p99_us), sendSeconds * 1000.0,
      recvSeconds * 1000.0, seconds * 1000.0);
  connections.clear();
  running.stop();
}

// 稳态往返：10 000 条连接全开，但在飞请求数有上界（默认 64）。这样测到的是
// 「发出去 → 收到」的往返，不含「一万个请求一起灌进去以后排队」那段 ——
// batch 模式（loadSuite）测的是吞吐与突发，不是单请求延迟。
void pacedSuite(int clients, int requests) {
  ServerOptions opt;
  opt.port = 0;
  opt.max_connections = static_cast<unsigned>(clients);
  opt.max_requests_per_connection = static_cast<unsigned>(requests / clients + 8);
  opt.idle_timeout = 30000ms;
  RunningServer running(opt);
  const int port = running.server.port();
  std::vector<std::unique_ptr<Client>> connections;
  connections.reserve(clients);
  for (int i = 0; i < clients; ++i) {
    connections.emplace_back(new Client(port));
    require(connections.back()->socket != INVALID_SOCKET, "establish paced client");
  }
  const auto until = Clock::now() + 10s;
  while (running.server.stats().active != static_cast<unsigned>(clients) && Clock::now() < until)
    std::this_thread::sleep_for(1ms);
  require(running.server.stats().active == static_cast<unsigned>(clients),
          "all paced connections active simultaneously");

  constexpr int kOutstanding = 64;
  std::vector<int64_t> samples;
  samples.reserve(static_cast<size_t>(requests));
  int cursor = 0;
  const auto start = Clock::now();
  while (static_cast<int>(samples.size()) < requests) {
    const int batch = std::min(kOutstanding, requests - static_cast<int>(samples.size()));
    std::vector<int> indices;
    std::vector<Clock::time_point> sent;
    indices.reserve(static_cast<size_t>(batch));
    sent.reserve(static_cast<size_t>(batch));
    for (int i = 0; i < batch; ++i) {
      const int index = cursor % clients;
      ++cursor;
      sent.push_back(Clock::now());
      require(connections[index]->send(health), "send paced request");
      indices.push_back(index);
    }
    std::vector<WSAPOLLFD> poll;
    poll.reserve(static_cast<size_t>(batch));
    for (int i = 0; i < batch; ++i)
      poll.push_back({connections[indices[i]]->socket, POLLRDNORM, 0});
    int left = batch;
    while (left != 0) {
      require(::WSAPoll(poll.data(), static_cast<ULONG>(poll.size()), 6000) > 0,
              "paced reply readiness");
      for (int i = 0; i < batch; ++i) {
        if (poll[i].events == 0 || poll[i].revents == 0) continue;
        const auto reply = connections[indices[i]]->receive();
        require(reply.status == 200 && reply.body == "ok\n", "correct paced reply");
        samples.push_back(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - sent[i]).count());
        poll[i].events = 0;
        --left;
      }
    }
  }
  const auto seconds = std::chrono::duration<double>(Clock::now() - start).count();
  std::sort(samples.begin(), samples.end());
  const auto stats = running.server.stats();
  std::printf(
      "HTTP/1.1 paced connections=%d requests=%zu outstanding<=%d throughput=%.0f/s p50=%lldus "
      "p99=%lldus\n",
      clients, samples.size(), kOutstanding, samples.size() / seconds,
      static_cast<long long>(samples[(samples.size() - 1) / 2]),
      static_cast<long long>(samples[(samples.size() - 1) * 99 / 100]));
  std::printf("  server-side work: samples=%llu mean=%lluus p50<=%lluus p99<=%lluus\n",
              static_cast<unsigned long long>(stats.work_samples),
              static_cast<unsigned long long>(stats.work_mean_us),
              static_cast<unsigned long long>(stats.work_p50_us),
              static_cast<unsigned long long>(stats.work_p99_us));
  connections.clear();
  running.stop();
}
}

int main(int argc, char **argv) {
  WSADATA data{};
  require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Winsock init");
  if (!std::getenv("THESIS_IO")) _putenv_s("THESIS_IO", "iocp");
  _putenv_s("THESIS_SCHED", "mn");
  _putenv_s("THESIS_WORKERS", argc == 1 ? "1" : "4");
  if (argc == 1) {
    protocolSuite();
    ServerOptions bounded;
    bounded.port = 0;
    bounded.max_connections = 8;
    bounded.max_total_requests = 3;
    RunningServer running(bounded);
    Client client(running.server.port());
    for (unsigned i = 0; i < 3; ++i) {
      require(client.send(health), "bounded server request");
      require(client.receive().body == "ok\n", "limit does not discard the final response");
    }
    running.stop();
    require(running.server.stats().requests == 3 && running.server.stats().accepted == 1,
            "request limit is global and preserves keepalive");
  }
  else if (std::strcmp(argv[1], "paced") == 0) {
    const int clients = argc > 2 ? std::atoi(argv[2]) : 10000;
    const int requests = argc > 3 ? std::atoi(argv[3]) : 100000;
    if (clients < 1 || clients > 10000 || requests < 1) return 2;
    pacedSuite(clients, requests);
  } else {
    const int clients = std::atoi(argv[1]);
    const int rounds = argc == 3 ? std::atoi(argv[2]) : 4;
    if (argc > 3 || clients < 1 || clients > 10000 || rounds < 1 || rounds > 100) return 2;
    loadSuite(clients, rounds);
  }
  WSACleanup();
}
