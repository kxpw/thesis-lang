#include "http_service.h"

#include "bytes.h"
#include "collections.h"
#include "http_server.h"
#include "memory.h"
#include "net.h"
#include "tls_engine.h"

#include "trap.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace thesis::http_server;

struct References {
  std::vector<void *> values;
  ~References() { for (void *value : values) thesis_release(value); }
  void *add(void *value) { values.push_back(value); return value; }
};

std::string text(const void *value) {
  if (!value) return {};
  return {thesis_text_data(value), static_cast<size_t>(thesis_text_byte_length(value))};
}

void *headers(const Headers &source, uint32_t heap) {
  void *result = thesis_list_alloc(heap, static_cast<int64_t>(source.size()), sizeof(void *));
  auto *payload = static_cast<ThesisListPayload *>(result);
  auto **slots = reinterpret_cast<void **>(static_cast<char *>(result) + sizeof(ThesisListPayload));
  for (size_t i = 0; i < source.size(); ++i) {
    const auto line = source[i].first + ": " + source[i].second;
    slots[i] = thesis_text_from_utf8(line.data(), static_cast<int64_t>(line.size()));
    payload->count = static_cast<int64_t>(i + 1);
  }
  return result;
}

/// 一次 handler 调用的全部出入参。做成 POD 是为了能穿过 C 恢复点：
/// `thesis_trap_protect` 只接受 `void (*)(void *)`。
struct HandlerCall {
  ThesisHttpHandler handler;
  void *context;
  void *method, *target, *fields, *body;
  int64_t status;
  void *replyHeaders, *replyBody;
};

void runHandler(void *raw) {
  auto *call = static_cast<HandlerCall *>(raw);
  call->handler(call->context, call->method, call->target, call->fields, call->body,
                &call->status, &call->replyHeaders, &call->replyBody);
}

Response invoke(const Request &request, ThesisHttpHandler handler, void *context, uint32_t heap) {
  References refs;
  refs.values.reserve(6);
  void *method = refs.add(thesis_text_from_utf8(request.method.data(), request.method.size()));
  void *target = refs.add(thesis_text_from_utf8(request.target.data(), request.target.size()));
  void *fields = refs.add(headers(request.headers, heap));
  void *body = refs.add(thesis_bytes_from_raw(request.body.data(), request.body.size()));
  HandlerCall call{handler, context, method, target, fields, body, 0, nullptr, nullptr};
  const int64_t objectsBefore = thesis_live_objects();
  const uint64_t bytesBefore = thesis_live_bytes();
  if (thesis_trap_protect(runHandler, &call) != 0) {
    // 请求级隔离：这次请求触发了一个**有源码位置**的陷阱（除以零、越界、栈溢出），
    // 进程继续服务下一个连接。被跳过的帧拥有的对象已经漏了——打出来，不假装没有。
    const int64_t lostObjects = thesis_live_objects() - objectsBefore;
    const auto lostBytes = thesis_live_bytes() - bytesBefore;
    std::fflush(stdout);
    std::fprintf(stderr, "thesis: 请求被隔离：%s\n", thesis_trap_last_message());
    std::fprintf(stderr, "  泄漏 %lld 个对象 / %llu 字节\n",
                 static_cast<long long>(lostObjects),
                 static_cast<unsigned long long>(lostBytes));
    std::fflush(stderr);
    Response failed;
    failed.status = 500;
    failed.headers.emplace_back("Content-Type", "text/plain");
    failed.body = "500\n";
    return failed;
  }
  const int64_t status = call.status;
  void *replyHeaders = call.replyHeaders, *replyBody = call.replyBody;
  refs.add(replyHeaders);
  refs.add(replyBody);
  if (status < 200 || status > 599 || !replyHeaders || !replyBody)
    throw std::invalid_argument("invalid thesis HTTP reply");
  Response response;
  response.status = static_cast<int>(status);
  const auto *payload = static_cast<const ThesisListPayload *>(replyHeaders);
  const auto *slots = reinterpret_cast<void *const *>(static_cast<const char *>(replyHeaders) + sizeof(ThesisListPayload));
  if (payload->count > 1024) throw std::length_error("HTTP reply header count");
  for (int64_t i = 0; i < payload->count; ++i) {
    const auto line = text(slots[i]);
    const auto colon = line.find(':');
    if (colon == std::string::npos) throw std::invalid_argument("invalid HTTP reply header");
    response.headers.emplace_back(line.substr(0, colon), line.substr(colon + 1));
  }
  const auto size = thesis_bytes_length(replyBody);
  if (size < 0 || size > 8 * 1024 * 1024) throw std::length_error("HTTP reply body limit");
  response.body.assign(thesis_bytes_data(replyBody), static_cast<size_t>(size));
  return response;
}

