// 6.2 HTTP 客户端的契约测试（specs/stdlib2-design.md §4、specs/net-design.md §2）。
//
// 两个 ctest 用例共用一个可执行文件（和 `net_tests` 同一套做法）：
//
//   http_runtime —— 纯解析 + 假网络路径。URL 解析、请求构造、状态行/头/
//                   Content-Length / chunked / 读到关闭 / 8 MiB 上限、以及
//                   `fake_net_response` 的命中与未命中。**不碰套接字**。
//   http_client  —— 本机回环服务器（只碰 127.0.0.1，端口由内核挑）：真跑
//                   GET（Content-Length / 404 / chunked / 读到关闭）与 POST，
//                   并断言客户端真的把 `Host` / `Content-Type` /
//                   `Content-Length` 写进了请求行。
//
// 为什么分成两条：解析是纯函数，坏在一个字节上就能一眼看出；真套接字那条
// 一旦红，问题可能在连接、超时或端口上。两条各有自己的 ctest 超时。
//
// 语言层的那一半（`http_get` 的 `Result` 装配、`HttpResponse` 的字段、纯函数
// 调 `http_get` 的 `T0462`）由 `examples/http-client.ths` 的 example 与 golden
// 覆盖，这里只钉运行期。

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "../runtime/bytes.h"
#include "../runtime/http.h"
#include "../runtime/http_pool.h"
#include "../runtime/http_server.h"
#include "../runtime/memory.h"
#include "../runtime/net.h"
#include "thesis/runtime_types_host.h"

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

void checkText(const std::string &actual, const std::string &expected, const char *what) {
  if (actual != expected) {
    ++failures;
    std::printf("FAIL %s\n  实际：%s\n  期望：%s\n", what, actual.c_str(), expected.c_str());
  }
}

void *textBytes(const std::string &s) {
  return thesis_text_from_utf8(s.data(), static_cast<int64_t>(s.size()));
}

