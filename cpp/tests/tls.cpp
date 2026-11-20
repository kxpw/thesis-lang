// ROADMAP 6.2 的 TLS 客户端契约测试：`runtime/tls.cpp` 的五个入口。
//
// 这里钉的是**四件**事：
//
// 1. **失败要分类、要确定**：对着一个明文 HTTP 端口握手必须失败，并且报
//    `HandshakeFailed`，不是 `CertificateInvalid`、也不是「连上了但读到垃圾」。
// 2. **握手要真做得完**：有外网时连 `example.com:443`，`verify=1`，手工发一条
//    `GET / HTTP/1.1`，断言收到 `HTTP/1.1 200`。这条是「TLS 真的通了」唯一的证据。
// 3. **句柄与参数的边界**：null 句柄、关掉的句柄、`max_bytes <= 0`、幂等关闭。
// 4. **离线不是红灯**：`THESIS_TLS_ONLINE=0` 或 TCP 连不上时打印 SKIP 并返回 0。
//
// 为什么跳过判据用「先探一次裸 TCP」而不是「TLS 失败就算跳过」：后者会把
// 「TLS 实现坏了」也当成「没外网」，红灯永远亮不起来。TCP 通、TLS 不通 =
// 真的失败；TCP 都不通 = 环境问题。
//
// 全程不依赖 openssl / python 包 / 外部证书文件：明文端口由本进程用
// `net_listen` 起在 `127.0.0.1` 上，证书来自系统根存储。

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "../runtime/bytes.h"
#include "../runtime/memory.h"
#include "../runtime/net.h"
#include "../runtime/tls.h"

