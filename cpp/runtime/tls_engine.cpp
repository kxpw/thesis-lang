#include "tls_engine.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/ssl.h>
#include <mbedtls/ssl_ciphersuites.h>
#include <mbedtls/threading.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

#ifdef _MSC_VER
// The embedded AOT object must carry its OS entropy dependency as well.
#pragma comment(lib, "bcrypt.lib")
#endif

namespace thesis::tls {
namespace {
std::atomic<int64_t> sessions{0};
void mutexInit(mbedtls_threading_mutex_t *mutex) noexcept {
  try { mutex->opaque = new std::mutex; } catch (...) { mutex->opaque = nullptr; }
}
void mutexFree(mbedtls_threading_mutex_t *mutex) noexcept {
  delete static_cast<std::mutex *>(mutex->opaque);
  mutex->opaque = nullptr;
}
int mutexLock(mbedtls_threading_mutex_t *mutex) noexcept {
  if (!mutex || !mutex->opaque) return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
  try { static_cast<std::mutex *>(mutex->opaque)->lock(); return 0; }
  catch (...) { return MBEDTLS_ERR_THREADING_MUTEX_ERROR; }
}
int mutexUnlock(mbedtls_threading_mutex_t *mutex) noexcept {
  if (!mutex || !mutex->opaque) return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
  try { static_cast<std::mutex *>(mutex->opaque)->unlock(); return 0; }
  catch (...) { return MBEDTLS_ERR_THREADING_MUTEX_ERROR; }
}
void initialize() {
  static const bool ready = [] {
    mbedtls_threading_set_alt(mutexInit, mutexFree, mutexLock, mutexUnlock);
    return psa_crypto_init() == PSA_SUCCESS;
  }();
  if (!ready) throw std::runtime_error("TLS provider initialization failed");
}
void require(int status, const char *operation) {
  if (status != 0) throw std::invalid_argument(std::string(operation) + " failed: " + std::to_string(status));
}
const int kCiphers[] = {
  MBEDTLS_TLS1_3_AES_128_GCM_SHA256,
  MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
  MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
  MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
  MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
  MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
  MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
  MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
  MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384, 0
};
struct WipedPem {
  std::vector<unsigned char> bytes;
  explicit WipedPem(std::string_view pem) : bytes(pem.begin(), pem.end()) { bytes.push_back(0); }
  ~WipedPem() { mbedtls_platform_zeroize(bytes.data(), bytes.size()); }
};
}

struct Context::Impl {
  mbedtls_entropy_context entropy;
  mbedtls_ctr_drbg_context random;
  mbedtls_ssl_config config;
  mbedtls_x509_crt certificates;
  mbedtls_pk_context key;
  bool server = false;
  Impl() {
    initialize();
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&random);
    mbedtls_ssl_config_init(&config);
    mbedtls_x509_crt_init(&certificates);
    mbedtls_pk_init(&key);
  }
  ~Impl() {
    mbedtls_ssl_config_free(&config);
    mbedtls_pk_free(&key);
    mbedtls_x509_crt_free(&certificates);
    mbedtls_ctr_drbg_free(&random);
    mbedtls_entropy_free(&entropy);
  }
  void setup(bool isServer) {
    server = isServer;
    constexpr unsigned char personalization[] = "thesis-tls-service";
    require(mbedtls_ctr_drbg_seed(&random, mbedtls_entropy_func, &entropy,
                                   personalization, sizeof(personalization) - 1), "TLS RNG seed");
    require(mbedtls_ssl_config_defaults(&config, server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
                                         MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT), "TLS configuration");
    mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &random);
    mbedtls_ssl_conf_min_tls_version(&config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&config, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_ciphersuites(&config, kCiphers);
    mbedtls_ssl_conf_authmode(&config, server ? MBEDTLS_SSL_VERIFY_NONE : MBEDTLS_SSL_VERIFY_REQUIRED);
    static const char *protocols[] = {"http/1.1", nullptr};
    require(mbedtls_ssl_conf_alpn_protocols(&config, protocols), "TLS ALPN");
  }
};