int64_t fakeServe(void *net, const void *host, int64_t port, int64_t maximum,
                  ThesisHttpHandler handler, void *context, uint32_t heap, int64_t *error,
                  const ServerOptions &options) {
  void *listener = thesis_net_listen_raw(net, host, port, error);
  if (!listener) return -1;
  struct Close { void *net; void *handle; ~Close() { thesis_net_close_raw(net, handle); } } listening{net, listener};
  int64_t count = 0;
  for (; count < maximum; ++count) {
    void *connection = thesis_net_accept_raw(net, listener, error);
    if (!connection) return -1;
    Close connected{net, connection};
    Parser parser(options.request_limits);
    Request request;
    for (;;) {
      References refs;
      void *chunk = refs.add(thesis_net_recv_raw(net, connection, 65536, error));
      if (!chunk) return -1;
      const auto size = thesis_bytes_length(chunk);
      std::string_view remaining(thesis_bytes_data(chunk), static_cast<size_t>(size));
      bool ready = false;
      while (!remaining.empty()) {
        auto parsed = parser.feed(remaining);
        remaining.remove_prefix(parsed.consumed);
        if (parsed.event == ParseEvent::error) { *error = 5; return -1; }
        if (parsed.event == ParseEvent::request) { request = parser.take_request(); ready = true; break; }
        if (parsed.event == ParseEvent::continue_100) {
          References interim;
          void *bytes = interim.add(thesis_bytes_from_raw(continue_response.data(), continue_response.size()));
          if (thesis_net_send_raw(net, connection, bytes, error) < 0) return -1;
        }
        if (parsed.event == ParseEvent::need_more) break;
      }
      if (ready) break;
      if (size == 0) { *error = 5; return -1; }
    }
    std::string wire;
    try {
      const auto response = invoke(request, handler, context, heap);
      validate_response_limits(response, options.max_response_bytes);
      wire = serialize_response(response, false, request.method == "HEAD");
    } catch (...) {
      wire = serialize_response({500, {{"Content-Type", "text/plain"}}, "500\n"}, false, request.method == "HEAD");
    }
    References refs;
    void *bytes = refs.add(thesis_bytes_from_raw(wire.data(), wire.size()));
    if (thesis_net_send_raw(net, connection, bytes, error) < 0) return -1;
  }
  *error = -1;
  return count;
}
}

static int64_t serveImpl(
    void *net, const void *host, int64_t port, int64_t maximum, ThesisHttpHandler handler,
    void *context, uint32_t heap, int64_t *error, const void *domain,
    ThesisTaskDomainExchange exchange, unsigned connections,
    std::shared_ptr<thesis::tls::Context> tlsContext) noexcept {
  if (!error) return -1;
  *error = -1;
  if (!handler || port < 0 || port > 65535 || maximum < 0 || (net && maximum == 0)) {
    *error = 0;
    return -1;
  }
  try {
    ServerOptions options;
    options.host = text(host);
    options.port = static_cast<int>(port);
    options.max_total_requests = static_cast<uint64_t>(maximum);
    options.max_connections = connections;
    options.type_domain = domain;
    options.exchange_domain = exchange;
    options.tls_context = std::move(tlsContext);
    if (net) return fakeServe(net, host, port, maximum, handler, context, heap, error, options);
    Server server(options, [=](const Request &request) { return invoke(request, handler, context, heap); });
    if (!server.listen()) { *error = 0; return -1; }
    if (!server.serve()) { *error = 3; return -1; }
    const auto *cancelled = thesis_task_cancel_token();
    if (cancelled && cancelled->load(std::memory_order_acquire)) { *error = 9; return -1; }
    return static_cast<int64_t>(server.stats().requests);
  } catch (...) {
    *error = 5;
    return -1;
  }
}

