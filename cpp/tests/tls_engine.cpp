#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "../runtime/tls_engine.h"
#include "../runtime/tls_client_portable.h"
#include "../runtime/tls.h"
#include "../runtime/bytes.h"
#include "../runtime/memory.h"
#include "../runtime/net.h"
#include "../runtime/poller.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace thesis::tls;
int failures = 0;
void check(bool result, const char *name) {
  if (!result) { ++failures; std::printf("FAIL %s\n", name); }
}
std::string read(const char *path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}
bool pump(Session &from, Session &to, size_t fragmentation = 7) {
  std::array<unsigned char, 4096> buffer{};
  while (const auto count = from.drainEncrypted(buffer.data(), buffer.size())) {
    for (size_t position = 0; position < count; position += fragmentation)
      if (!to.feedEncrypted(buffer.data() + position, std::min(fragmentation, count - position))) return false;
  }
  return true;
}
bool connect(Session &client, Session &server) {
  for (unsigned n = 0; n < 10000; ++n) {
    const auto c = client.handshake();
    if (!pump(client, server)) return false;
    const auto s = server.handshake();
    if (!pump(server, client)) return false;
    if (c.state == State::Failed || s.state == State::Failed) return false;
    if (c.state == State::Ready && s.state == State::Ready) return true;
  }
  return false;
}

void memorySessions(const std::shared_ptr<Context> &clientContext,
                    const std::shared_ptr<Context> &serverContext) {
  Session client(clientContext, "localhost"), server(serverContext);
  check(connect(client, server), "fragmented TLS handshake");
  check(client.version() == "TLSv1.3", "TLS 1.3 negotiated by default");
  std::printf("negotiated: %s / %s\n", client.version().c_str(), client.cipher().c_str());
  check(client.cipher().find("GCM") != std::string::npos || client.cipher().find("CHACHA20") != std::string::npos,
        "authenticated AEAD cipher negotiated");
  const std::string input(128 * 1024, 'x');
  size_t sent = 0;
  std::string received;
  std::array<char, 997> plain{};
  for (unsigned n = 0; n < 10000 && received.size() < input.size(); ++n) {
    if (sent < input.size()) {
      const auto step = client.writePlain(input.data() + sent, input.size() - sent);
      check(step.state != State::Failed, "TLS write progress");
      sent += step.bytes;
    }
    check(pump(client, server, 31), "encrypted fragmented transport");
    const auto step = server.readPlain(plain.data(), plain.size());
    check(step.state != State::Failed, "TLS authenticated read progress");
    received.append(plain.data(), step.bytes);
    check(pump(server, client), "TLS read may require write");
  }
  check(received == input && sent == input.size(), "multi-record plaintext roundtrip");
  for (unsigned n = 0; n < 100; ++n) {
    const auto step = client.closeNotify();
    check(pump(client, server), "close-notify transport");
    const auto closed = server.readPlain(plain.data(), plain.size());
    if (closed.state == State::Closed) break;
    if (n == 99) check(false, "authenticated close-notify observed");
    if (step.state == State::Failed) break;
  }
}

