#include "tls_client_portable.h"
#include "tls_client_registry.h"
#include "tls_engine.h"
#include "bytes.h"
#include "memory.h"
#include "net.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <mbedtls/base64.h>
#endif

namespace {
using namespace thesis::tls;
using Clock = std::chrono::steady_clock;
constexpr int64_t kSuccess = -1, kHandshake = 0, kAuthentication = 1,
                  kSend = 2, kRecv = 3, kClosed = 4, kMemory = 6;

int64_t failure(int64_t *error, int64_t code) noexcept { if (error) *error = code; return -1; }
void *failurePointer(int64_t *error, int64_t code) noexcept { failure(error, code); return nullptr; }

std::string rootFile(const std::string &path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::invalid_argument("TLS trust root file is unavailable");
  std::string pem;
  std::array<char, 8192> buffer{};
  while (file.read(buffer.data(), buffer.size()) || file.gcount()) {
    if (pem.size() + static_cast<size_t>(file.gcount()) > 16 * 1024 * 1024)
      throw std::invalid_argument("TLS trust root file exceeds budget");
    pem.append(buffer.data(), static_cast<size_t>(file.gcount()));
  }
  if (!file.eof() || pem.empty()) throw std::invalid_argument("TLS trust roots are empty or unreadable");
  return pem;
}

#ifdef __APPLE__
std::string appleRoots() {
  struct Owned {
    CFTypeRef value;
    ~Owned() { if (value) CFRelease(value); }
  };
  CFArrayRef anchors = nullptr;
  if (SecTrustCopyAnchorCertificates(&anchors) != errSecSuccess || !anchors)
    throw std::invalid_argument("system TLS anchors are unavailable");
  Owned owned{anchors};
  std::string pem;
  for (CFIndex i = 0; i < CFArrayGetCount(anchors); ++i) {
    auto certificate = static_cast<SecCertificateRef>(const_cast<void *>(CFArrayGetValueAtIndex(anchors, i)));
    CFDataRef data = SecCertificateCopyData(certificate);
    Owned certificateData{data};
    if (!data) continue;
    size_t needed = 0;
    mbedtls_base64_encode(nullptr, 0, &needed, CFDataGetBytePtr(data), static_cast<size_t>(CFDataGetLength(data)));
    if (needed > 1024 * 1024 || pem.size() + needed + 64 > 16 * 1024 * 1024)
      throw std::invalid_argument("system TLS anchors exceed budget");
    std::vector<unsigned char> encoded(needed + 1);
    if (mbedtls_base64_encode(encoded.data(), encoded.size(), &needed, CFDataGetBytePtr(data),
                              static_cast<size_t>(CFDataGetLength(data))))
      throw std::invalid_argument("system TLS anchor encoding failed");
    pem += "-----BEGIN CERTIFICATE-----\n";
    pem.append(reinterpret_cast<const char *>(encoded.data()), needed);
    pem += "\n-----END CERTIFICATE-----\n";
  }
  return pem;
}
#endif

std::shared_ptr<Context> systemContext() {
  std::string path;
  if (const char *configured = std::getenv("THESIS_TLS_CA_FILE")) {
    if (!*configured) throw std::invalid_argument("explicit TLS trust file is empty");
    path = configured;
  } else if (const char *configured = std::getenv("SSL_CERT_FILE")) {
    if (!*configured) throw std::invalid_argument("explicit TLS trust file is empty");
    path = configured;
  } else {
    for (const char *candidate : {"/etc/ssl/certs/ca-certificates.crt",
                                 "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/cert.pem"}) {
      std::error_code error;
      if (std::filesystem::is_regular_file(candidate, error)) { path = candidate; break; }
    }
  }
  std::error_code error;
  const auto modified = path.empty() ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(path, error);
  if (error) throw std::invalid_argument("TLS trust file metadata unavailable");
  static std::mutex mutex;
  static std::shared_ptr<Context> cached;
  static std::string cachedPath;
  static std::filesystem::file_time_type cachedModified{};
  static Clock::time_point refreshed{};
  std::lock_guard<std::mutex> lock(mutex);
  if (cached && path == cachedPath && modified == cachedModified &&
      Clock::now() - refreshed < std::chrono::minutes(5)) return cached;
  std::string roots;
  if (!path.empty()) roots = rootFile(path);
#ifdef __APPLE__
  else roots = appleRoots();
#endif
  if (roots.empty()) throw std::invalid_argument("no system TLS trust anchors available");
  auto replacement = Context::client(roots); // Full chain and hostname checks remain on.
  cached = replacement;
  cachedPath = path;
  cachedModified = modified;
  refreshed = Clock::now();
  return replacement;
}

std::atomic<int64_t> storage{0};
struct Connection {
  Connection() { storage.fetch_add(1, std::memory_order_relaxed); }
  std::atomic<bool> closed{false};
  std::atomic_flag busy = ATOMIC_FLAG_INIT;
  void *socket = nullptr;
  std::unique_ptr<Session> session;
  uint64_t handshakeBytes = 0;
  bool handshakeDone = false;
  ~Connection() {
    if (socket) thesis_net_close_raw(nullptr, socket);
    storage.fetch_sub(1, std::memory_order_relaxed);
  }
};
// Fixed process metadata only. Connection entries are removed by close; do not
// run asynchronous socket cleanup from a late static-object destructor.
auto &connections = *new thesis::tls_client::Registry<Connection>;
using Operation = thesis::tls_client::Operation<Connection>;

bool flush(Connection &connection) {
  std::array<char, 64 * 1024> output{};
  while (const auto length = connection.session->drainEncrypted(output.data(), output.size())) {
    void *bytes = thesis_bytes_from_raw(output.data(), static_cast<int64_t>(length));
    int64_t error = -1;
    const auto sent = thesis_net_send_raw(nullptr, connection.socket, bytes, &error);
    thesis_release(bytes);
    if (sent != static_cast<int64_t>(length) || error != kSuccess) return false;
  }
  return true;
}
bool fill(Connection &connection) {
  int64_t error = -1;
  void *bytes = thesis_net_recv_raw(nullptr, connection.socket, 64 * 1024, &error);
  if (!bytes) return false;
  const auto length = thesis_bytes_length(bytes);
  if (!connection.handshakeDone && length > 0) {
    connection.handshakeBytes += static_cast<uint64_t>(length);
    if (connection.handshakeBytes > 1024 * 1024) { thesis_release(bytes); return false; }
  }
  const bool result = length > 0 && connection.session->feedEncrypted(thesis_bytes_data(bytes),
                                                                      static_cast<size_t>(length));
  thesis_release(bytes);
  if (!length) connection.session->endOfInput();
  return result;
}

template <class F> void *pointerBoundary(int64_t *error, F operation, int64_t defaultError) noexcept {
  if (error) *error = kSuccess;
  try { return operation(); }
  catch (const std::bad_alloc &) { return failurePointer(error, kMemory); }
  catch (...) { return failurePointer(error, defaultError); }
}
}

