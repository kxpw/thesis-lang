#include "../runtime/http_server.h"
#include "../runtime/poller.h"
#include "../runtime/sched.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <iostream>
#include <string_view>
#include <thread>

namespace {
using namespace thesis::http_server;
static_assert(std::atomic<bool>::is_always_lock_free, "signal flag must be lock-free");
std::atomic<bool> interrupted{false};
void interrupt(int) { interrupted.store(true, std::memory_order_relaxed); }

Response route(const Request &request) {
  const auto path = std::string_view(request.target).substr(0, request.target.find('?'));
  const bool read = request.method == "GET" || request.method == "HEAD";
  const bool echo = path == "/echo";
  Response response;
  if (request.method == "OPTIONS" && path == "*") {
    return {204, {{"Allow", "GET, HEAD, POST, OPTIONS"}}, {}};
  }
  if (path != "/" && path != "/health" && !echo) {
    response.status = 404;
    response.body = "not found\n";
  } else if ((echo && request.method != "POST") || (!echo && !read)) {
    response.status = 405;
    response.headers.emplace_back("Allow", echo ? "POST" : "GET, HEAD");
    response.body = "method not allowed\n";
  } else if (echo) {
    response.headers.emplace_back("Content-Type", "application/octet-stream");
    response.body = request.body;
    return response;
  } else {
    response.body = path == "/health" ? "ok\n" : "thesis HTTP/1.1\n";
  }
  response.headers.emplace_back("Content-Type", "text/plain; charset=utf-8");
  return response;
}

bool parseInt(std::string_view text, int &value) {
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, value);
  return result.ec == std::errc{} && result.ptr == end;
}

void usage() {
  std::cout << "thesis-http [--host IPv4] [--port 0..65535] [--connections 1..16384]\n"
               "            [--idle-ms N] [--request-ms N] [--write-ms N]\n"
               "            [--max-header-bytes N] [--max-body-bytes N]\n"
               "            [--max-response-bytes N] [--requests-per-connection N]\n";
}
}

int main(int argc, char **argv) {
  using namespace std::chrono_literals;
  ServerOptions options;
  if (thesis::io::backend() == thesis::io::Backend::Block || thesis::sched::threadBackend())
    options.max_connections = 32;
  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (arg == "--help") { usage(); return 0; }
    if (i + 1 == argc) { usage(); return 2; }
    std::string_view value(argv[++i]);
    if (arg == "--host") { options.host = value; continue; }
    int parsed = 0;
    if (!parseInt(value, parsed) || parsed < 0) { usage(); return 2; }
    if (arg == "--port") options.port = parsed;
    else if (arg == "--connections") options.max_connections = static_cast<unsigned>(parsed);
    else if (arg == "--idle-ms") options.idle_timeout = std::chrono::milliseconds(parsed);
    else if (arg == "--request-ms") options.request_timeout = std::chrono::milliseconds(parsed);
    else if (arg == "--write-ms") options.write_timeout = std::chrono::milliseconds(parsed);
    else if (arg == "--max-header-bytes") options.request_limits.max_header_bytes = static_cast<size_t>(parsed);
    else if (arg == "--max-body-bytes") options.request_limits.max_body_bytes = static_cast<size_t>(parsed);
    else if (arg == "--max-response-bytes") options.max_response_bytes = static_cast<size_t>(parsed);
    else if (arg == "--requests-per-connection") options.max_requests_per_connection = static_cast<unsigned>(parsed);
    else { usage(); return 2; }
  }
  try {
    Server server(options, route);
    if (!server.listen()) { std::cerr << "HTTP listen failed\n"; return 1; }
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    std::cout << "listening " << options.host << ':' << server.port() << std::endl;
    std::atomic<bool> finished{false};
    std::thread watcher([&] {
      while (!finished.load(std::memory_order_acquire)) {
        if (interrupted.load(std::memory_order_relaxed)) { server.stop(); return; }
        std::this_thread::sleep_for(20ms);
      }
    });
    bool ok = false;
    try { ok = server.serve(); }
    catch (...) {
      finished.store(true, std::memory_order_release);
      watcher.join();
      throw;
    }
    finished.store(true, std::memory_order_release);
    watcher.join();
    const auto stats = server.stats();
    std::cout << "stopped: connections=" << stats.accepted << " peak=" << stats.peak_active
              << " requests=" << stats.requests << " errors=" << stats.errors << '\n';
    return ok || interrupted.load(std::memory_order_relaxed) ? 0 : 1;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