namespace {

int failures = 0;
int skips = 0;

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

void skip(const char *why) {
  ++skips;
  std::printf("SKIP %s\n", why);
}

void *textOf(const std::string &s) {
  return thesis_text_from_utf8(s.data(), static_cast<int64_t>(s.size()));
}

std::string textValue(const void *text) {
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

std::string bytesValue(const void *bytes) {
  return std::string(thesis_bytes_data(bytes), static_cast<size_t>(thesis_bytes_length(bytes)));
}

/// 原因码，和 `runtime/tls.h` 的枚举顺序一致（设计稿 §3）。
enum : int64_t {
  kHandshakeFailed = 0,
  kCertificateInvalid = 1,
  kSendFailed = 2,
  kRecvFailed = 3,
  kClosed = 4,
  kUnsupported = 5,
  kOutOfMemory = 6,
  kSuccess = -1,
};

/// 一个回环端口上「说完就关」的明文 HTTP 服务端。
///
/// 用一个真的套接字而不是 mock：TLS 握手面对的就是**对端字节**，而这一条要
/// 钉的正是「对端不是 TLS」时的分类。假东西测不到这件事。
struct PlainHttpServer {
  int64_t port = 0;
  std::thread worker;

  ~PlainHttpServer() {
    if (worker.joinable()) worker.join();
  }

  /// 起监听；失败返回 false（这个平台上没有真套接字）。
  bool start() {
    int64_t code = kSuccess;
    void *host = textOf("127.0.0.1");
    void *listener = thesis_net_listen_raw(nullptr, host, 0, &code);
    thesis_release(host);
    if (listener == nullptr || code != kSuccess) return false;
    port = thesis_net_local_port_raw(nullptr, listener, &code);
    if (code != kSuccess || port <= 0) {
      thesis_net_close_raw(nullptr, listener);
      return false;
    }
    worker = std::thread([listener] {
      int64_t acceptCode = kSuccess;
      void *conn = thesis_net_accept_raw(nullptr, listener, &acceptCode);
      if (conn != nullptr) {
        thesis_net_set_recv_timeout_ms(conn, 5000);
        // 先把客户端发来的 ClientHello 读掉一半，再回一段**明文** ——
        // SChannel 会把它当非法记录，正是这条用例要的形状。
        void *incoming = thesis_net_recv_raw(nullptr, conn, 64, &acceptCode);
        if (incoming != nullptr) thesis_release(incoming);
        const std::string body = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n";
        void *payload = thesis_bytes_from_raw(body.data(), static_cast<int64_t>(body.size()));
        thesis_net_send_raw(nullptr, conn, payload, &acceptCode);
        thesis_release(payload);
        thesis_net_close_raw(nullptr, conn);
      }
      thesis_net_close_raw(nullptr, listener);
    });
    return true;
  }
};

// ---- ① 句柄与参数的边界（不需要网络）------------------------------------

void invalid_handles_and_bad_arguments() {
  int64_t code = kSuccess;

  // null 句柄：每个入口都要拒绝，而不是解引用或崩。
  void *payload = thesis_bytes_from_raw("x", 1);
  code = kSuccess;
  check(thesis_tls_send(nullptr, payload, 1, &code) == -1, "send(null) 失败");
  checkCode(code, kClosed, "send(null) 报 Closed");
  code = kSuccess;
  check(thesis_tls_recv(nullptr, 16, &code) == nullptr, "recv(null) 返回 null");
  checkCode(code, kClosed, "recv(null) 报 Closed");
  check(thesis_tls_peer_subject(nullptr) == nullptr, "peer_subject(null) 返回 null");
  thesis_tls_close(nullptr);  // 空操作，不崩
  thesis_release(payload);

  // 主机名/端口越界：连不起来就是握手失败，不是崩溃。
  void *emptyHost = textOf("");
  code = kSuccess;
  check(thesis_tls_connect(emptyHost, 443, 1, &code) == nullptr, "空主机名连不上");
  checkCode(code, kHandshakeFailed, "空主机名报 HandshakeFailed");
  thesis_release(emptyHost);

  void *host = textOf("127.0.0.1");
  code = kSuccess;
  check(thesis_tls_connect(host, 0, 1, &code) == nullptr, "端口 0 连不上");
  checkCode(code, kHandshakeFailed, "端口 0 报 HandshakeFailed");
  code = kSuccess;
  check(thesis_tls_connect(host, 70000, 1, &code) == nullptr, "端口 70000 连不上");
  checkCode(code, kHandshakeFailed, "越界端口报 HandshakeFailed");
  thesis_release(host);
}

// ---- ② 明文对端：一定是 HandshakeFailed ---------------------------------

void plaintext_peer_is_not_a_tls_peer() {
  PlainHttpServer server;
  if (!server.start()) {
    skip("本平台没有真监听：跳过「明文对端」用例");
    return;
  }
  void *host = textOf("127.0.0.1");

  // verify=0：跳过证书校验也救不了「对端根本不是 TLS」。这条是「跳过校验不等于
  // 跳过握手」的证明 —— 设计稿 §2.3 里 `verify=0` 只关掉链校验，别的照做。
  int64_t code = kSuccess;
  void *conn = thesis_tls_connect(host, server.port, 0, &code);
  check(conn == nullptr, "对着明文端口握手失败（verify=0）");
  checkCode(code, kHandshakeFailed, "明文对端报 HandshakeFailed 而不是证书错误");
  if (conn != nullptr) thesis_tls_close(conn);

  thesis_release(host);
  if (server.worker.joinable()) server.worker.join();
}

// ---- ③ 外网：真握手 + 真 HTTP 往返 --------------------------------------

/// 「裸 TCP 能连上吗」。跳过判据（见文件头）。
bool tcpReachable(const std::string &hostText, int64_t port) {
  void *host = textOf(hostText);
  int64_t code = kSuccess;
  void *conn = thesis_net_connect_raw(nullptr, host, port, &code);
  thesis_release(host);
  if (conn == nullptr) return false;
  thesis_net_close_raw(nullptr, conn);
  return true;
}

bool onlineDisabled() {
  const char *value = std::getenv("THESIS_TLS_ONLINE");
  return value != nullptr && std::string(value) == "0";
}

void example_com_handshake() {
  if (onlineDisabled()) {
    skip("THESIS_TLS_ONLINE=0：跳过外网用例");
    return;
  }
  const std::string hostText = "example.com";
  if (!tcpReachable(hostText, 443)) {
    skip("TCP 连不上 example.com:443：跳过外网用例");
    return;
  }

  void *host = textOf(hostText);
  int64_t code = kSuccess;
  void *conn = thesis_tls_connect(host, 443, 1, &code);
  thesis_release(host);
  checkCode(code, kSuccess, "example.com:443 完成握手（verify=1）");
  if (conn == nullptr) {
    std::printf("  （握手没成，后面的断言跳过）\n");
    return;
  }

  // 系统根证书链 + 主机名校验都过了，subject 一定拿得到。
  const void *subject = thesis_tls_peer_subject(conn);
  check(subject != nullptr, "verify=1 拿到对端证书 subject");
  if (subject != nullptr) {
    const std::string text = textValue(subject);
    std::printf("  对端证书 subject：%s\n", text.c_str());
    check(!text.empty(), "subject 不是空串");
    thesis_release(const_cast<void *>(subject));
  }

  const std::string request = "GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
  code = kSuccess;
  // 参数边界要在**活着的**连接上验一次（null 那条在 invalid_handles 里）。
  check(thesis_tls_recv(conn, 0, &code) == nullptr, "recv(0) 失败");
  checkCode(code, kRecvFailed, "recv(0) 报 RecvFailed 而不是 EOF");
  code = kSuccess;
  const int64_t sent =
      thesis_tls_send(conn, request.data(), static_cast<int64_t>(request.size()), &code);
  check(sent == static_cast<int64_t>(request.size()), "TLS 写完整个请求");
  checkCode(code, kSuccess, "send 成功后原因码是 -1");

  // 读到 EOF。`Connection: close` 让服务端自己发 close_notify。
  thesis_tls_set_recv_timeout_ms(conn, 30000);
  std::string response;
  bool recvFailed = false;
  for (int round = 0; round < 512; ++round) {
    code = kSuccess;
    void *chunk = thesis_tls_recv(conn, 16384, &code);
    if (chunk == nullptr) {
      // 读到一半出错：这是真失败，不是 EOF（EOF 是「长度 0」）。
      recvFailed = true;
      std::printf("  recv 返回 null，原因码 %lld\n", static_cast<long long>(code));
      break;
    }
    const int64_t length = thesis_bytes_length(chunk);
    if (length == 0) {  // EOF：close_notify 或对端关连接
      thesis_release(chunk);
      break;
    }
    response += bytesValue(chunk);
    thesis_release(chunk);
  }
  check(!recvFailed, "读完响应没有出错");

  const std::string firstLine = response.substr(0, response.find("\r\n"));
  std::printf("  响应首行：%s\n", firstLine.c_str());
  check(response.compare(0, 12, "HTTP/1.1 200") == 0, "收到的响应以 HTTP/1.1 200 开头");

  // 幂等关闭：第二下是空操作。
  thesis_tls_close(conn);
  thesis_tls_close(conn);
  code = kSuccess;
  const std::string again = "x";
  check(thesis_tls_send(conn, again.data(), 1, &code) == -1, "关掉的连接不能再写");
  checkCode(code, kClosed, "关掉的连接报 Closed");
  code = kSuccess;
  check(thesis_tls_recv(conn, 16, &code) == nullptr, "关掉的连接不能再读");
  checkCode(code, kClosed, "关掉的连接读也报 Closed");
  check(thesis_tls_peer_subject(conn) == nullptr, "关掉的连接没有 subject");
}

// ---- ④ 证书不合策略：一定是 CertificateInvalid --------------------------
//
// 为什么要有这条：只测「能连上 example.com」证明不了校验真的在跑 ——
// `verify` 参数哪怕被忽略，example.com 也照样连得上。这里对两类**真实存在**
// 的坏证书各连一次：
//   * `self-signed.badssl.com`：自签，链到不了系统根；
//   * `wrong.host.badssl.com`：链没问题，但证书不是给这个名字签的。
// 期望都是 `CertificateInvalid`。连不上的话打印 SKIP（badssl 挂了不该是红灯）。
void bad_certificates_are_rejected() {
  if (onlineDisabled()) {
    skip("THESIS_TLS_ONLINE=0：跳过坏证书用例");
    return;
  }
  const char *const hosts[] = {"self-signed.badssl.com", "wrong.host.badssl.com"};
  for (const char *name : hosts) {
    const std::string hostText = name;
    if (!tcpReachable(hostText, 443)) {
      std::printf("SKIP TCP 连不上 %s:443：跳过该坏证书用例\n", name);
      ++skips;
      continue;
    }
    void *host = textOf(hostText);
    int64_t code = kSuccess;
    void *conn = thesis_tls_connect(host, 443, 1, &code);
    thesis_release(host);
    std::printf("  %s：%s（原因码 %lld）\n", name, conn == nullptr ? "拒绝" : "连上了",
                static_cast<long long>(code));
    check(conn == nullptr, "verify=1 拒绝坏证书对端");
    checkCode(code, kCertificateInvalid, "坏证书报 CertificateInvalid（不是 HandshakeFailed）");
    if (conn != nullptr) thesis_tls_close(conn);
  }
}

}  // namespace

int main() {
#ifndef _WIN32
  // 非 Windows：TLS 的每个入口都返回 `Unsupported`（设计稿 §1）。
  int64_t code = kSuccess;
  void *host = textOf("example.com");
  check(thesis_tls_connect(host, 443, 1, &code) == nullptr, "非 Windows 连不上");
  checkCode(code, kUnsupported, "非 Windows 报 Unsupported");
  thesis_release(host);
  std::printf("非 Windows：TLS 只有 Unsupported 边界（%d 处失败）\n", failures);
  return failures == 0 ? 0 : 1;
#else
  // 内存基线：TLS 句柄的宿主结构在进程级 arena 里（和 `net` 同一条边界），
  // 但每次 `connect // send // recv // close` 造出来的 `Text` / `Bytes` 都必须
  // 归零。这条断言钉的是「句柄之外没有泄漏」。
  thesis_drain();
  const int64_t baseline = thesis_live_objects();

  invalid_handles_and_bad_arguments();
  plaintext_peer_is_not_a_tls_peer();
  bad_certificates_are_rejected();
  example_com_handshake();
  thesis_drain();
  const int64_t after = thesis_live_objects();
  check(after == baseline, "TLS 用例没有留下未释放的堆对象");
  if (after != baseline)
    std::printf("  活对象 基线 %lld，收尾 %lld\n", static_cast<long long>(baseline),
                static_cast<long long>(after));
  if (failures == 0) {
    std::printf("6.2 TLS：运行时契约通过（跳过 %d 组）\n", skips);
    return 0;
  }
  std::printf("%d 处失败（跳过 %d 组）\n", failures, skips);
  return 1;
#endif
}
