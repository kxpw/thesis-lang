#include "../runtime/http_server_protocol.h"
#include "../runtime/http_server.h"
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
using namespace thesis::http_server;

namespace {
void check(bool ok, const char *why) {
  if (!ok) { std::fprintf(stderr, "HTTP protocol: %s\n", why); std::exit(1); }
}
void reject(std::string_view wire, int status, Limits limits = {}) {
  Parser parser(limits);
  const auto result = parser.feed(wire);
  check(result.event == ParseEvent::error && result.status == status, "wrong malformed-request status");
  check(parser.feed("GET / HTTP/1.1\r\nHost: x\r\n\r\n").event == ParseEvent::error, "error must be terminal");
}
}

int main() {
  const std::string start = "POST /echo HTTP/1.1\r\nHost: [::1]:80\r\nTransfer-Encoding: chunked\r\nExpect: 100-continue\r\n\r\n";
  const std::string binary("a\0b", 3);
  const auto wire = start + "3; key=\"quoted\"\r\n" + binary + "\r\n0\r\nX-Sum: done\r\n\r\n";
  for (size_t width = 1; width <= wire.size(); ++width) {
    Parser parser;
    int continued = 0, requests = 0;
    for (size_t offset = 0; offset < wire.size();) {
      auto result = parser.feed(std::string_view(wire).substr(offset, width));
      check(result.event != ParseEvent::error && result.consumed > 0, "fragmented request progressing");
      offset += result.consumed;
      if (result.event == ParseEvent::continue_100) ++continued;
      if (result.event == ParseEvent::request) {
        const auto req = parser.take_request();
        check(req.body == binary && req.trailers.size() == 1 && req.keep_alive, "binary chunk and trailer");
        ++requests;
      }
    }
    check(continued == 1 && requests == 1 && parser.idle(), "exactly one continue/request");
  }
  const std::string one = "POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\n\r\n" + binary;
  const std::string two = "GET /health HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
  Parser pipeline;
  const auto both = one + two;
  auto first = pipeline.feed(both);
  check(first.event == ParseEvent::request && first.consumed == one.size(), "pipeline preserves suffix");
  check(pipeline.take_request().body == binary, "content-length binary body");
  const auto second = pipeline.feed(std::string_view(both).substr(first.consumed));
  check(second.event == ParseEvent::request && !pipeline.take_request().keep_alive, "connection close");

  reject("GET / HTTP/1.1\r\n\r\n", 400);
  reject("GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", 400);
  reject("POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n", 400);
  reject("POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n", 400);
  reject("GET / HTTP/1.1\nHost: x\n\n", 400);
  reject("GET / HTTP/1.1\r\nHost : x\r\n\r\n", 400);
  reject("POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n1\r\nz!", 400);
  reject("POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nHost: y\r\n\r\n", 400);
  reject("POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\nExpect: anything\r\n\r\n", 417);
  reject("GET / HTTP/1.0\r\nHost: x\r\n\r\n", 505);
  Limits small;
  small.max_body_bytes = 1;
  reject(one, 413, small);
  small.max_header_bytes = 23;
  reject(one, 431, small);

  const auto head = serialize_response({200, {}, binary}, true, true);
  check(head.find("Content-Length: 3\r\n") != std::string::npos && head.substr(head.size() - 4) == "\r\n\r\n", "HEAD no wire body");
  const auto noContent = serialize_response({204, {}, binary}, false);
  check(noContent.find("Content-Length:") == std::string::npos && noContent.substr(noContent.size() - 4) == "\r\n\r\n", "204 no body");
  for (const Headers hdr : {Headers{{"X", "one\r\ntwo"}}, Headers{{"Content-Length", "7"}}, Headers{{"bad name", "x"}}}) {
    bool rejected = false;
    try { (void)serialize_response({200, hdr, {}}, true); }
    catch (const std::invalid_argument &) { rejected = true; }
    check(rejected, "response injection/framing refused");
  }
  const ServerOptions defaults;
  Response bounded{200, {}, std::string(defaults.max_response_bytes, 'x')};
  validate_response_limits(bounded, defaults.max_response_bytes);
  bounded.body.push_back('x');
  bool bodyRejected = false;
  try { validate_response_limits(bounded, defaults.max_response_bytes); }
  catch (const std::length_error &) { bodyRejected = true; }
  check(bodyRejected, "shared response body limit rejects first excess byte");
  Response headers{200, {{"X", "abc"}, {"Y", "def"}}, {}};
  validate_response_limits(headers, defaults.max_response_bytes, 16);
  bool headersRejected = false;
  try { validate_response_limits(headers, defaults.max_response_bytes, 15); }
  catch (const std::length_error &) { headersRejected = true; }
  check(headersRejected, "shared header aggregate includes field delimiters");
}
