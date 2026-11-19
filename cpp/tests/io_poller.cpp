// 6.3 B 期：I/O 轮询的运行时契约（`runtime/poller.cpp` + `runtime/net.cpp` 的接入）。
//
// 四组，全部只碰 `127.0.0.1`：
//
//   1. `--suite=roundtrip`：N 个任务各自连回环回声服务器、发 `PING`、收 4 字节。
//      同一条用例既跑 `THESIS_IO=poll`（非阻塞 + 挂起）也跑 `THESIS_IO=block`
//      （6.2 的纯阻塞回退），**规模相同**，结果必须一致 —— 这是「换轮询器
//      不改语义」的证据。
//   2. `--suite=park`：**单个 worker** 上证明「一个任务等在 recv 上时，worker
//      还能跑别的任务」。没有挂起的话，唯一的 worker 被 recv 占死，第二个任务
//      永远跑不到，用例会超时。
//   3. `--suite=edge`：超时（对端不说话）、对已关闭句柄的读写、幂等关闭。
//   4. `--suite=idle`：N 条空闲连接的常驻内存增量（每连接字节数），只记录。
//
// 数字不设门槛：CI 机器的核数、负载、页面缓存都不可控。实测值记在
// specs/verifications/PHASE-6.3-io.md，回归靠「明显变差时会有人看见」。
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "../runtime/bytes.h"
#include "../runtime/memory.h"
#include "../runtime/net.h"
#include "../runtime/poller.h"
#include "../runtime/sched.h"
#include "../runtime/task.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace {

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

void *textBytes(const std::string &text) {
  return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
}

void *rawBytes(const std::string &bytes) {
  return thesis_bytes_from_raw(bytes.data(), static_cast<int64_t>(bytes.size()));
}

std::string bytesOf(const void *bytes) {
  return std::string(thesis_bytes_data(bytes), static_cast<size_t>(thesis_bytes_length(bytes)));
}

int64_t nowMicros() {
  using namespace std::chrono;
  return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

int64_t privateBytes() {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS counters{};
  if (::GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters)) == 0) return -1;
  return static_cast<int64_t>(counters.PagefileUsage);
#else
  return -1;
#endif
}

double percentile(std::vector<int64_t> values, double q) {
  if (values.empty()) return 0;
  std::sort(values.begin(), values.end());
  const size_t index = static_cast<size_t>(q * static_cast<double>(values.size() - 1));
  return static_cast<double>(values[index]);
}

/// 起一个回环监听，返回句柄；失败时返回 null 并把原因打出来。
void *listenLoopback(int64_t *port) {
  int64_t code = 0;
  void *host = textBytes("127.0.0.1");
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &code);
  thesis_release(host);
  if (listener == nullptr) {
    std::fprintf(stderr, "listen 失败（原因码 %lld）\n", static_cast<long long>(code));
    return nullptr;
  }
  *port = thesis_net_local_port_raw(nullptr, listener, &code);
  return listener;
}

// ============================================================ ① 往返（A/B 同规模）

struct RoundTripResult { int64_t micros; bool ok; };

std::string recvExact(void *conn, size_t count) {
  std::string data;
  while (data.size() < count) {
    int64_t code = 0;
    void *chunk = thesis_net_recv_raw(nullptr, conn, count - data.size(), &code);
    if (chunk == nullptr) break;
    const auto part = bytesOf(chunk);
    thesis_release(chunk);
    if (part.empty()) break;
    data += part;
  }
  return data;
}

bool sendText(void *conn, const std::string &data) {
  int64_t code = 0;
  void *bytes = rawBytes(data);
  const int64_t sent = thesis_net_send_raw(nullptr, conn, bytes, &code);
  thesis_release(bytes);
  return sent == static_cast<int64_t>(data.size());
}

void *connectLoopback(int64_t port) {
  int64_t code = 0;
  void *host = textBytes("127.0.0.1");
  void *conn = thesis_net_connect_raw(nullptr, host, port, &code);
  thesis_release(host);
  return conn;
}

void roundTripEntry(void *context, void *result) {
  const int64_t started = nowMicros();
  void *conn = connectLoopback(*static_cast<int64_t *>(context));
  bool ok = false;
  if (conn != nullptr) {
    thesis_net_set_recv_timeout_ms(conn, 5000);
    ok = sendText(conn, "PING") && recvExact(conn, 4) == "PING";
    thesis_net_close_raw(nullptr, conn);
  }
  *static_cast<RoundTripResult *>(result) = {nowMicros() - started, ok};
}

void echoServer(void *listener, int64_t count) {
  for (int64_t i = 0; i < count; ++i) {
    int64_t code = 0;
    void *conn = thesis_net_accept_raw(nullptr, listener, &code);
    if (conn == nullptr) return;
    thesis_net_set_recv_timeout_ms(conn, 5000);
    const auto request = recvExact(conn, 4);
    if (request.size() == 4) sendText(conn, request);
    thesis_net_close_raw(nullptr, conn);
  }
}