Context::Context() : impl_(std::make_unique<Impl>()) {}
Context::~Context() = default;
std::shared_ptr<Context> Context::server(std::string_view certificatePem, std::string_view privateKeyPem) {
  if (certificatePem.empty() || privateKeyPem.empty() || certificatePem.size() > 1024 * 1024 ||
      privateKeyPem.size() > 1024 * 1024) throw std::invalid_argument("TLS certificate/key is empty or too large");
  auto context = std::shared_ptr<Context>(new Context);
  auto &s = *context->impl_;
  s.setup(true);
  WipedPem cert(certificatePem), key(privateKeyPem);
  require(mbedtls_x509_crt_parse(&s.certificates, cert.bytes.data(), cert.bytes.size()), "TLS certificate");
  require(mbedtls_pk_parse_key(&s.key, key.bytes.data(), key.bytes.size(), nullptr, 0,
                               mbedtls_ctr_drbg_random, &s.random), "TLS private key");
  require(mbedtls_pk_check_pair(&s.certificates.pk, &s.key, mbedtls_ctr_drbg_random, &s.random), "TLS key pair");
  require(mbedtls_ssl_conf_own_cert(&s.config, &s.certificates, &s.key), "TLS identity");
  return context;
}
std::shared_ptr<Context> Context::client(std::string_view rootsPem) {
  if (rootsPem.empty() || rootsPem.size() > 16 * 1024 * 1024)
    throw std::invalid_argument("TLS trust roots are required and bounded");
  auto context = std::shared_ptr<Context>(new Context);
  auto &s = *context->impl_;
  s.setup(false);
  WipedPem roots(rootsPem);
  require(mbedtls_x509_crt_parse(&s.certificates, roots.bytes.data(), roots.bytes.size()), "TLS trust roots");
  mbedtls_ssl_conf_ca_chain(&s.config, &s.certificates, nullptr);
  return context;
}

struct Session::Impl {
  std::shared_ptr<Context> context;
  mbedtls_ssl_context ssl;
  std::vector<unsigned char> input, output;
  size_t inputPosition = 0, outputPosition = 0, maximum;
  bool eof = false, ready = false, failed = false, closing = false, closed = false;
  bool retryWrite = false;
  const void *writePointer = nullptr;
  size_t writeLength = 0;
  explicit Impl(std::shared_ptr<Context> c, size_t limit) : context(std::move(c)), maximum(limit) {
    mbedtls_ssl_init(&ssl);
  }
  ~Impl() { mbedtls_ssl_free(&ssl); }
  static int send(void *opaque, const unsigned char *bytes, size_t length) noexcept {
    auto &s = *static_cast<Impl *>(opaque);
    const size_t pending = s.output.size() - s.outputPosition;
    if (pending == s.maximum) return MBEDTLS_ERR_SSL_WANT_WRITE;
    const size_t count = std::min(length, s.maximum - pending);
    try {
      if (s.outputPosition) {
        s.output.erase(s.output.begin(), s.output.begin() + s.outputPosition);
        s.outputPosition = 0;
      }
      s.output.insert(s.output.end(), bytes, bytes + count);
      return static_cast<int>(count);
    } catch (...) { return MBEDTLS_ERR_SSL_ALLOC_FAILED; }
  }
  static int receive(void *opaque, unsigned char *bytes, size_t length) noexcept {
    auto &s = *static_cast<Impl *>(opaque);
    const size_t count = std::min(length, s.input.size() - s.inputPosition);
    if (!count) return s.eof ? 0 : MBEDTLS_ERR_SSL_WANT_READ;
    std::memcpy(bytes, s.input.data() + s.inputPosition, count);
    s.inputPosition += count;
    if (s.inputPosition == s.input.size()) { s.input.clear(); s.inputPosition = 0; }
    return static_cast<int>(count);
  }
  Step fail(Error error) noexcept { failed = true; return {State::Failed, 0, error}; }
  Step classify(int result, bool read = false) noexcept {
    if (result == MBEDTLS_ERR_SSL_WANT_READ)
      return {output.size() > outputPosition ? State::NeedOutput : State::NeedInput, 0, Error::None};
    if (result == MBEDTLS_ERR_SSL_WANT_WRITE) return {State::NeedOutput, 0, Error::None};
    if (result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) { closed = true; return {State::Closed, 0, Error::None}; }
    if (result < 0) {
      if (result == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ||
          (mbedtls_ssl_get_peer_cert(&ssl) && mbedtls_ssl_get_verify_result(&ssl)))
        return fail(Error::Authentication);
      return fail(eof ? Error::UnexpectedEof : Error::Protocol);
    }
    if (read && result == 0) return fail(Error::UnexpectedEof);
    return {output.size() > outputPosition ? State::NeedOutput : State::Ready,
            static_cast<size_t>(result), Error::None};
  }
};

Session::Session(std::shared_ptr<Context> context, std::string_view clientHostname, size_t bufferLimit) {
  if (!context || bufferLimit < 1024 || bufferLimit > 16 * 1024 * 1024)
    throw std::invalid_argument("invalid TLS context/buffer limit");
  if (!context->impl_->server && (clientHostname.empty() || clientHostname.size() > 253 ||
      clientHostname.find('\0') != std::string_view::npos))
    throw std::invalid_argument("TLS client hostname is required");
  impl_ = std::make_unique<Impl>(std::move(context), bufferLimit);
  auto &s = *impl_;
  require(mbedtls_ssl_setup(&s.ssl, &s.context->impl_->config), "TLS session");
  if (!s.context->impl_->server) {
    const std::string host(clientHostname);
    require(mbedtls_ssl_set_hostname(&s.ssl, host.c_str()), "TLS hostname");
  }
  mbedtls_ssl_set_bio(&s.ssl, &s, Impl::send, Impl::receive, nullptr);
  sessions.fetch_add(1, std::memory_order_relaxed);
}
Session::~Session() { if (impl_) sessions.fetch_sub(1, std::memory_order_relaxed); }
Session::Session(Session &&) noexcept = default;
Session &Session::operator=(Session &&other) noexcept {
  if (this != &other) {
    if (impl_) sessions.fetch_sub(1, std::memory_order_relaxed);
    impl_ = std::move(other.impl_);
  }
  return *this;
}

