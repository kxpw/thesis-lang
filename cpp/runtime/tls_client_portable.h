#pragma once
#include <cstdint>

extern "C" {
/// Cross-platform adapter used by POSIX legacy TLS ABI and portable native tests.
void *thesis_portable_tls_connect(const void *host, int64_t port, int64_t verify,
                                  int64_t timeoutMs, int64_t *error) noexcept;
int64_t thesis_portable_tls_send(void *conn, const void *data, int64_t length, int64_t *error) noexcept;
void *thesis_portable_tls_recv(void *conn, int64_t maximum, int64_t *error) noexcept;
void thesis_portable_tls_close(void *conn) noexcept;
const void *thesis_portable_tls_peer_subject(void *conn) noexcept;
void thesis_portable_tls_set_recv_timeout_ms(void *conn, int64_t ms) noexcept;
void thesis_portable_tls_set_deadline_ms(void *conn, int64_t ms) noexcept;
int64_t thesis_portable_tls_live_connections() noexcept;
int64_t thesis_portable_tls_live_storage() noexcept;
}