void roundTripSuite(int64_t tasks) {
  int64_t port = 0;
  void *listener = listenLoopback(&port);
  check(listener != nullptr, "回环监听起得来");
  if (listener == nullptr) return;
  check(port > 0, "端口读得出来");

  std::thread server([&] { echoServer(listener, tasks); });

  std::vector<void *> handles;
  handles.reserve(static_cast<size_t>(tasks));
  const int64_t started = nowMicros();
  for (int64_t i = 0; i < tasks; ++i) {
    // 上下文归运行期 free；每次请求一份自己的拷贝，不共享端口之外的东西。
    auto *arg = static_cast<int64_t *>(thesis_task_context_new(sizeof(int64_t)));
    *arg = port;
    handles.push_back(thesis_spawn(roundTripEntry, arg, sizeof(RoundTripResult), nullptr));
  }
  int64_t okCount = 0;
  std::vector<int64_t> latencies;
  for (void *handle : handles) {
    const auto &result = *static_cast<RoundTripResult *>(thesis_join(handle));
    if (result.ok) { ++okCount; latencies.push_back(result.micros); }
    thesis_task_destroy(handle);
  }
  const int64_t elapsedMs = (nowMicros() - started) / 1000;
  server.join();
  thesis_net_close_raw(nullptr, listener);
  thesis_drain();

  check(okCount == tasks, "每个任务都拿到原样的回声");
  if (tasks > 0) {
    std::printf("  往返 %lld 条：成功 %lld 条，总耗时 %lld ms（%.2f ms/条）\n",
                static_cast<long long>(tasks), static_cast<long long>(okCount),
                static_cast<long long>(elapsedMs),
                static_cast<double>(elapsedMs) / static_cast<double>(tasks));
  }
  std::printf("  成功请求：p50=%.0f us, p99=%.0f us\n", percentile(latencies, 0.50), percentile(latencies, 0.99));
  check(thesis_live_tasks() == 0, "往返结束后 live_tasks 归零");
}

// ============================================================ ② 单 worker 挂起证明

struct Pair {
  void *client = nullptr;
  void *server = nullptr;
  Pair() {
    int64_t port = 0, code = 0;
    void *listener = listenLoopback(&port);
    if (!listener) return;
    client = connectLoopback(port);
    if (client) server = thesis_net_accept_raw(nullptr, listener, &code);
    thesis_net_close_raw(nullptr, listener);
  }
  ~Pair() {
    thesis_net_close_raw(nullptr, client);
    thesis_net_close_raw(nullptr, server);
  }
  bool ready() const { return client && server; }
};

struct ReadResult { int64_t code; bool gotPing; };

void *spawnOn(void *socket, ThesisTaskEntry entry, size_t resultSize) {
  auto *ctx = static_cast<void **>(thesis_task_context_new(sizeof(void *)));
  *ctx = socket;
  return thesis_spawn(entry, ctx, resultSize, nullptr);
}

void receive(void *context, void *result) {
  auto &out = *static_cast<ReadResult *>(result);
  void *conn = *static_cast<void **>(context);
  void *bytes = thesis_net_recv_raw(nullptr, conn, 4, &out.code);
  if (bytes) {
    std::string message = bytesOf(bytes);
    thesis_release(bytes);
    if (!message.empty() && message.size() < 4) message += recvExact(conn, 4 - message.size());
    out.gotPing = message == "PING";
  }
}

bool waitForRegistration() {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (thesis_io_waiters() == 0 && std::chrono::steady_clock::now() < until)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  return thesis_io_waiters() != 0;
}

void parkSuite() {
  Pair pair;
  check(pair.ready(), "挂起用例建立回环连接");
  if (!pair.ready()) return;
  thesis_net_set_recv_timeout_ms(pair.client, 5000);
  ThesisSchedStats before{};
  thesis_sched_stats(&before);
  void *reader = spawnOn(pair.client, receive, sizeof(ReadResult));
  // 先等 A 登记，再提交 B；B 不做忙等，且只有 B 会写入响应。
  check(waitForRegistration(), "接收任务已登记等待");
  void *writer = spawnOn(pair.server, [](void *ctx, void *result) {
    *static_cast<bool *>(result) = sendText(*static_cast<void **>(ctx), "PING");
  }, sizeof(bool));
  check(*static_cast<bool *>(thesis_join(writer)), "同一个 worker 运行写任务");
  check(static_cast<ReadResult *>(thesis_join(reader))->gotPing, "等待任务收到响应");
  thesis_task_destroy(writer);
  thesis_task_destroy(reader);
  ThesisSchedStats after{};
  thesis_sched_stats(&after);
  check(after.workers == 1 && after.parks > before.parks, "单 worker 上确实发生挂起");
  std::printf("  workers=%lld, parks=%lld\n", static_cast<long long>(after.workers),
              static_cast<long long>(after.parks - before.parks));
}

