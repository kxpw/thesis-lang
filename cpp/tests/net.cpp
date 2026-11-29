// ROADMAP 6.2 的运行时契约测试：阻塞 TCP（只碰回环）+ 脚本化的假网络。
//
// 这里钉的是 `runtime/net.cpp` 里十一个原语的**语义**，不是语法。语法层与
// example 的端到端在 `examples/net-http.ths`（纯函数 `http_respond` 的 24 条
// example）和本文件的 `thesis_server_serves_http`（真跑一遍 `thesis run`）里。
//
// 为什么这些要单独一个文件（不塞进 fs_stream）：
//
//   1. 真套接字有**两个端点**。`accept` 必须在一个线程里阻塞、`connect` 在另一个，
//      测试自己要管住这对线程——这跟文件那套「读一个文件」不是一种形状。
//   2. 标准③要的是「监听哪个端口、连哪些主机能列出来」。回环端口由内核挑
//      （`port == 0` + `net_local_port`），测试不碰外网、不假设固定端口。
//   3. 假网络是**输入脚本**（accept 队列 + 待读字节），它的确定性终止条件
//      （队列空了 = `Err(Closed)`）只有直接调原语才测得干净。
//
// 所有真套接字用例都在 `127.0.0.1` 上，且 `recv` 都设了 `SO_RCVTIMEO`
// （`thesis_net_set_recv_timeout_ms`，语言层没有这个入口）：对端不说话时
// 测试自己回来，不靠 ctest 的全局超时兜底。

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "../runtime/bytes.h"
#include "../runtime/capability.h"
#include "../runtime/memory.h"
#include "../runtime/net.h"
#include "thesis/toolchain.h"  // captureProcess

namespace {

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}

void checkCode(int64_t actual, int64_t expected, const char *what) {
  if (actual != expected) {
    ++failures;
    std::printf("FAIL %s（原因码 %lld，期望 %lld）\n", what,
                static_cast<long long>(actual), static_cast<long long>(expected));
  }
}

void *textBytes(const std::string &s) {
  return thesis_text_from_utf8(s.data(), static_cast<int64_t>(s.size()));
}

std::string textOf(const void *text) {
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

void *rawBytes(const std::string &s) {
  return thesis_bytes_from_raw(s.data(), static_cast<int64_t>(s.size()));
}

std::string bytesOf(const void *bytes) {
  return std::string(thesis_bytes_data(bytes), static_cast<size_t>(thesis_bytes_length(bytes)));
}

/// 原因码，和 `runtime/net.h` 的枚举顺序一致（设计稿 §3）。
enum : int64_t {
  kBindFailed = 0,
  kConnectFailed = 1,
  kResolveFailed = 2,
  kAcceptFailed = 3,
  kSendFailed = 4,
  kRecvFailed = 5,
  kClosed = 6,
  kInvalidHandle = 7,
  kSuccess = -1,
};

const char *const kRequest = "GET / HTTP/1.1\r\nHost: loopback\r\n\r\n";
// 与 `examples/net-http.ths` 的 `http_respond("GET / …")` **逐字节**相同：
// 一致性用例的期望值只有一份，写在两处是为了让两侧独立编译时都对得上。
const char *const kResponse =
    "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 18\r\n"
    "Connection: close\r\n\r\nhello from thesis\n";

/// 内核挑一个空闲的回环监听句柄，读出端口，然后关掉。
///
/// 返回 0 表示拿不到。`thesis_server_serves_http` 要把端口交给一个**别**的程序，
/// 所以不能直接把自己的监听句柄传下去——只能「探一下、放掉、再让它去绑」。
/// 窗口是「放掉之后、它 bind 之前」，同期没有别人用这个端口，实践中稳定。
int64_t probeLoopbackPort() {
  int64_t code = kSuccess;
  void *host = textBytes("127.0.0.1");
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &code);
  thesis_release(host);
  if (listener == nullptr || code != kSuccess) return 0;
  const int64_t port = thesis_net_local_port_raw(nullptr, listener, &code);
  thesis_net_close_raw(nullptr, listener);
  return code == kSuccess ? port : 0;
}

// ---- 假网络：accept 队列、待读字节、确定性终止 ------------------------------