void authentication(const std::string &cert, const std::string &key,
                     const std::string &roots, const std::string &wrongRoots) {
  auto serverContext = Context::server(cert, key);
  Session wrongHost(Context::client(roots), "wrong.example"), server(serverContext);
  bool rejected = false;
  for (unsigned n = 0; n < 1000; ++n) {
    const auto c = wrongHost.handshake();
    pump(wrongHost, server);
    const auto s = server.handshake();
    pump(server, wrongHost);
    if (c.state == State::Failed) { rejected = c.error == Error::Authentication; break; }
    if (s.state == State::Failed) break;
  }
  check(rejected, "hostname mismatch rejected");
  Session untrusted(Context::client(wrongRoots), "localhost"), anotherServer(serverContext);
  check(!connect(untrusted, anotherServer), "untrusted chain rejected");
  Session expiredClient(Context::client(roots), "localhost");
  Session expiredServer(Context::server(read("fixtures/tls/service-expired-cert.pem"), key));
  check(!connect(expiredClient, expiredServer), "expired identity rejected");
  try { auto empty = Context::client(""); (void)empty; check(false, "empty roots rejected"); }
  catch (const std::invalid_argument &) {}
  Session truncated(Context::client(roots), "localhost"), peer(serverContext);
  check(connect(truncated, peer), "EOF test handshake");
  truncated.endOfInput();
  std::array<char, 32> data{};
  const auto eof = truncated.readPlain(data.data(), data.size());
  check(eof.state == State::Failed && eof.error == Error::UnexpectedEof, "bare transport EOF is not TLS close");
  Session bounded(Context::client(roots), "localhost", 1024);
  std::array<char, 1025> oversized{};
  check(!bounded.feedEncrypted(oversized.data(), oversized.size()), "encrypted input bound");
}

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket invalidSocket = INVALID_SOCKET;
void closeSocket(Socket socket) { closesocket(socket); }
using SockLen = int;
#else
using Socket = int;
constexpr Socket invalidSocket = -1;
void closeSocket(Socket socket) { close(socket); }
using SockLen = socklen_t;
#endif
struct SocketOwner {
  Socket socket = invalidSocket;
  ~SocketOwner() { if (socket != invalidSocket) closeSocket(socket); }
};
void timeout(Socket socket) {
#ifdef _WIN32
  const DWORD ms = 5000;
  setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&ms), sizeof(ms));
  setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&ms), sizeof(ms));
#else
  const timeval limit{5, 0};
  setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
  setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
#endif
}
bool flush(Session &session, Socket socket, bool fragmented = false) {
  std::array<char, 4096> out{};
  while (const auto count = session.drainEncrypted(out.data(), out.size())) {
    size_t done = 0;
    while (done < count) {
      const auto sent = ::send(socket, out.data() + done,
                               static_cast<int>(fragmented ? 1 : count - done), 0);
      if (sent <= 0) return false;
      done += static_cast<size_t>(sent);
      if (fragmented) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(100);
        while (std::chrono::steady_clock::now() < until) {} // Avoid Windows Sleep(1) timer quantization.
      }
    }
  }
  return true;
}
bool fill(Session &session, Socket socket) {
  std::array<char, 4096> in{};
  const auto count = ::recv(socket, in.data(), static_cast<int>(in.size()), 0);
  if (count <= 0) { session.endOfInput(); return false; }
  return session.feedEncrypted(in.data(), static_cast<size_t>(count));
}
bool handshake(Session &session, Socket socket, bool fragmented = false) {
  for (unsigned n = 0; n < 1000; ++n) {
    const auto step = session.handshake();
    if (!flush(session, socket, fragmented) || step.state == State::Failed) return false;
    if (step.state == State::Ready) return true;
    if (step.state == State::NeedInput && !fill(session, socket)) return false;
  }
  return false;
}
bool write(Session &session, Socket socket, std::string_view data) {
  size_t sent = 0;
  for (unsigned n = 0; n < 1000 && sent < data.size(); ++n) {
    const auto step = session.writePlain(data.data() + sent, data.size() - sent);
    sent += step.bytes;
    if (!flush(session, socket) || step.state == State::Failed) return false;
    if (step.state == State::NeedInput && !fill(session, socket)) return false;
  }
  return sent == data.size();
}
std::string readMessage(Session &session, Socket socket, size_t maximum) {
  std::string result;
  std::array<char, 256> buffer{};
  for (unsigned n = 0; n < 1000 && result.size() < maximum; ++n) {
    const auto step = session.readPlain(buffer.data(), std::min(buffer.size(), maximum - result.size()));
    if (!flush(session, socket) || step.state == State::Failed || step.state == State::Closed) return {};
    result.append(buffer.data(), step.bytes);
    if (step.state == State::NeedInput && !fill(session, socket)) return {};
  }
  return result;
}