void edgeSuite() {
  Pair pair;
  check(pair.ready(), "边界用例建立回环连接");
  if (!pair.ready()) return;
  thesis_net_set_recv_timeout_ms(pair.client, 150);
  const int64_t started = nowMicros();
  void *reader = spawnOn(pair.client, receive, sizeof(ReadResult));
  ReadResult result = *static_cast<ReadResult *>(thesis_join(reader));
  const int64_t ms = (nowMicros() - started) / 1000;
  thesis_task_destroy(reader);
  check(result.code == 5 && ms >= 100 && ms < 3000, "静默对端触发接收超时");
  std::printf("  recv timeout=%lld ms\n", static_cast<long long>(ms));

  thesis_net_set_recv_timeout_ms(pair.client, 5000);
  reader = spawnOn(pair.client, receive, sizeof(ReadResult));
  check(waitForRegistration(), "关闭前接收已登记");
  thesis_net_close_raw(nullptr, pair.client);
  thesis_net_close_raw(nullptr, pair.client);
  result = *static_cast<ReadResult *>(thesis_join(reader));
  thesis_task_destroy(reader);
  check(result.code == 7, "关闭唤醒挂起接收并返回 InvalidHandle");
  check(!sendText(pair.client, "x"), "关闭后不能发送");
}

// ============================================================ ④ 空闲连接内存

void idleSuite(int64_t connections) {
  std::vector<void *> sockets;
  sockets.reserve(static_cast<size_t>(connections) * 2);
  int64_t port = 0;
  void *listener = listenLoopback(&port);
  check(listener != nullptr, "空闲连接监听建立");
  if (!listener) return;
  const int64_t before = privateBytes();
  for (int64_t i = 0; i < connections; ++i) {
    void *client = connectLoopback(port);
    if (!client) break;
    int64_t code = 0;
    void *server = thesis_net_accept_raw(nullptr, listener, &code);
    if (!server) { thesis_net_close_raw(nullptr, client); break; }
    sockets.push_back(client);
    sockets.push_back(server);
  }
  const int64_t after = privateBytes();
  const auto made = sockets.size() / 2;
  std::printf("  空闲回环连接 %zu 条（两端均在本进程），进程提交量 %lld → %lld B\n",
              made, static_cast<long long>(before), static_cast<long long>(after));
  check(made == static_cast<size_t>(connections), "空闲连接全部建立");
  for (void *socket : sockets) thesis_net_close_raw(nullptr, socket);
  thesis_net_close_raw(nullptr, listener);
}

}  // namespace

int main(int argc, char **argv) {
  const char *suite = "roundtrip";
  int64_t count = 0;
  bool block = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--block") == 0) block = true;
    else if (std::strcmp(argv[i], "--suite") == 0 && i + 1 < argc) suite = argv[++i];
    else if (std::strcmp(argv[i], "--count") == 0 && i + 1 < argc) count = std::atoll(argv[++i]);
  }

  // 这两个开关在进程内只读一次，必须在第一次 spawn / net_* 之前设好。
  _putenv_s("THESIS_IO", block ? "block" : "poll");
  _putenv_s("THESIS_SCHED", "mn");
  // `park` 套件要单 worker；其它套件用 4 个，等于一次小的并发压测。
  const bool single = std::strcmp(suite, "park") == 0;
  _putenv_s("THESIS_WORKERS", single ? "1" : "4");

  std::printf("io_poller: suite=%s io=%s workers=%s\n", suite, block ? "block" : "poll",
              single ? "1" : "4");

  if (std::strcmp(suite, "roundtrip") == 0) {
    roundTripSuite(count > 0 ? count : 300);
  } else if (std::strcmp(suite, "park") == 0) {
    if (block) {
      std::printf("  （阻塞回退没有挂起，跳过 park 证明）\n");
    } else {
      parkSuite();
    }
  } else if (std::strcmp(suite, "edge") == 0) {
    edgeSuite();
  } else if (std::strcmp(suite, "idle") == 0) {
    idleSuite(count > 0 ? count : 2000);
  } else {
    std::fprintf(stderr, "未知 suite：%s\n", suite);
    return 2;
  }

  check(thesis_live_tasks() == 0 && thesis_io_waiters() == 0, "无遗留任务或等待者");
  if (block) check(thesis_io_poller_started() == 0, "阻塞回退不启动轮询器");
  thesis_io_poller_shutdown();

  if (failures != 0) {
    std::fprintf(stderr, "io_poller: %d 项失败\n", failures);
    return 1;
  }
  std::printf("io_poller: 全部通过\n");
  return 0;
}