void fake_network_is_scripted() {
  void *net = thesis_fake_net_new();
  check(net != nullptr, "fake_net() 非 null（非 null 就是「假」的标记）");

  int64_t code = kSuccess;
  void *listener = thesis_fake_net_listener(0);
  check(thesis_net_local_port_raw(net, listener, &code) == 40000,
        "假监听在 port == 0 时固定记成 40000（可重放）");
  checkCode(code, kSuccess, "假监听的 local_port 成功");

  // 空队列 = 确定性终止条件（设计稿 §4）。
  code = kSuccess;
  check(thesis_net_accept_raw(net, listener, &code) == nullptr, "空队列的 accept 给 null");
  checkCode(code, kClosed, "空队列的 accept 报 Closed");

  void *first = textBytes("GET / HTTP/1.1\r\n\r\n");
  void *second = textBytes("GET /health HTTP/1.1\r\n\r\n");
  check(thesis_fake_net_incoming(net, first) == net, "fake_net_incoming 返回同一个句柄");
  thesis_fake_net_incoming(net, second);

  code = kSuccess;
  void *conn1 = thesis_net_accept_raw(net, listener, &code);
  check(conn1 != nullptr && code == kSuccess, "队列里有连接时 accept 成功");

  // 按 max_bytes 吐出预置字节：5 字节必须正好是 "GET /"。
  void *chunk = thesis_net_recv_raw(net, conn1, 5, &code);
  check(chunk != nullptr && bytesOf(chunk) == "GET /", "recv 按 max_bytes 切第一段");
  thesis_release(chunk);
  chunk = thesis_net_recv_raw(net, conn1, 8, &code);
  check(chunk != nullptr && bytesOf(chunk) == " HTTP/1.", "recv 接着吐第二段");
  thesis_release(chunk);
  chunk = thesis_net_recv_raw(net, conn1, 4096, &code);
  check(chunk != nullptr && bytesOf(chunk) == "1\r\n\r\n", "剩下的字节一次吐完");
  thesis_release(chunk);
  // 吐完再读是 EOF：**Ok(b"")**，不是 Err（设计稿 §2.1）。
  chunk = thesis_net_recv_raw(net, conn1, 4096, &code);
  check(chunk != nullptr && thesis_bytes_length(chunk) == 0, "读尽之后是 Ok(b\"\")");
  checkCode(code, kSuccess, "EOF 不是错误");
  thesis_release(chunk);

  // 假的没有对端：写不会失败，返回长度。
  void *payload = rawBytes("hello");
  check(thesis_net_send_raw(net, conn1, payload, &code) == 5, "假 send 返回写的字节数");
  thesis_release(payload);

  // 幂等关闭：关两次都是空操作；关掉之后的写按无效句柄拒绝。
  thesis_net_close_raw(net, conn1);
  thesis_net_close_raw(net, conn1);
  payload = rawBytes("x");
  code = kSuccess;
  check(thesis_net_send_raw(net, conn1, payload, &code) == -1, "关掉的连接不能再写");
  checkCode(code, kInvalidHandle, "关掉的连接报 InvalidHandle");
  thesis_release(payload);

  // 队列里的第二条还在：accept 拿到的是它。
  code = kSuccess;
  void *conn2 = thesis_net_accept_raw(net, listener, &code);
  check(conn2 != nullptr && code == kSuccess, "accept 按队列顺序取第二条");
  chunk = thesis_net_recv_raw(net, conn2, 4096, &code);
  check(chunk != nullptr && bytesOf(chunk) == "GET /health HTTP/1.1\r\n\r\n",
        "第二条连接带的是它自己的请求");
  thesis_release(chunk);
  thesis_net_close_raw(net, conn2);

  code = kSuccess;
  check(thesis_net_accept_raw(net, listener, &code) == nullptr, "队列空了以后 accept 给 null");
  checkCode(code, kClosed, "队列空了以后报 Closed");

  // `fake_net_connection` 不依赖 `fake_net()` 句柄；`fake_net()` 在上面那个
  // accept 里已经用掉了它的队列，这里单独造一条连接。
  void *solo = thesis_fake_net_connection(textBytes("ping"));
  chunk = thesis_net_recv_raw(net, solo, 4096, &code);
  check(chunk != nullptr && bytesOf(chunk) == "ping", "fake_net_connection 带待读字节");
  thesis_release(chunk);
  chunk = thesis_net_recv_raw(net, solo, 4096, &code);
  check(chunk != nullptr && thesis_bytes_length(chunk) == 0, "假连接读尽之后是 EOF");
  thesis_release(chunk);
  thesis_net_close_raw(net, solo);

  // 假网络上的 connect 造一个空连接：recv 立刻 EOF。
  void *host = textBytes("example.invalid");
  code = kSuccess;
  void *connected = thesis_net_connect_raw(net, host, 443, &code);
  thesis_release(host);
  check(connected != nullptr && code == kSuccess, "假网络上的 connect 总是成功");
  chunk = thesis_net_recv_raw(net, connected, 4096, &code);
  check(chunk != nullptr && thesis_bytes_length(chunk) == 0, "假 connect 的连接立刻 EOF");
  thesis_release(chunk);
  thesis_net_close_raw(net, connected);

  // 假网络上的 listen 总是成功，port 0 同样记成 40000。
  void *anyHost = textBytes("");
  code = kSuccess;
  void *fakeListener = thesis_net_listen_raw(net, anyHost, 0, &code);
  thesis_release(anyHost);
  check(fakeListener != nullptr && code == kSuccess, "假网络上的 listen 总是成功");
  check(thesis_net_local_port_raw(net, fakeListener, &code) == 40000,
        "假 listen 的端口固定 40000");
  thesis_net_close_raw(net, fakeListener);

  thesis_net_close_raw(net, listener);
  thesis_release(first);
  thesis_release(second);
  // 假的 `Net` 本身不是句柄：它没有 `net_close`，进程退出时随 arena 一起放掉。
}