extern "C" int64_t thesis_http_serve_in_domain(
    void *net, const void *host, int64_t port, int64_t maximum, ThesisHttpHandler handler,
    void *context, uint32_t heap, int64_t *error, const void *domain,
    ThesisTaskDomainExchange exchange, unsigned connections) noexcept {
  return serveImpl(net, host, port, maximum, handler, context, heap, error, domain,
                    exchange, connections, {});
}

extern "C" int64_t thesis_http_serve_tls_in_domain(
    void *net, const void *certificate, const void *key, const void *host,
    int64_t port, int64_t maximum, ThesisHttpHandler handler, void *context,
    uint32_t heap, int64_t *error, const void *domain,
    ThesisTaskDomainExchange exchange, unsigned connections) noexcept {
  if (!error) return -1;
  *error = 1;
  if (!certificate || !key || port < 0 || port > 65535 || maximum < 0 || !handler)
    return -1;
  try {
    const auto certLength = thesis_bytes_length(certificate);
    const auto keyLength = thesis_bytes_length(key);
    if (certLength <= 0 || keyLength <= 0 || certLength > 1024 * 1024 || keyLength > 1024 * 1024)
      return -1;
    auto tls = thesis::tls::Context::server(
        {thesis_bytes_data(certificate), static_cast<size_t>(certLength)},
        {thesis_bytes_data(key), static_cast<size_t>(keyLength)});
    int64_t netError = -1;
    const auto count = serveImpl(net, host, port, maximum, handler, context, heap, &netError,
                                  domain, exchange, connections, std::move(tls));
    *error = netError == -1 ? -1 : netError == 0 ? 0 : netError == 9 ? 3 : 2;
    return count;
  } catch (...) {
    *error = 1;
    return -1;
  }
}

extern "C" int64_t thesis_http_serve_tls_raw(
    void *net, const void *certificate, const void *key, const void *host,
    int64_t port, int64_t maximum, ThesisHttpHandler handler, void *context,
    uint32_t heap, int64_t *error) noexcept {
  return thesis_http_serve_tls_in_domain(net, certificate, key, host, port, maximum,
                                        handler, context, heap, error, nullptr, nullptr);
}
extern "C" int64_t thesis_http_serve_tls_with_fs_raw(
    void *net, void *fs, const void *certificate, const void *key, const void *host,
    int64_t port, int64_t maximum, ThesisHttpHandler handler, void *context,
    uint32_t heap, int64_t *error) noexcept {
  return thesis_http_serve_tls_in_domain(net, certificate, key, host, port, maximum,
                                        handler, context, heap, error, nullptr, nullptr, fs ? 1 : 32);
}

extern "C" int64_t thesis_http_serve_with_fs_raw(
    void *net, void *fs, const void *host, int64_t port, int64_t maximum,
    ThesisHttpHandler handler, void *context, uint32_t heap, int64_t *error) noexcept {
  return thesis_http_serve_in_domain(net, host, port, maximum, handler, context, heap,
                                    error, nullptr, nullptr, fs ? 1 : 32);
}

extern "C" int64_t thesis_http_serve_raw(
    void *net, const void *host, int64_t port, int64_t maximum, ThesisHttpHandler handler,
    void *context, uint32_t heap, int64_t *error) noexcept {
  return thesis_http_serve_in_domain(net, host, port, maximum, handler, context, heap,
                                    error, nullptr, nullptr);
}