std::string textOf(const void *text) {
  if (text == nullptr) return {};
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

void *rawBytes(const std::string &s) {
  return thesis_bytes_from_raw(s.data(), static_cast<int64_t>(s.size()));
}

std::string bytesOf(const void *bytes) {
  return std::string(thesis_bytes_data(bytes), static_cast<size_t>(thesis_bytes_length(bytes)));
}

// 运行期建 `List<Text>`（`HttpResponse.headers`）要一个动态堆类型：这里给
// `thesis_type_info` 注册一张只含「指针列表」的表，和 AOT 产物里的那张同形状。
constexpr uint32_t kTextListHeap = THESIS_FIRST_DYNAMIC_HEAP;

uint64_t textListSize(const void *payload) {
  const auto *list = static_cast<const ThesisListPayload *>(payload);
  if (list->count < 0 || list->capacity < list->count) std::abort();
  return 16 + static_cast<uint64_t>(list->capacity) * sizeof(void *);
}

void textListVisit(const void *payload, ThesisVisitFn visitor, void *context) {
  const auto *list = static_cast<const ThesisListPayload *>(payload);
  const auto *slots = reinterpret_cast<void *const *>(
      static_cast<const char *>(payload) + sizeof(ThesisListPayload));
  for (int64_t i = 0; i < list->count; ++i) visitor(slots[i], context);
}

const ThesisHeapTypeInfo kTextList{0, &textListSize, &textListVisit, nullptr};
const ThesisHeapTypeInfo *const kEntries[]{&kTextList};
const ThesisModuleTypes kTypes{THESIS_MEMORY_ABI_VERSION, THESIS_FIRST_DYNAMIC_HEAP, 1, 0,
                               kEntries};

std::vector<std::string> listTexts(const void *list) {
  std::vector<std::string> out;
  if (list == nullptr) return out;
  const auto *payload = static_cast<const ThesisListPayload *>(list);
  const auto *slots = reinterpret_cast<void *const *>(
      static_cast<const char *>(list) + sizeof(ThesisListPayload));
  for (int64_t i = 0; i < payload->count; ++i) out.push_back(textOf(slots[i]));
  return out;
}

// ---- 原因码（与 runtime/http.h 文件头一致）----
enum : int64_t {
  kConnect = 0,
  kTls = 1,
  kTimeout = 2,
  kTooLarge = 3,
  kBadUrl = 4,
  kBadResponse = 5,
  kOk = -1,
};

// ============================================================ ① URL 解析

void url_parsing() {
  {
    const auto parsed = thesis_http::parseUrl("http://example.com/");
    check(parsed.outcome == thesis_http::UrlOutcome::Ok, "默认端口 80 的 URL 能解析");
    checkText(parsed.url.host, "example.com", "host 不带端口");
    check(parsed.url.port == 80, "没写端口时默认 80");
    checkText(parsed.url.target, "/", "没有路径时目标就是 /");
  }
  {
    const auto parsed = thesis_http::parseUrl("http://127.0.0.1:8080/a/b?x=1&y=2");
    check(parsed.outcome == thesis_http::UrlOutcome::Ok, "显式端口 + 路径 + 查询串能解析");
    checkText(parsed.url.host, "127.0.0.1", "IPv4 字面量当主机名");
    check(parsed.url.port == 8080, "显式端口读得出来");
    checkText(parsed.url.target, "/a/b?x=1&y=2", "路径与查询串一起进请求目标");
  }
  {
    const auto parsed = thesis_http::parseUrl("http://example.com?x=1");
    checkText(parsed.url.target, "/?x=1", "没有路径但有查询串时补一个 /");
  }
  {
    const auto parsed = thesis_http::parseUrl("http://example.com/#frag");
    checkText(parsed.url.target, "/", "#片段 不进请求行");
  }
  {
    const auto parsed = thesis_http::parseUrl("http://example.com:65535/");
    check(parsed.outcome == thesis_http::UrlOutcome::Ok && parsed.url.port == 65535,
          "端口上界 65535 合法");
  }
  {
    // scheme 大小写不敏感（RFC 3986 §3.1）；主机名保留原样。
    const auto parsed = thesis_http::parseUrl("HTTP://Example.COM/p");
    check(parsed.outcome == thesis_http::UrlOutcome::Ok, "scheme 大小写不敏感");
    checkText(parsed.url.host, "Example.COM", "主机名不做大小写折叠");
  }

  // 非法 URL：每一种都要落到 Bad，而不是「猜一个能用的」。
  const char *const bad[] = {
      "",                          // 空串
      "example.com/",             // 没有 scheme
      "ftp://example.com/",       // 别的 scheme
      "http:///path",             // 没有主机名
      "http://:80/",              // 空主机 + 端口
      "http://example.com:0/",    // 端口下界
      "http://example.com:70000/",// 端口上界
      "http://example.com:abc/",  // 端口不是数字
      "http://user:pw@example.com/",  // 用户信息
      "http://exa mple.com/",     // 空白
      "http://[::1]/",            // IPv6 字面量
  };
  for (const char *url : bad) {
    const auto parsed = thesis_http::parseUrl(url);
    check(parsed.outcome == thesis_http::UrlOutcome::Bad,
          (std::string("非法 URL 要报 Bad：") + url).c_str());
    check(!parsed.cause.empty(), (std::string("非法 URL 要带原因：") + url).c_str());
  }

  const auto tls = thesis_http::parseUrl("https://example.com/");
  check(tls.outcome == thesis_http::UrlOutcome::Ok, "https:// 是合法 URL");
  check(tls.url.tls, "https:// 标成 TLS");
  check(tls.url.port == 443, "https 的默认端口是 443");
  checkText(tls.url.target, "/", "https 的默认目标是 /");
}

// ============================================================ ② 请求构造

void request_building() {
  {
    thesis_http::UrlResult parsed = thesis_http::parseUrl("http://example.com/a?b=1");
    check(parsed.outcome == thesis_http::UrlOutcome::Ok, "GET 用例的 URL 能解析");
    const std::string request = thesis_http::buildRequest(parsed.url, false, "", "");
    checkText(request,
              "GET /a?b=1 HTTP/1.1\r\nHost: example.com\r\nAccept: */*\r\n"
              "Connection: close\r\n\r\n",
              "GET 请求逐字节符合形状（默认端口不写进 Host）");
  }
  {
    thesis_http::UrlResult parsed =
        thesis_http::parseUrl("http://127.0.0.1:8080/submit?x=1");
    check(parsed.outcome == thesis_http::UrlOutcome::Ok, "POST 用例的 URL 能解析");
    const std::string request =
        thesis_http::buildRequest(parsed.url, true, "hello", "text/plain");
    checkText(request,
              "POST /submit?x=1 HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nAccept: */*\r\n"
              "Content-Type: text/plain\r\nContent-Length: 5\r\n"
              "Connection: close\r\n\r\nhello",
              "POST 请求逐字节符合形状（Host 带端口、正文跟在空行之后）");
  }
}

// ============================================================ ③ 响应解析

void response_parsing() {
  using thesis_http::ResponseOutcome;

  {
    thesis_http::Response response;
    std::string cause;
    const auto outcome = thesis_http::parseResponse(
        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 5\r\n\r\nhello",
        0, &response, &cause);
    check(outcome == ResponseOutcome::Done, "200 + Content-Length 收完");
    check(response.status == 200, "状态码是 200");
    check(response.headers.size() == 2, "两个头都收下了");
    checkText(response.headers.at(0), "Content-Type: text/plain", "头像 “Name: value”");
    checkText(response.body, "hello", "正文按 Content-Length 取");
  }

  {
    thesis_http::Response response;
    std::string cause;
    const auto outcome = thesis_http::parseResponse(
        "HTTP/1.1 404 Not Found\r\nContent-Length: 10\r\nConnection: close\r\n\r\nnot found\n",
        0, &response, &cause);
    check(outcome == ResponseOutcome::Done, "404 也是合法响应");
    check(response.status == 404, "404 原样回报（不是错误支）");
    checkText(response.body, "not found\n", "404 的正文照样取到");
  }

  {
    // chunked：两个数据块 + 结束块。
    thesis_http::Response response;
    std::string cause;
    const auto outcome = thesis_http::parseResponse(
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6\r\n world\r\n"
        "0\r\n\r\n",
        0, &response, &cause);
    check(outcome == ResponseOutcome::Done, "chunked 收完");
    checkText(response.body, "hello world", "chunked 的两块拼成正文");
    check(response.headers.size() == 1, "chunked 的头表只有一个头");
  }

  {
    // 分块之间带扩展与 trailer：扩展忽略、trailer 丢弃（正文只认数据块）。
    thesis_http::Response response;
    std::string cause;
    const auto outcome = thesis_http::parseResponse(
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;name=v\r\nhello\r\n0\r\n"
        "X-Trailer: 1\r\n\r\n",
        0, &response, &cause);
    check(outcome == ResponseOutcome::Done, "带块扩展与 trailer 的 chunked 收完");
    checkText(response.body, "hello", "块扩展与 trailer 都不进正文");
  }

  {
    // 流式：一次喂 3 字节，分块边界落在任意位置都要对。
    thesis_http::ResponseParser parser;
    const std::string raw =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nping\r\n0\r\n\r\n";
    ResponseOutcome outcome = ResponseOutcome::More;
    for (size_t at = 0; at < raw.size() && outcome == ResponseOutcome::More; at += 3) {
      const size_t take = std::min<size_t>(3, raw.size() - at);
      outcome = parser.feed(raw.data() + at, static_cast<int64_t>(take));
    }
    if (outcome == ResponseOutcome::More) outcome = parser.finish();
    check(outcome == ResponseOutcome::Done, "3 字节一段地喂也能收完");
    checkText(parser.response().body, "ping", "分片喂入的正文一致");
  }

  {
    // 没有长度：读到对端关闭为止（`feed` 只报 More，`finish` 才定型）。
    thesis_http::ResponseParser parser;
    const std::string head = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n";
    check(parser.feed(head.data(), static_cast<int64_t>(head.size())) == ResponseOutcome::More,
          "没有长度时头收完只报 More");
    check(parser.feed("until the close", 15) == ResponseOutcome::More, "正文继续等关闭");
    check(parser.finish() == ResponseOutcome::Done, "对端关闭时收完");
    checkText(parser.response().body, "until the close", "读到关闭为止的正文");
  }

  {
    // 头名大小写不敏感：`CONTENT-LENGTH` 也要被认成 Content-Length，
    // 所以「头收完、正文还没到」时是 More（不是「当作读到关闭」）。
    thesis_http::ResponseParser parser;
    const std::string head = "HTTP/1.1 200 OK\r\nCONTENT-LENGTH: 2\r\nX-TEST: v\r\n\r\n";
    check(parser.feed(head.data(), static_cast<int64_t>(head.size())) == ResponseOutcome::More,
          "头名大小写不影响 Content-Length 的识别");
    check(parser.feed("hi", 2) == ResponseOutcome::Done, "补上两字节正文就收完");
    checkText(parser.response().body, "hi", "正文是两个字节");
    checkText(parser.response().headers.at(0), "CONTENT-LENGTH: 2",
              "头名保留服务端写的大小写");
  }

  // 坏状态行 / 坏头 / 短正文。
  {
    thesis_http::Response response;
    std::string cause;
    check(thesis_http::parseResponse("HTTP/2 200 OK\r\n\r\n", 0, &response, &cause) ==
              ResponseOutcome::Bad,
          "HTTP/2 的状态行不认");
    check(thesis_http::parseResponse("garbage\r\n\r\n", 0, &response, &cause) ==
              ResponseOutcome::Bad,
          "乱写的第一行不认");
    check(!cause.empty(), "坏状态行要带原因");

    check(thesis_http::parseResponse("HTTP/1.1 20 OK\r\n\r\n", 0, &response, &cause) ==
              ResponseOutcome::Bad,
          "状态码不是三位不认");
    check(thesis_http::parseResponse("HTTP/1.1 200 OK\r\nNoColon\r\n\r\n", 0, &response,
                                     &cause) == ResponseOutcome::Bad,
          "不是 Name: value 的头不认");
    check(thesis_http::parseResponse("HTTP/1.1 200 OK\r\nContent-Length: abc\r\n\r\n", 0,
                                     &response, &cause) == ResponseOutcome::Bad,
          "非数字的 Content-Length 不认");
    check(thesis_http::parseResponse(
              "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nshort", 0, &response, &cause) ==
              ResponseOutcome::Bad,
          "Content-Length 没走完就断 = BadResponse");
    check(thesis_http::parseResponse("HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nab", 0,
                                     &response, &cause) == ResponseOutcome::Bad,
          "正文只来了两个字节就断了");
  }

  // 8 MiB 上限：超过就 TooLarge（不截断）。
  {
    thesis_http::Response response;
    std::string cause;
    std::string big = "HTTP/1.1 200 OK\r\nContent-Length: 200\r\n\r\n";
    big.append(200, 'x');
    check(thesis_http::parseResponse(big, 128, &response, &cause) == ResponseOutcome::TooLarge,
          "超过上限的响应报 TooLarge");
    check(thesis_http::parseResponse(big, 0, &response, &cause) == ResponseOutcome::Done,
          "上限之内同样的响应正常收完");
  }
}

// ============================================================ ④ 假网络路径

struct Outcome {
  int64_t code = 0;
  int64_t status = 0;
  std::string body;
  std::vector<std::string> headers;
  std::string text1;
  std::string text2;
  int64_t number = 0;
};

Outcome request(void *net, const std::string &url, const char *body = nullptr,
                const char *contentType = nullptr) {
  Outcome out;
  void *urlText = textBytes(url);
  void *bodyText = body == nullptr ? nullptr : textBytes(body);
  void *contentTypeText = contentType == nullptr ? nullptr : textBytes(contentType);
  void *headers = nullptr;
  void *bodyOut = nullptr;
  void *text1 = nullptr;
  void *text2 = nullptr;
  out.code = thesis_http_request_raw(net, urlText, bodyText, contentTypeText, kTextListHeap,
                                     &out.status, &headers, &bodyOut, &text1, &text2,
                                     &out.number);
  if (bodyOut != nullptr) out.body = textOf(bodyOut);
  if (text1 != nullptr) out.text1 = textOf(text1);
  if (text2 != nullptr) out.text2 = textOf(text2);
  if (headers != nullptr) out.headers = listTexts(headers);
  thesis_release(headers);
  thesis_release(bodyOut);
  thesis_release(text1);
  thesis_release(text2);
  thesis_release(urlText);
  thesis_release(bodyText);
  thesis_release(contentTypeText);
  return out;
}

void fake_network_path() {
  void *net = thesis_fake_net_new();
  const std::string url = "http://example.com/hello";
  void *urlText = textBytes(url);
  void *bodyText = textBytes("hi there");

  // 预置一条：返回同一个句柄（和 `fake_fs_file` / `fake_net_incoming` 一样）。
  check(thesis_fake_net_response_put(net, urlText, 201, nullptr, bodyText) == net,
        "fake_net_response 返回同一个句柄");

  const Outcome hit = request(net, url);
  checkCode(hit.code, kOk, "命中预置响应的 http_get 成功");
  check(hit.status == 201, "命中预置响应的状态码");
  checkText(hit.body, "hi there", "命中预置响应的正文");
  check(hit.headers.empty(), "没预置头时给一个空列表（不是 null）");

  // 未命中：假网络没有套接字可连，按 Connect 报。
  const Outcome miss = request(net, "http://example.com/other");
  checkCode(miss.code, kConnect, "假网络未命中报 Connect");
  checkText(miss.text1, "example.com", "Connect 的第一个字段是主机");
  check(!miss.text2.empty(), "Connect 的第二个字段是原因");

  // POST 也走同一张表：方法只影响真实请求的构造，不影响假网络的查表。
  const Outcome post = request(net, url, "payload", "text/plain");
  checkCode(post.code, kOk, "假网络上 POST 也命中同一条预置响应");
  check(post.status == 201, "假网络上 POST 的状态码");

  thesis_release(urlText);
  thesis_release(bodyText);
}

// ============================================================ ⑤ 真网络（回环）

void real_network_errors() {
  // 连套接字之前就分好类，所以不碰真网络。
  {
    const Outcome bad = request(nullptr, "example.com/");
    checkCode(bad.code, kBadUrl, "没有 scheme 的 URL 报 BadUrl");
    checkText(bad.text1, "example.com/", "BadUrl 带上是哪条 URL");
  }
}

/// `https://` 对着一个**明文**端口握手：必须报 `Tls`（分类正确），而不是
/// 「连上了但把 HTTP 响应当成 TLS 记录」或挂到 ctest 超时。
void https_against_plain_port() {
  int64_t code = kOk;
  void *host = textBytes("127.0.0.1");
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &code);
  thesis_release(host);
  if (listener == nullptr) {
    check(false, "TLS 反例的明文监听起得来");
    return;
  }
  const int64_t port = thesis_net_local_port_raw(nullptr, listener, &code);
  if (port <= 0) {
    thesis_net_close_raw(nullptr, listener);
    check(false, "TLS 反例的端口读得出来");
    return;
  }
  std::thread worker([&] {
    int64_t acceptCode = kOk;
    void *conn = thesis_net_accept_raw(nullptr, listener, &acceptCode);
    if (conn != nullptr) {
      // 收一点 ClientHello 再关：握手必然失败，但错误必须来自 TLS 层。
      void *chunk = thesis_net_recv_raw(nullptr, conn, 4096, &acceptCode);
      if (chunk != nullptr) thesis_release(chunk);
      thesis_net_close_raw(nullptr, conn);
    }
  });
  const Outcome tls = request(nullptr, "https://127.0.0.1:" + std::to_string(port) + "/");
  checkCode(tls.code, kTls, "https 对着明文端口报 Tls");
  checkText(tls.text1, "127.0.0.1", "Tls 的第一个字段是主机");
  check(!tls.text2.empty(), "Tls 的第二个字段是原因");
  worker.join();
  thesis_net_close_raw(nullptr, listener);
}