// ---- 原因码：无效句柄 / 类型不符 / 参数越界 ---------------------------------

void invalid_handles_and_bad_arguments() {
  int64_t code = kSuccess;

  // null 句柄：每个原语都要拒绝，而不是解引用。
  check(thesis_net_accept_raw(nullptr, nullptr, &code) == nullptr, "accept(null) 返回 null");
  checkCode(code, kInvalidHandle, "accept(null) 报 InvalidHandle");
  void *payload = rawBytes("x");
  code = kSuccess;
  check(thesis_net_send_raw(nullptr, nullptr, payload, &code) == -1, "send(null) 失败");
  checkCode(code, kInvalidHandle, "send(null) 报 InvalidHandle");
  code = kSuccess;
  check(thesis_net_recv_raw(nullptr, nullptr, 16, &code) == nullptr, "recv(null) 返回 null");
  checkCode(code, kInvalidHandle, "recv(null) 报 InvalidHandle");
  code = kSuccess;
  check(thesis_net_local_port_raw(nullptr, nullptr, &code) == -1, "local_port(null) 失败");
  checkCode(code, kInvalidHandle, "local_port(null) 报 InvalidHandle");
  thesis_net_close_raw(nullptr, nullptr);  // 空操作，不崩

  // 句柄类型不符：监听句柄不能当连接用，反过来也一样。
  void *net = thesis_fake_net_new();
  void *listener = thesis_fake_net_listener(1234);
  code = kSuccess;
  check(thesis_net_send_raw(net, listener, payload, &code) == -1, "监听句柄不能 send");
  checkCode(code, kInvalidHandle, "监听句柄 send 报 InvalidHandle");
  code = kSuccess;
  check(thesis_net_recv_raw(net, listener, 16, &code) == nullptr, "监听句柄不能 recv");
  checkCode(code, kInvalidHandle, "监听句柄 recv 报 InvalidHandle");

  void *conn = thesis_fake_net_connection(textBytes(""));
  code = kSuccess;
  check(thesis_net_accept_raw(net, conn, &code) == nullptr, "连接句柄不能 accept");
  checkCode(code, kInvalidHandle, "连接句柄 accept 报 InvalidHandle");
  code = kSuccess;
  check(thesis_net_local_port_raw(net, conn, &code) == -1, "连接句柄没有 local_port");
  checkCode(code, kInvalidHandle, "连接句柄 local_port 报 InvalidHandle");

  // `max_bytes <= 0` 是参数错误，不是 EOF（设计稿 §2.1）。
  code = kSuccess;
  check(thesis_net_recv_raw(net, conn, 0, &code) == nullptr, "recv(0) 失败");
  checkCode(code, kRecvFailed, "recv(0) 报 RecvFailed");
  code = kSuccess;
  check(thesis_net_recv_raw(net, conn, -3, &code) == nullptr, "recv(-3) 失败");
  checkCode(code, kRecvFailed, "recv(-3) 报 RecvFailed");

  thesis_net_close_raw(net, conn);
  thesis_net_close_raw(net, listener);
  thesis_release(payload);
}