extern "C" void *thesis_portable_tls_connect(const void *host, int64_t port, int64_t,
                                              int64_t timeoutMs, int64_t *error) noexcept {
  return pointerBoundary(error, [&]() -> void * {
    if (!host || port <= 0 || port > 65535 || timeoutMs < 0)
      return failurePointer(error, kHandshake);
    const std::string hostname(thesis_text_data(host), static_cast<size_t>(thesis_text_byte_length(host)));
    if (hostname.empty() || hostname.size() > 253 || hostname.find('\0') != std::string::npos)
      return failurePointer(error, kHandshake);
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs ? timeoutMs : 30000);
    std::shared_ptr<Context> context;
    try { context = systemContext(); }
    catch (...) { return failurePointer(error, kAuthentication); }
    auto owned = std::make_shared<Connection>();
    owned->session = std::make_unique<Session>(std::move(context), hostname);
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
    if (remaining <= 0) return failurePointer(error, kHandshake);
    int64_t netError = -1;
    owned->socket = thesis_net_connect_timeout_raw(nullptr, host, port, remaining, &netError);
    if (!owned->socket) return failurePointer(error, kHandshake);
    while (Clock::now() < deadline) {
      if (Clock::now() >= deadline) return failurePointer(error, kHandshake);
      const auto step = owned->session->handshake();
      if (!flush(*owned)) return failurePointer(error, kHandshake);
      if (step.state == State::Failed)
        return failurePointer(error, step.error == Error::Authentication ? kAuthentication : kHandshake);
      if (step.state == State::Ready) {
        owned->handshakeDone = true;
        if (!timeoutMs) thesis_net_set_deadline_ms(owned->socket, 0);
        return connections.publish(std::move(owned));
      }
      if (step.state == State::NeedInput && !fill(*owned)) return failurePointer(error, kHandshake);
    }
    return failurePointer(error, kHandshake);
  }, kHandshake);
}