void loopback(const std::shared_ptr<Context> &clientContext,
              const std::shared_ptr<Context> &serverContext) {
  SocketOwner listener{::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  if (listener.socket == invalidSocket ||
      ::bind(listener.socket, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0 ||
      ::listen(listener.socket, 4) != 0) { check(false, "TLS loopback listener"); return; }
  SockLen size = sizeof(address);
  getsockname(listener.socket, reinterpret_cast<sockaddr *>(&address), &size);
  std::atomic<bool> serverOk{false};
  std::thread thread([&] {
    SocketOwner accepted{::accept(listener.socket, nullptr, nullptr)};
    if (accepted.socket == invalidSocket) return;
    timeout(accepted.socket);
    Session server(serverContext);
    if (!handshake(server, accepted.socket) || readMessage(server, accepted.socket, 4) != "ping" ||
        !write(server, accepted.socket, "pong")) return;
    for (unsigned n = 0; n < 100; ++n) {
      const auto step = server.closeNotify();
      if (!flush(server, accepted.socket) || step.state == State::Failed) return;
      if (step.state == State::Closed) { serverOk = true; return; }
    }
  });
  SocketOwner connected{::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
  timeout(connected.socket);
  const bool connection = ::connect(connected.socket, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0;
  if (connection) {
    Session client(clientContext, "localhost");
    check(handshake(client, connected.socket), "real TCP TLS handshake");
    check(write(client, connected.socket, "ping"), "real TCP TLS write");
    check(readMessage(client, connected.socket, 4) == "pong", "real TCP TLS authenticated response");
  } else check(false, "real TCP connection");
  thread.join();
  check(serverOk.load(), "real TLS server request/reply and close");
}

struct ClientApi {
  const char *name;
  void *(*connect)(const void *, int64_t, int64_t, int64_t, int64_t *) noexcept;
  int64_t (*send)(void *, const void *, int64_t, int64_t *) noexcept;
  void *(*recv)(void *, int64_t, int64_t *) noexcept;
  void (*close)(void *) noexcept;
  const void *(*subject)(void *) noexcept;
  int64_t (*live)() noexcept;
  int64_t (*storage)() noexcept;
  void (*setTimeout)(void *, int64_t) noexcept;
  void (*setDeadline)(void *, int64_t) noexcept;
};
const ClientApi portableApi{"portable", thesis_portable_tls_connect, thesis_portable_tls_send,
  thesis_portable_tls_recv, thesis_portable_tls_close, thesis_portable_tls_peer_subject,
  thesis_portable_tls_live_connections, thesis_portable_tls_live_storage,
  thesis_portable_tls_set_recv_timeout_ms, thesis_portable_tls_set_deadline_ms};
const ClientApi nativeApi{"native", thesis_tls_connect_timeout, thesis_tls_send,
  thesis_tls_recv, thesis_tls_close, thesis_tls_peer_subject, thesis_tls_live_connections,
  thesis_tls_live_storage, thesis_tls_set_recv_timeout_ms, thesis_tls_set_deadline_ms};

struct TestRoots {
  bool existed;
  std::string saved;
  TestRoots() : existed(std::getenv("THESIS_TLS_CA_FILE") != nullptr),
      saved(existed ? std::getenv("THESIS_TLS_CA_FILE") : "") {
#ifdef _WIN32
    _putenv_s("THESIS_TLS_CA_FILE", "fixtures/tls/service-ca.pem");
#else
    setenv("THESIS_TLS_CA_FILE", "fixtures/tls/service-ca.pem", 1);
#endif
  }
  ~TestRoots() {
#ifdef _WIN32
    _putenv_s("THESIS_TLS_CA_FILE", existed ? saved.c_str() : "");
#else
    if (existed) setenv("THESIS_TLS_CA_FILE", saved.c_str(), 1);
    else unsetenv("THESIS_TLS_CA_FILE");
#endif
  }
};

void clientChurn(const std::shared_ptr<Context> &serverContext, const ClientApi &api,
                 bool expectedFailure) {
  TestRoots roots;
  constexpr unsigned count = 12;
  const auto objects = thesis_live_objects();
  const auto controls = api.storage();
  SocketOwner listener{::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (listener.socket == invalidSocket ||
      ::bind(listener.socket, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) ||
      ::listen(listener.socket, 32)) { check(false, "TLS churn listener"); return; }
  SockLen size = sizeof(address);
  getsockname(listener.socket, reinterpret_cast<sockaddr *>(&address), &size);
  std::atomic<unsigned> passed{0};
  std::thread accepting([&] {
    std::vector<std::thread> workers;
    for (unsigned i = 0; i < count; ++i) {
      const Socket socket = ::accept(listener.socket, nullptr, nullptr);
      if (socket == invalidSocket) break;
      workers.emplace_back([&, socket] {
        SocketOwner peer{socket};
        timeout(socket);
        Session session(serverContext);
        if (!handshake(session, socket)) return;
        if (expectedFailure) { (void)readMessage(session, socket, 4); return; }
        if (readMessage(session, socket, 4) != "ping" || !write(session, socket, "pong")) return;
        for (unsigned n = 0; n < 100; ++n) {
          const auto step = session.closeNotify();
          if (!flush(session, socket) || step.state == State::Failed || step.state == State::Closed) break;
        }
      });
    }
    for (auto &thread : workers) thread.join();
  });
  std::vector<std::thread> clients;
  for (unsigned i = 0; i < count; ++i) clients.emplace_back([&] {
    void *host = const_cast<void *>(thesis_text_from_utf8("localhost", 9));
    int64_t error = -1;
    void *connection = api.connect(host, ntohs(address.sin_port), 1, 5000, &error);
    thesis_release(host);
    if (expectedFailure) {
      if (!connection && error == 1) passed.fetch_add(1);
      if (connection) api.close(connection);
      return;
    }
    if (!connection) return;
    if (api.send(connection, "ping", 4, &error) == 4) {
      void *response = api.recv(connection, 64, &error);
      if (response && error == -1 && thesis_bytes_length(response) == 4 &&
          std::string(thesis_bytes_data(response), 4) == "pong") passed.fetch_add(1);
      thesis_release(response);
    }
    api.close(connection);
    api.close(connection);
  });
  for (auto &thread : clients) thread.join();
  accepting.join();
  check(passed == count, expectedFailure ? "concurrent expired TLS construction fails closed" : "concurrent TLS construction/request churn");
  check(api.live() == 0 && api.storage() == controls, "TLS churn reclaims all native controls");
  thesis_drain();
  check(thesis_live_objects() == objects, "TLS churn restores RC object baseline");
  std::printf("TLS churn: %s %s %u/%u, live=%lld storage=%lld\n", api.name,
              expectedFailure ? "expired" : "valid", passed.load(), count,
              static_cast<long long>(api.live()), static_cast<long long>(api.storage()));
}

void closeDuringRead(const std::shared_ptr<Context> &serverContext, const ClientApi &api) {
  TestRoots roots;
  SocketOwner listener{::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (listener.socket == invalidSocket ||
      ::bind(listener.socket, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) ||
      ::listen(listener.socket, 1)) { check(false, "busy TLS close listener"); return; }
  SockLen size = sizeof(address);
  getsockname(listener.socket, reinterpret_cast<sockaddr *>(&address), &size);
  std::mutex mutex;
  std::condition_variable cv;
  bool releaseServer = false;
  std::thread server([&] {
    SocketOwner peer{::accept(listener.socket, nullptr, nullptr)};
    if (peer.socket == invalidSocket) return;
    timeout(peer.socket);
    Session session(serverContext);
    if (!handshake(session, peer.socket) || readMessage(session, peer.socket, 4) != "ping") return;
    std::unique_lock<std::mutex> lock(mutex);
    cv.wait_for(lock, std::chrono::seconds(5), [&] { return releaseServer; });
  });
  void *host = const_cast<void *>(thesis_text_from_utf8("localhost", 9));
  int64_t error = -1;
  void *connection = api.connect(host, ntohs(address.sin_port), 1, 5000, &error);
  thesis_release(host);
  check(connection && error == -1, "busy-close TLS setup");
  if (connection) {
    check(api.send(connection, "ping", 4, &error) == 4, "busy-close request sent");
    std::atomic<bool> readerStarted{false}, readerDone{false}, readerFailed{false}, stopSetters{false};
    const auto waiters = thesis_io_waiters();
    std::thread reader([&] {
      readerStarted = true;
      int64_t code = -1;
      void *value = api.recv(connection, 64, &code);
      readerFailed = value == nullptr && code != -1;
      thesis_release(value);
      readerDone = true;
    });
    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (std::chrono::steady_clock::now() < readyDeadline &&
           (!readerStarted || (thesis::io::enabled() && thesis_io_waiters() <= waiters)))
      std::this_thread::yield();
    std::vector<std::thread> setters;
    for (unsigned i = 0; i < 4; ++i) setters.emplace_back([&] {
      while (!stopSetters.load()) {
        api.setTimeout(connection, 5000);
        api.setDeadline(connection, 5000);
        std::this_thread::yield();
      }
    });
    api.close(connection);
    stopSetters = true;
    for (auto &thread : setters) thread.join();
    const auto closeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!readerDone && std::chrono::steady_clock::now() < closeDeadline) std::this_thread::yield();
    check(readerDone && readerFailed, "close cancels active TLS read before peer shutdown");
    {
      std::lock_guard<std::mutex> lock(mutex);
      releaseServer = true;
    }
    cv.notify_one();
    reader.join();
    check(api.live() == 0 && api.storage() == 0, "busy-close leases release native state");
  } else {
    std::lock_guard<std::mutex> lock(mutex);
    releaseServer = true;
    cv.notify_one();
  }
  server.join();
}

void clientConversation(const std::shared_ptr<Context> &serverContext, const ClientApi &api,
                        bool fragmented = false) {
  std::printf("client adapter: %s%s\n", api.name, fragmented ? " / one-byte TCP flight" : "");
  const char *previous = std::getenv("THESIS_TLS_CA_FILE");
  const bool existed = previous != nullptr;
  const std::string saved = previous ? previous : "";
#ifdef _WIN32
  _putenv_s("THESIS_TLS_CA_FILE", "fixtures/tls/service-ca.pem");
#else
  setenv("THESIS_TLS_CA_FILE", "fixtures/tls/service-ca.pem", 1);
#endif
  const auto baseline = thesis_live_objects();
  SocketOwner listener{::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (listener.socket == invalidSocket ||
      ::bind(listener.socket, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) ||
      ::listen(listener.socket, 1)) { check(false, "portable TLS client listener"); return; }
  SockLen size = sizeof(address);
  getsockname(listener.socket, reinterpret_cast<sockaddr *>(&address), &size);
  std::atomic<bool> serverOk{false};
  std::thread thread([&] {
    SocketOwner peer{::accept(listener.socket, nullptr, nullptr)};
    if (peer.socket == invalidSocket) return;
    timeout(peer.socket);
    const int nodelay = 1;
    setsockopt(peer.socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&nodelay), sizeof(nodelay));
    Session session(serverContext);
    if (!handshake(session, peer.socket, fragmented) || readMessage(session, peer.socket, 4) != "ping" ||
        !write(session, peer.socket, "pong")) return;
    for (unsigned i = 0; i < 100; ++i) {
      const auto step = session.closeNotify();
      if (!flush(session, peer.socket) || step.state == State::Failed) return;
      if (step.state == State::Closed) { serverOk = true; return; }
    }
  });
  void *host = const_cast<void *>(thesis_text_from_utf8("localhost", 9));
  int64_t error = -1;
  void *connection = api.connect(host, ntohs(address.sin_port), 1, 5000, &error);
  thesis_release(host);
  check(connection && error == -1, "portable TLS client authenticates explicit roots");
  if (connection) {
    const void *subject = api.subject(connection);
    check(subject != nullptr, "portable peer subject");
    thesis_release(const_cast<void *>(subject));
    check(api.send(connection, "ping", 4, &error) == 4 && error == -1,
          "portable client encrypted request");
    void *response = api.recv(connection, 4096, &error);
    check(response && error == -1 && thesis_bytes_length(response) == 4 &&
        std::string(thesis_bytes_data(response), 4) == "pong", "portable client authenticated reply");
    thesis_release(response);
    void *eof = api.recv(connection, 4096, &error);
    check(eof && error == -1 && thesis_bytes_length(eof) == 0, "portable client authenticated EOF");
    thesis_release(eof);
    api.close(connection);
    api.close(connection);
    check(api.recv(connection, 1, &error) == nullptr && error == 4,
          "portable stale token rejected");
  }
  thread.join();
  check(serverOk, "portable client real service conversation");
  check(api.live() == 0, "portable TLS control reclaimed");
#ifdef _WIN32
  _putenv_s("THESIS_TLS_CA_FILE", "fixtures/tls/missing-root-file.pem");
#else
  setenv("THESIS_TLS_CA_FILE", "fixtures/tls/missing-root-file.pem", 1);
#endif
  host = const_cast<void *>(thesis_text_from_utf8("localhost", 9));
  check(api.connect(host, ntohs(address.sin_port), 1, 100, &error) == nullptr && error == 1,
        "missing explicit roots fail closed rather than falling back to cache");
  thesis_release(host);
  thesis_drain();
  check(thesis_live_objects() == baseline, "portable client restores RC baseline");
#ifdef _WIN32
  _putenv_s("THESIS_TLS_CA_FILE", existed ? saved.c_str() : "");
#else
  if (existed) setenv("THESIS_TLS_CA_FILE", saved.c_str(), 1);
  else unsetenv("THESIS_TLS_CA_FILE");
#endif
}

int serveProbe(const std::shared_ptr<Context> &context, bool notify) {
  SocketOwner listener{::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (listener.socket == invalidSocket ||
      ::bind(listener.socket, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) ||
      ::listen(listener.socket, 1)) return 1;
  SockLen size = sizeof(address);
  if (getsockname(listener.socket, reinterpret_cast<sockaddr *>(&address), &size)) return 1;
  std::printf("TLS_PROBE_PORT %u\n", static_cast<unsigned>(ntohs(address.sin_port)));
  std::fflush(stdout);
  SocketOwner peer{::accept(listener.socket, nullptr, nullptr)};
  if (peer.socket == invalidSocket) return 1;
  timeout(peer.socket);
  Session session(context);
  if (!handshake(session, peer.socket) || readMessage(session, peer.socket, 5) != "hello" ||
      !write(session, peer.socket, "world")) return 1;
  if (!notify) return 0; // Deliberate bare TCP EOF control for independent clients.
  for (unsigned i = 0; i < 100; ++i) {
    const auto step = session.closeNotify();
    if (!flush(session, peer.socket) || step.state == State::Failed) return 1;
    if (step.state == State::Closed) return 0;
  }
  return 1;
}
}

int main(int argc, char **argv) {
#ifdef _WIN32
  WSADATA winsock{};
  if (WSAStartup(MAKEWORD(2, 2), &winsock)) return 1;
#endif
  try {
    const auto cert = read("fixtures/tls/service-cert.pem");
    const auto key = read("fixtures/tls/service-key.pem");
    const auto roots = read("fixtures/tls/service-ca.pem");
    const auto wrongRoots = read("fixtures/tls/service-wrong-ca.pem");
    auto client = Context::client(roots);
    auto server = Context::server(cert, key);
    if (argc == 2 && (std::string_view(argv[1]) == "--serve-probe" ||
                     std::string_view(argv[1]) == "--serve-truncated-probe"))
      return serveProbe(server, std::string_view(argv[1]) == "--serve-probe");
    memorySessions(client, server);
    authentication(cert, key, roots, wrongRoots);
    try { auto wrong = Context::server(cert, read("fixtures/tls/service-wrong-key.pem"));
      (void)wrong; check(false, "mismatched identity key rejected"); }
    catch (const std::invalid_argument &) {}
    loopback(client, server);
    clientConversation(server, portableApi);
    clientConversation(server, portableApi, true);
    clientConversation(server, nativeApi);
    clientConversation(server, nativeApi, true);
    clientChurn(server, portableApi, false);
    clientChurn(server, nativeApi, false);
    auto expired = Context::server(read("fixtures/tls/service-expired-cert.pem"), key);
    clientChurn(expired, portableApi, true);
    clientChurn(expired, nativeApi, true);
    closeDuringRead(server, portableApi);
    closeDuringRead(server, nativeApi);
    std::atomic<int> passed{0};
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < 4; ++i) threads.emplace_back([&] {
      Session c(client, "localhost"), s(server);
      if (connect(c, s)) passed.fetch_add(1);
    });
    for (auto &thread : threads) thread.join();
    check(passed == 4, "shared context concurrent handshakes");
  } catch (const std::exception &error) { ++failures; std::printf("TLS exception: %s\n", error.what()); }
  check(thesis::tls::liveSessions() == 0, "TLS sessions released to baseline");
#ifdef _WIN32
  WSACleanup();
#endif
  if (!failures) std::puts("TLS engine contracts passed");
  return failures ? 1 : 0;
}