/// `127.0.0.1` 上的回环服务器：按脚本逐条 accept → 收请求 → 回一段字节 → 关连接。
///
/// 只用 `thesis_net_*` 原语（不自己写套接字代码），端口由内核挑
/// （`port = 0` + `net_local_port`），所以测试不假设端口、不碰外网。
void serveScript(void *listener, const std::vector<std::string> &script,
                 std::vector<std::string> *requests) {
  for (const std::string &response : script) {
    int64_t code = kOk;
    void *conn = thesis_net_accept_raw(nullptr, listener, &code);
    if (conn == nullptr) return;
    // 客户端不发话时测试也要自己回来，不靠 ctest 的全局超时兜底。
    thesis_net_set_recv_timeout_ms(conn, 5000);

    std::string got;
    // 先读到 `\r\n\r\n`，再按 Content-Length 把正文读完（POST 那条要整个请求）。
    while (got.find("\r\n\r\n") == std::string::npos) {
      void *chunk = thesis_net_recv_raw(nullptr, conn, 4096, &code);
      if (chunk == nullptr) break;
      const int64_t size = thesis_bytes_length(chunk);
      if (size == 0) {
        thesis_release(chunk);
        break;
      }
      got += bytesOf(chunk);
      thesis_release(chunk);
    }
    const size_t headEnd = got.find("\r\n\r\n");
    int64_t want = 0;
    if (headEnd != std::string::npos) {
      const size_t at = got.find("Content-Length: ");
      if (at != std::string::npos) {
        size_t cursor = at + std::strlen("Content-Length: ");
        while (cursor < got.size() && got[cursor] >= '0' && got[cursor] <= '9')
          want = want * 10 + (got[cursor++] - '0');
      }
      while (static_cast<int64_t>(got.size()) <
             static_cast<int64_t>(headEnd + 4) + want) {
        void *chunk = thesis_net_recv_raw(nullptr, conn, 4096, &code);
        if (chunk == nullptr) break;
        const int64_t size = thesis_bytes_length(chunk);
        if (size == 0) {
          thesis_release(chunk);
          break;
        }
        got += bytesOf(chunk);
        thesis_release(chunk);
      }
    }
    if (requests != nullptr) requests->push_back(got);

    void *bytes = rawBytes(response);
    thesis_net_send_raw(nullptr, conn, bytes, &code);
    thesis_release(bytes);
    thesis_net_close_raw(nullptr, conn);
  }
}