// ---- 真套接字：listen → connect → accept → recv → send → close --------------

void loopback_round_trip() {
  int64_t code = kSuccess;
  void *host = textBytes("127.0.0.1");
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &code);
  check(listener != nullptr && code == kSuccess, "真 listen(127.0.0.1, 0) 成功");
  if (listener == nullptr) {
    thesis_release(host);
    return;
  }
  const int64_t port = thesis_net_local_port_raw(nullptr, listener, &code);
  check(code == kSuccess && port > 0, "真监听的 local_port 是内核挑的正数");

  std::string received;
  int64_t clientSendCode = kSuccess;
  int64_t clientRecvCode = kSuccess;
  bool clientWroteEverything = false;
  std::thread client([&] {
    int64_t clientCode = kSuccess;
    void *conn = thesis_net_connect_raw(nullptr, host, port, &clientCode);
    if (conn == nullptr) {
      clientSendCode = clientCode;
      return;
    }
    thesis_net_set_recv_timeout_ms(conn, 10000);
    // 分两段写：服务端要读到空行才算完整，这顺带钉住「一次读到的不一定是一段」。
    const std::string request(kRequest);
    void *head = rawBytes(request.substr(0, 5));
    const int64_t headSent = thesis_net_send_raw(nullptr, conn, head, &clientCode);
    thesis_release(head);
    void *tail = rawBytes(request.substr(5));
    const int64_t tailSent = thesis_net_send_raw(nullptr, conn, tail, &clientCode);
    thesis_release(tail);
    clientWroteEverything = headSent == 5 &&
                            tailSent == static_cast<int64_t>(request.size()) - 5;
    for (;;) {
      void *chunk = thesis_net_recv_raw(nullptr, conn, 4096, &clientCode);
      if (chunk == nullptr) {
        clientRecvCode = clientCode;
        break;
      }
      if (thesis_bytes_length(chunk) == 0) {  // EOF：服务端关连接了
        thesis_release(chunk);
        break;
      }
      received += bytesOf(chunk);
      thesis_release(chunk);
    }
    thesis_net_close_raw(nullptr, conn);
  });

  void *conn = thesis_net_accept_raw(nullptr, listener, &code);
  check(conn != nullptr && code == kSuccess, "accept 拿到客户端的连接");
  if (conn != nullptr) {
    thesis_net_set_recv_timeout_ms(conn, 10000);
    std::string request;
    while (request.find("\r\n\r\n") == std::string::npos) {
      void *chunk = thesis_net_recv_raw(nullptr, conn, 4096, &code);
      if (chunk == nullptr || thesis_bytes_length(chunk) == 0) {
        if (chunk != nullptr) thesis_release(chunk);
        break;
      }
      request += bytesOf(chunk);
      thesis_release(chunk);
    }
    check(request == kRequest, "服务端把两段写读成一个完整请求");

    void *response = rawBytes(kResponse);
    const int64_t sent = thesis_net_send_raw(nullptr, conn, response, &code);
    thesis_release(response);
    check(sent == static_cast<int64_t>(std::string(kResponse).size()),
          "send 返回整段响应的字节数");

    // 幂等关闭：第二下是空操作，随后再用这个句柄按无效句柄拒绝。
    thesis_net_close_raw(nullptr, conn);
    thesis_net_close_raw(nullptr, conn);
    void *after = rawBytes("x");
    int64_t closedCode = kSuccess;
    check(thesis_net_send_raw(nullptr, conn, after, &closedCode) == -1,
          "关掉的真连接不能再写");
    checkCode(closedCode, kInvalidHandle, "关掉的真连接报 InvalidHandle");
    thesis_release(after);
  }

  client.join();
  check(clientWroteEverything, "客户端两段写都写完");
  checkCode(clientRecvCode, kSuccess, "客户端读响应没有出错");
  check(received == kResponse, "客户端逐字节收到 HTTP 响应");

  thesis_net_close_raw(nullptr, listener);
  thesis_release(host);
}

