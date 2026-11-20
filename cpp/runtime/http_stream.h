#pragma once

#include "net.h"
#include "tls_engine.h"

#include <memory>
#include <vector>

namespace thesis::http_server {
/// Scoped transport adapter. Owns the TLS session, borrows the connection,
/// and forwards every wait to the existing transport deadline/cancel protocol.
class Stream {
public:
  Stream(http_transport::Connection *connection, std::shared_ptr<tls::Context> context);
  ~Stream();
  Stream(const Stream &) = delete;
  Stream &operator=(const Stream &) = delete;
  /// Establish TLS if configured; complete the final handshake flight first.
  bool handshake(http_transport::Deadline deadline) noexcept;
  /// Return only authenticated plaintext; bare TCP EOF is a TLS failure.
  http_transport::IoResult recv(void *output, size_t size, http_transport::Deadline deadline) noexcept;
  /// Consume plaintext and flush bounded ciphertext using the same deadline.
  http_transport::IoResult send(const void *input, size_t size, http_transport::Deadline deadline) noexcept;
private:
  bool flush(http_transport::Deadline deadline) noexcept;
  bool input(http_transport::Deadline deadline) noexcept;
  void finish(http_transport::Deadline deadline) noexcept;
  http_transport::Connection *connection_;
  std::unique_ptr<tls::Session> tls_;
  std::vector<char> encrypted_;
};
}