bool Session::feedEncrypted(const void *bytes, size_t length) noexcept {
  if (!impl_ || impl_->failed || impl_->eof || impl_->closed || (length && !bytes)) return false;
  auto &s = *impl_;
  if (length > s.maximum - (s.input.size() - s.inputPosition)) return false;
  if (!length) return true;
  try {
    if (s.inputPosition) {
      s.input.erase(s.input.begin(), s.input.begin() + s.inputPosition);
      s.inputPosition = 0;
    }
    const auto *start = static_cast<const unsigned char *>(bytes);
    s.input.insert(s.input.end(), start, start + length);
    return true;
  } catch (...) { s.failed = true; return false; }
}
size_t Session::drainEncrypted(void *output, size_t capacity) noexcept {
  if (!impl_ || !output) return 0;
  auto &s = *impl_;
  const size_t count = std::min(capacity, s.output.size() - s.outputPosition);
  if (count) std::memcpy(output, s.output.data() + s.outputPosition, count);
  s.outputPosition += count;
  if (s.outputPosition == s.output.size()) { s.output.clear(); s.outputPosition = 0; }
  return count;
}
void Session::endOfInput() noexcept { if (impl_) impl_->eof = true; }
size_t Session::pendingEncrypted() const noexcept {
  return impl_ ? impl_->output.size() - impl_->outputPosition : 0;
}
Step Session::handshake() noexcept {
  if (!impl_ || impl_->failed || impl_->closed) return {State::Failed, 0, Error::InvalidState};
  auto &s = *impl_;
  if (s.ready) return {pendingEncrypted() ? State::NeedOutput : State::Ready, 0, Error::None};
  const int result = mbedtls_ssl_handshake(&s.ssl);
  if (result == 0) s.ready = true;
  return s.classify(result);
}
Step Session::readPlain(void *output, size_t capacity) noexcept {
  if (!impl_ || impl_->failed || !impl_->ready || !output || !capacity)
    return {State::Failed, 0, Error::InvalidState};
  if (impl_->closed) return {State::Closed, 0, Error::None};
  return impl_->classify(mbedtls_ssl_read(&impl_->ssl, static_cast<unsigned char *>(output), capacity), true);
}
Step Session::writePlain(const void *input, size_t length) noexcept {
  if (!impl_ || impl_->failed || !impl_->ready || impl_->closing || impl_->closed || (length && !input))
    return {State::Failed, 0, Error::InvalidState};
  if (!length) return {pendingEncrypted() ? State::NeedOutput : State::Ready, 0, Error::None};
  auto &s = *impl_;
  if (s.retryWrite && (input != s.writePointer || length != s.writeLength))
    return s.fail(Error::InvalidState);
  const int result = mbedtls_ssl_write(&s.ssl, static_cast<const unsigned char *>(input), length);
  s.retryWrite = result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE;
  s.writePointer = input;
  s.writeLength = length;
  return s.classify(result);
}
Step Session::closeNotify() noexcept {
  if (!impl_ || impl_->failed || !impl_->ready) return {State::Failed, 0, Error::InvalidState};
  auto &s = *impl_;
  if (s.closed) return {pendingEncrypted() ? State::NeedOutput : State::Closed, 0, Error::None};
  s.closing = true;
  const int result = mbedtls_ssl_close_notify(&s.ssl);
  if (result == 0) s.closed = true;
  const auto step = s.classify(result);
  if (step.state == State::Failed) return step;
  return {pendingEncrypted() ? State::NeedOutput : (s.closed ? State::Closed : step.state), 0, Error::None};
}
std::string Session::version() const { return impl_ && impl_->ready ? mbedtls_ssl_get_version(&impl_->ssl) : ""; }
std::string Session::cipher() const { return impl_ && impl_->ready ? mbedtls_ssl_get_ciphersuite(&impl_->ssl) : ""; }
std::string Session::peerSubject() const {
  if (!impl_ || !impl_->ready) return {};
  const auto *certificate = mbedtls_ssl_get_peer_cert(&impl_->ssl);
  if (!certificate) return {};
  char buffer[1024];
  const int count = mbedtls_x509_dn_gets(buffer, sizeof(buffer), &certificate->subject);
  return count > 0 ? std::string(buffer, static_cast<size_t>(count)) : std::string();
}
int64_t liveSessions() noexcept { return sessions.load(std::memory_order_relaxed); }
} // namespace thesis::tls
