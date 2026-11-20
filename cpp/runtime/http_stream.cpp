#include "http_stream.h"

#include <chrono>

namespace thesis::http_server {
namespace net = http_transport;
using Clock = std::chrono::steady_clock;

Stream::Stream(net::Connection *connection, std::shared_ptr<tls::Context> context)
    : connection_(connection) {
  if (context) {
    tls_ = std::make_unique<tls::Session>(std::move(context));
    encrypted_.resize(16 * 1024);
  }
}
Stream::~Stream() {
  // Graceful normal teardown sends authenticated EOF before destroying the
  // socket. Cancellation/backpressure can prevent delivery; the bound still
  // applies and the peer must treat missing close_notify as truncation.
  if (tls_) finish(Clock::now() + std::chrono::seconds(1));
}
bool Stream::flush(net::Deadline deadline) noexcept {
  while (tls_->pendingEncrypted() != 0) {
    const size_t size = tls_->drainEncrypted(encrypted_.data(), encrypted_.size());
    if (size == 0) return false;
    size_t sent = 0;
    while (sent < size) {
      if (Clock::now() >= deadline) return false;
      const auto result = net::send(connection_, encrypted_.data() + sent, size - sent, deadline);
      if (result.status != net::Status::ok || result.bytes == 0) return false;
      sent += result.bytes;
    }
  }
  return true;
}
bool Stream::input(net::Deadline deadline) noexcept {
  const auto result = net::recv(connection_, encrypted_.data(), encrypted_.size(), deadline);
  if (result.status == net::Status::eof) { tls_->endOfInput(); return true; }
  return result.status == net::Status::ok && result.bytes != 0 &&
         tls_->feedEncrypted(encrypted_.data(), result.bytes);
}
bool Stream::handshake(net::Deadline deadline) noexcept {
  if (!tls_) return true;
  while (Clock::now() < deadline) {
    const auto step = tls_->handshake();
    if (!flush(deadline)) return false;
    if (step.state == tls::State::Ready) return true;
    if (step.state == tls::State::Failed || step.state == tls::State::Closed) return false;
    if (step.state == tls::State::NeedInput && !input(deadline)) return false;
  }
  return false;
}
net::IoResult Stream::recv(void *output, size_t size, net::Deadline deadline) noexcept {
  if (!tls_) return net::recv(connection_, output, size, deadline);
  while (Clock::now() < deadline) {
    const auto step = tls_->readPlain(output, size);
    if (!flush(deadline)) return {net::Status::error, 0};
    if (step.bytes != 0) return {net::Status::ok, step.bytes};
    if (step.state == tls::State::Closed) return {net::Status::eof, 0};
    if (step.state == tls::State::Failed) return {net::Status::error, 0};
    if (step.state == tls::State::NeedInput && !input(deadline)) return {net::Status::error, 0};
    if (step.state == tls::State::Ready) return {net::Status::error, 0};
  }
  return {net::Status::timeout, 0};
}
net::IoResult Stream::send(const void *inputBytes, size_t size, net::Deadline deadline) noexcept {
  if (!tls_) return net::send(connection_, inputBytes, size, deadline);
  const auto *bytes = static_cast<const char *>(inputBytes);
  size_t sent = 0;
  while (sent < size && Clock::now() < deadline) {
    const auto step = tls_->writePlain(bytes + sent, size - sent);
    sent += step.bytes;
    if (!flush(deadline)) return {net::Status::error, 0};
    if (step.state == tls::State::Failed || step.state == tls::State::Closed) return {net::Status::error, 0};
    if (step.state == tls::State::NeedInput && !input(deadline)) return {net::Status::error, 0};
    if (step.bytes == 0 && step.state == tls::State::Ready) return {net::Status::error, 0};
  }
  return sent == size ? net::IoResult{net::Status::ok, sent} : net::IoResult{net::Status::timeout, 0};
}
void Stream::finish(net::Deadline deadline) noexcept {
  while (Clock::now() < deadline) {
    const auto step = tls_->closeNotify();
    if (!flush(deadline)) return;
    if (step.state == tls::State::Closed || step.state == tls::State::Failed) return;
    if (step.state == tls::State::NeedInput && !input(deadline)) return;
  }
}
}