void loopback_requests() {
  int64_t code = kOk;
  void *host = textBytes("127.0.0.1");
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &code);
  thesis_release(host);
  check(listener != nullptr, "回环服务器起得来");
  if (listener == nullptr) return;
  const int64_t port = thesis_net_local_port_raw(nullptr, listener, &code);
  check(port > 0, "回环端口读得出来");
  if (port <= 0) {
    thesis_net_close_raw(nullptr, listener);
    return;
  }
  const std::string origin = "http://127.0.0.1:" + std::to_string(port);

  std::vector<std::string> script{
      // 1) 200 + Content-Length
      "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 18\r\n"
      "Connection: close\r\n\r\nhello from thesis\n",
      // 2) 404 + Content-Length
      "HTTP/1.1 404 Not Found\r\nContent-Length: 10\r\n\r\nnot found\n",
      // 3) chunked：两块 + 结束块
      "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6\r\n world\r\n"
      "0\r\n\r\n",
      // 4) 没有长度：读到对端关闭为止
      "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nuntil the close",
      // 5) POST 的回答
      "HTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\nok",
  };
  std::vector<std::string> requests;
  std::thread worker([&] { serveScript(listener, script, &requests); });

  const Outcome home = request(nullptr, origin + "/");
  checkCode(home.code, kOk, "真网络 GET / 成功");
  check(home.status == 200, "真网络 GET / 的状态码");
  checkText(home.body, "hello from thesis\n", "真网络 GET / 的正文");
  check(!home.headers.empty() &&
            home.headers.front().find("Content-Type: ") == 0,
        "头列表的每项都是 “Name: value”");

  const Outcome missing = request(nullptr, origin + "/nope");
  checkCode(missing.code, kOk, "真网络 GET /nope 也是一次成功的请求");
  check(missing.status == 404, "404 按状态码回报，不是错误支");
  checkText(missing.body, "not found\n", "404 的正文");

  const Outcome chunked = request(nullptr, origin + "/chunked");
  checkCode(chunked.code, kOk, "真网络 chunked 响应成功");
  checkText(chunked.body, "hello world", "真网络 chunked 正文");

  const Outcome untilClose = request(nullptr, origin + "/close");
  checkCode(untilClose.code, kOk, "没有长度的响应也能读");
  checkText(untilClose.body, "until the close", "读到对端关闭为止的正文");

  const Outcome posted = request(nullptr, origin + "/submit?x=1", "hello", "text/plain");
  checkCode(posted.code, kOk, "真网络 POST 成功");
  check(posted.status == 201, "POST 的状态码");

  worker.join();
  thesis_net_close_raw(nullptr, listener);

  check(requests.size() == script.size(), "服务器收到了每一条请求");
  if (requests.size() == script.size()) {
    checkText(requests.at(0),
              "GET / HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                  "\r\nAccept: */*\r\nConnection: keep-alive\r\n\r\n",
              "GET 请求行与头逐字节符合形状");
    const std::string &post = requests.at(4);
    check(post.find("POST /submit?x=1 HTTP/1.1\r\n") == 0, "POST 的方法与目标");
    check(post.find("Host: 127.0.0.1:" + std::to_string(port)) != std::string::npos,
          "POST 的 Host 带端口");
    check(post.find("Content-Type: text/plain\r\n") != std::string::npos,
          "POST 带 Content-Type");
    check(post.find("Content-Length: 5\r\n") != std::string::npos,
          "POST 的 Content-Length 是正文的字节数");
    check(post.size() >= 5 && post.compare(post.size() - 5, 5, "hello") == 0,
          "POST 的正文跟在空行之后");
  }

  // 连不上的端口：分类是 `Connect`（而不是 BadResponse）。
  const Outcome refused = request(nullptr, "http://127.0.0.1:1/");
  checkCode(refused.code, kConnect, "连不上时报 Connect");
  checkText(refused.text1, "127.0.0.1", "Connect 的第一字段是主机");
  check(!refused.text2.empty(), "Connect 的第二字段是原因");
}

void client_suite() {
  real_network_errors();
  https_against_plain_port();
  loopback_requests();
  // Existing scripted responders close their sockets without announcing close;
  // their following GET already exercises the single stale-lease retry.
  thesis_http_pool_clear();
  using namespace thesis::http_server;
  ServerOptions options;
  options.port = 0;
  options.max_connections = 4;
  options.max_total_requests = 3;
  Server server(options, [](const Request &) { return Response{200, {}, "ok\n"}; });
  check(server.listen(), "pooled loopback server listens");
  bool served = false;
  std::thread worker([&] { served = server.serve(); });
  const auto url = "http://127.0.0.1:" + std::to_string(server.port()) + "/health";
  for (int i = 0; i < 3; ++i) {
    const auto reply = request(nullptr, url);
    checkCode(reply.code, kOk, "pooled request succeeds");
    checkText(reply.body, "ok\n", "pooled response body");
  }
  worker.join();
  check(served, "bounded pooled server stops normally");
  check(server.stats().accepted == 1, "three requests reuse exactly one TCP connection");
  thesis_http_pool_clear();
  check(thesis_http_pool_live() == 0, "pool teardown returns capacity baseline");

  int64_t code = -1;
  void *host = textBytes("127.0.0.1");
  void *listener = thesis_net_listen_raw(nullptr, host, 0, &code);
  thesis_release(host);
  check(listener != nullptr, "stale POST responder listens");
  if (listener) {
    const auto endpoint = "http://127.0.0.1:" +
        std::to_string(thesis_net_local_port_raw(nullptr, listener, &code)) + "/";
    std::thread once([&] { serveScript(listener,
        {"HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nx"}, nullptr); });
    checkCode(request(nullptr, endpoint).code, kOk, "prepare stale pooled connection");
    once.join();
    thesis_net_close_raw(nullptr, listener);
    check(thesis_http_pool_idle() == 1, "stale transport remains idle until next use");
    checkCode(request(nullptr, endpoint, "payload", "text/plain").code, kBadResponse,
              "POST failure is not retried against the now closed listener");
  }
  thesis_http_pool_clear();
}

void runtime_suite() {
  url_parsing();
  request_building();
  response_parsing();
  const std::vector<std::string> ambiguous{
    "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nxy",
    "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
    "HTTP/1.1 200 OK\r\nTransfer-Encoding: notchunked\r\n\r\n0\r\n\r\n",
    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1\r\nxXX0\r\n\r\n",
    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nContent-Length: 0\r\n\r\n",
    "HTTP/1.1 200 OK\r\nBad Name: x\r\nContent-Length: 0\r\n\r\n"
  };
  for (const auto &wire : ambiguous) {
    thesis_http::Response response;
    std::string cause;
    check(thesis_http::parseResponse(wire, 0, &response, &cause) == thesis_http::ResponseOutcome::Bad,
          "ambiguous response is rejected before connection reuse");
  }
  const std::string valid = "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  for (size_t split = 0; split <= valid.size(); ++split) {
    thesis_http::ResponseParser parser;
    parser.feed(valid.data(), static_cast<int64_t>(split));
    check(parser.feed(valid.data() + split, static_cast<int64_t>(valid.size() - split)) == thesis_http::ResponseOutcome::Done,
          "informational and final response survive every split");
    check(parser.reusable(), "self-delimited response is reusable");
  }
  fake_network_path();
  real_network_errors();
}

}  // namespace

int main(int argc, char **argv) {
  // 运行期建 `List<Text>` 要类型表；和 AOT 产物里那张同一个来源。
  thesis::setRuntimeTypes(&kTypes);

  bool client = false;
  for (int i = 1; i < argc; ++i)
    if (std::strcmp(argv[i], "--client") == 0) client = true;

  if (client) {
    client_suite();
  } else {
    runtime_suite();
  }

  thesis_drain();
  thesis_http_pool_clear();
  if (failures == 0) {
    std::printf(client ? "6.2 HTTP 客户端：回环用例通过\n" : "6.2 HTTP 客户端：运行时契约通过\n");
    return 0;
  }
  std::printf("%d 处失败\n", failures);
  return 1;
}
