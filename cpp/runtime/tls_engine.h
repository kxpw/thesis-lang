#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace thesis::tls {
/// Progress of an operation, independent of socket ownership and deadlines.
enum class State { NeedInput, NeedOutput, Ready, Closed, Failed };
/// Typed provider-independent failure classification.
enum class Error { None, Configuration, Authentication, Protocol, UnexpectedEof, ResourceLimit, InvalidState };
/// bytes > 0 means plaintext input consumed/output produced, even with NeedOutput.
/// bytes == 0 on NeedInput/NeedOutput means retry the original operation after I/O.
struct Step { State state = State::Failed; size_t bytes = 0; Error error = Error::None; };

/// Shared immutable TLS configuration. Replacing a shared_ptr enables certificate
/// rotation while existing sessions retain their original configuration.
class Context {
 public:
  /// Parse an explicit PEM certificate chain/key; mismatched keys are rejected.
  /// TLS 1.2/1.3 use authenticated AEAD suites; early data is disabled.
  static std::shared_ptr<Context> server(std::string_view certificatePem, std::string_view privateKeyPem);
  /// Explicit PEM trust roots are required; an empty root set is an error.
  static std::shared_ptr<Context> client(std::string_view rootsPem);
  ~Context();
  Context(const Context &) = delete;
  Context &operator=(const Context &) = delete;
 private:
  Context();
  struct Impl;
  std::unique_ptr<Impl> impl_;
  friend class Session;
};

/// One noncopyable TLS session. The caller owns socket operations, cancellation,
/// deadlines, and serialization of calls to this object. It never performs I/O.
class Session {
 public:
  /// Clients require a nonempty hostname for both SNI and certificate checks.
  /// Both encrypted input and pending output are bounded by bufferLimit.
  explicit Session(std::shared_ptr<Context> context, std::string_view clientHostname = {},
                   size_t bufferLimit = 256 * 1024);
  ~Session();
  Session(Session &&) noexcept;
  Session &operator=(Session &&) noexcept;
  Session(const Session &) = delete;
  Session &operator=(const Session &) = delete;
  /// Append encrypted input. False means the bound/state rejects the operation.
  bool feedEncrypted(const void *bytes, size_t length) noexcept;
  /// Copy pending ciphertext to caller storage, consuming no more than capacity.
  size_t drainEncrypted(void *output, size_t capacity) noexcept;
  /// Mark transport EOF. Unauthenticated EOF is an error, not TLS close_notify.
  void endOfInput() noexcept;
  /// Progress the handshake. A Ready result means it has completed and no final
  /// handshake flight remains queued. Drain NeedOutput, then call again.
  Step handshake() noexcept;
  /// Read authenticated plaintext. Closed means authenticated close_notify.
  Step readPlain(void *output, size_t capacity) noexcept;
  /// Write plaintext. Advance by bytes, including when state is NeedOutput.
  /// For bytes==0 NeedInput/NeedOutput, preserve input/data until retry completes.
  Step writePlain(const void *input, size_t length) noexcept;
  /// Queue close_notify; drain NeedOutput and call again until Closed.
  Step closeNotify() noexcept;
  /// Number of encrypted bytes awaiting transport delivery.
  size_t pendingEncrypted() const noexcept;
  /// Negotiated protocol/suite, empty before handshake completion.
  std::string version() const;
  std::string cipher() const;
  /// Diagnostic X.509 subject, empty before a peer certificate is available.
  std::string peerSubject() const;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
/// Active sessions, for cancellation and resource-churn regression checks.
int64_t liveSessions() noexcept;
} // namespace thesis::tls