// ---- 连不上 / 解析不了：失败要分类，不能一律 BindFailed ---------------------

void failures_are_classified() {
  int64_t code = kSuccess;
  void *host = textBytes("127.0.0.1");

  // 探一个现在没人监听的端口：探完立刻放掉，紧接着连它。
  const int64_t deadPort = probeLoopbackPort();
  check(deadPort > 0, "探到一个临时端口");
  if (deadPort > 0) {
    // 「关掉监听」到「真的连不上」之间有一段**内核**窗口：监听 socket 的回收
    // 不是同步的（WSL2 内核 6.18 实测：立刻连会握手成功、随后被 RST，约 50 ms
    // 之后才是 RST）。那是内核时序，不是运行期语义 —— Windows 上第一次就拒。
    // 所以允许重试：连上了就放掉、等 10 ms 再连，直到被拒。被拒之后仍然用
    // 同一个 connect 的失败结果来断言原因码，分类语义和原来一模一样。
    bool refused = false;
    for (int attempt = 0; attempt < 200 && !refused; ++attempt) {
      code = kSuccess;
      void *conn = thesis_net_connect_raw(nullptr, host, deadPort, &code);
      if (conn == nullptr) {
        refused = true;
        break;
      }
      thesis_net_close_raw(nullptr, conn);
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(refused, "连一个没人监听的端口失败");
    checkCode(code, kConnectFailed, "连不上报 ConnectFailed");
  }

  // 解析不了的主机名：.invalid 是保留后缀，离线也解析不出来。
  void *missing = textBytes("no-such-host.invalid");
  code = kSuccess;
  void *conn = thesis_net_connect_raw(nullptr, missing, 80, &code);
  check(conn == nullptr, "连一个不存在的主机失败");
  checkCode(code, kResolveFailed, "解析不了报 ResolveFailed");
  code = kSuccess;
  void *listener = thesis_net_listen_raw(nullptr, missing, 0, &code);
  check(listener == nullptr, "监听一个不存在的主机失败");
  checkCode(code, kResolveFailed, "监听时解析不了也报 ResolveFailed");
  thesis_release(missing);

  // 端口 0 之外的越界端口：不能崩，也不能被截成 4464 之后「连上了」。
  // 具体报哪个码是平台细节：Windows 的 getaddrinfo 接受数字 service 再让
  // connect 失败（ConnectFailed），glibc 在解析层就拒（ResolveFailed）。
  code = kSuccess;
  conn = thesis_net_connect_raw(nullptr, host, 70000, &code);
  check(conn == nullptr, "端口 70000 连不上");
  check(code == kResolveFailed || code == kConnectFailed,
        "越界端口报解析失败或连接失败（不静默连到别的端口）");

  thesis_release(host);
}

// ---- 真套接字（thesis 程序）：跑 examples/net-http.ths 的 --once 路径 -------

int64_t connectWithRetry(int64_t port, int attempts, int delayMs) {
  void *host = textBytes("127.0.0.1");
  for (int i = 0; i < attempts; ++i) {
    int64_t code = kSuccess;
    void *conn = thesis_net_connect_raw(nullptr, host, port, &code);
    if (conn != nullptr) {
      thesis_release(host);
      return reinterpret_cast<int64_t>(conn);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
  }
  thesis_release(host);
  return 0;
}

/// 一次连接尝试的**上界**：连接 + 写请求 + 读到 EOF，全在这个截止时间内。
/// 没有它，一个「连上了却不在目标 accept 队列里」的套接字会让 recv 等到
/// ctest 的全局超时才收场 —— 失败信息就只剩 `Timeout` 一行，看不出原因。
/// `connectWithRetry` 足够快时这里不会用满：正常路径 0.1 s 内读完。
bool exchangeWithin(const void *connRaw, int64_t timeoutMs, std::string &response) {
  void *conn = const_cast<void *>(connRaw);
  thesis_net_set_recv_timeout_ms(conn, timeoutMs);
  void *request = rawBytes(kRequest);
  int64_t code = kSuccess;
  const int64_t sent = thesis_net_send_raw(nullptr, conn, request, &code);
  thesis_release(request);
  if (sent != static_cast<int64_t>(std::string(kRequest).size())) return false;
  for (;;) {
    void *chunk = thesis_net_recv_raw(nullptr, conn, 4096, &code);
    if (chunk == nullptr) return false;
    if (thesis_bytes_length(chunk) == 0) {
      thesis_release(chunk);
      return true;
    }
    response += bytesOf(chunk);
    thesis_release(chunk);
    if (response.size() > 1 << 20) return false;
  }
}

void thesis_server_serves_http(const std::string &thesisExe) {
  const int64_t port = probeLoopbackPort();
  check(port > 0, "为 thesis 服务端探到一个回环端口");
  if (port == 0) return;

  const std::filesystem::path example =
      std::filesystem::absolute("../examples/net-http.ths");
  check(std::filesystem::exists(example), "examples/net-http.ths 在工作目录的上一级");

  // `thesis run` 的 stdout 被宿主抓走、程序退出后才交回来（host.cpp），
  // 所以这里**不**从输出里读端口：端口由测试先探好、当参数传进去。
  // 输出里的 `listening …` 行仍然要断言——它是标准③「端口可见」的证据。
  std::vector<std::string> args{"run", example.string(), std::to_string(port), "--once"};
  thesis::ProcResult server;
  std::thread worker([&] { server = thesis::captureProcess(thesisExe, args); });

  // 端口是「先探后放」再交给子进程去绑的，中间有一段谁都没监听的窗口。
  // 在这段窗口里 connect 会失败（重试），但也可能连上**随后**被子进程绑定的
  // 那个端口而子进程这时还在 JIT 编译 —— 于是这条连接永远进不了它的 accept
  // 队列，子进程卡在 accept、测试卡在 recv，最后只剩 ctest 的 `Timeout` 一行。
  // 所以每次尝试都带上界：子进程一旦真的在 listen，下一次 connect 一定进队列。
  std::string response;
  bool served = false;
  for (int attempt = 0; attempt < 60 && !served; ++attempt) {
    const int64_t handle = connectWithRetry(port, 1, 0);
    if (handle == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      continue;
    }
    void *conn = reinterpret_cast<void *>(handle);
    response.clear();
    served = exchangeWithin(conn, 3000, response) && response == kResponse;
    thesis_net_close_raw(nullptr, conn);
  }
  check(served, "thesis 服务端的响应与 example 的期望逐字节相同");
  if (!served) std::printf("  实际收到 %zu 字节：%s\n", response.size(), response.c_str());

  worker.join();
  check(server.code == 0, "thesis run 正常退出");
  if (server.code != 0)
    std::printf("  退出码 %lld\n%s\n", static_cast<long long>(server.code),
                server.stderrText.c_str());
  const std::string wanted = "listening 127.0.0.1:" + std::to_string(port);
  check(server.stdoutText.find(wanted) != std::string::npos,
        "程序把实际监听的地址与端口打印出来了");
  check(server.stdoutText.find("served ") != std::string::npos, "程序报告它服务了一条连接");
}

}  // namespace

int main(int argc, char **argv) {
  fake_network_is_scripted();
  invalid_handles_and_bad_arguments();
  failures_are_classified();
  loopback_round_trip();
  if (argc > 1) {
    thesis_server_serves_http(argv[1]);
  } else {
    std::printf("（没有给 thesis 路径：跳过真程序用例，ctest 的 net_http 会带上它）\n");
  }
  thesis_drain();
  if (failures == 0) {
    std::printf("6.2 网络：运行时契约通过\n");
    return 0;
  }
  std::printf("%d 处失败\n", failures);
  return 1;
}