extern "C" int64_t thesis_portable_tls_send(void *handle, const void *input, int64_t length,
                                            int64_t *error) noexcept {
  if (error) *error = kSuccess;
  try {
    Operation operation(connections.get(handle));
    if (!operation) return failure(error, kClosed);
    if (length < 0 || length > 16 * 1024 * 1024 || (length && !input)) return failure(error, kSend);
    auto &connection = *operation.get();
    size_t position = 0;
    const auto *data = static_cast<const char *>(input);
    while (position < static_cast<size_t>(length)) {
      if (connection.closed.load(std::memory_order_acquire)) return failure(error, kClosed);
      const auto step = connection.session->writePlain(data + position, static_cast<size_t>(length) - position);
      position += step.bytes;
      if (!flush(connection) || step.state == State::Failed || step.state == State::Closed) return failure(error, kSend);
      if (step.state == State::NeedInput && !fill(connection)) return failure(error, kSend);
    }
    return length;
  } catch (const std::bad_alloc &) { return failure(error, kMemory); }
  catch (...) { return failure(error, kSend); }
}
extern "C" void *thesis_portable_tls_recv(void *handle, int64_t maximum, int64_t *error) noexcept {
  return pointerBoundary(error, [&]() -> void * {
    Operation operation(connections.get(handle));
    if (!operation) return failurePointer(error, kClosed);
    if (maximum <= 0) return failurePointer(error, kRecv);
    auto &connection = *operation.get();
    std::vector<char> output(static_cast<size_t>(std::min<int64_t>(maximum, 16 * 1024 * 1024)));
    for (;;) {
      if (connection.closed.load(std::memory_order_acquire)) return failurePointer(error, kClosed);
      const auto step = connection.session->readPlain(output.data(), output.size());
      if (!flush(connection) || step.state == State::Failed) return failurePointer(error, kRecv);
      if (step.bytes) return thesis_bytes_from_raw(output.data(), static_cast<int64_t>(step.bytes));
      if (step.state == State::Closed) return thesis_bytes_from_raw(nullptr, 0);
      if (step.state == State::NeedInput && !fill(connection)) return failurePointer(error, kRecv);
    }
  }, kRecv);
}
extern "C" void thesis_portable_tls_close(void *handle) noexcept {
  try {
    auto owned = connections.remove(handle);
    if (!owned || owned->closed.exchange(true, std::memory_order_acq_rel)) return;
    Operation operation(owned, true);
    if (operation) {
      thesis_net_set_deadline_ms(owned->socket, 500);
      for (unsigned i = 0; i < 256; ++i) {
        const auto step = owned->session->closeNotify();
        if (!flush(*owned) || step.state == State::Failed || step.state == State::Closed || step.state == State::NeedInput) break;
      }
    }
    if (owned->socket) thesis_net_close_raw(nullptr, owned->socket);
  } catch (...) {}
}
extern "C" const void *thesis_portable_tls_peer_subject(void *handle) noexcept {
  try {
    Operation operation(connections.get(handle));
    if (!operation) return nullptr;
    const auto subject = operation.get()->session->peerSubject();
    return subject.empty() ? nullptr : thesis_text_from_utf8(subject.data(), static_cast<int64_t>(subject.size()));
  } catch (...) { return nullptr; }
}
extern "C" void thesis_portable_tls_set_recv_timeout_ms(void *handle, int64_t ms) noexcept {
  try {
    auto connection = connections.get(handle);
    if (connection && !connection->closed && connection->socket) thesis_net_set_recv_timeout_ms(connection->socket, ms);
  } catch (...) {}
}
extern "C" void thesis_portable_tls_set_deadline_ms(void *handle, int64_t ms) noexcept {
  try {
    auto connection = connections.get(handle);
    if (connection && !connection->closed && connection->socket) thesis_net_set_deadline_ms(connection->socket, ms);
  } catch (...) {}
}
extern "C" int64_t thesis_portable_tls_live_connections() noexcept {
  try { return connections.size(); } catch (...) { return -1; }
}
extern "C" int64_t thesis_portable_tls_live_storage() noexcept {
  return storage.load(std::memory_order_relaxed);
}
