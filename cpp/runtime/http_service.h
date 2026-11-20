#pragma once

#include <cstdint>
#include "task.h"

/// Compiler thunk: request fields are borrowed; response outputs each transfer
/// one managed reference to the runtime. Header lists contain Text pointers.
using ThesisHttpHandler = void (*)(void *context, void *method, void *target,
                                  void *headers, void *body, int64_t *status,
                                  void **response_headers, void **response_body);

extern "C" {
/// Runs and joins a bounded HTTP service. Zero request limit means unlimited.
/// Returns handled count, or -1 and a NetError code; fake Net needs limit > 0.
int64_t thesis_http_serve_raw(void *net, const void *host, int64_t port,
                             int64_t max_requests, ThesisHttpHandler handler,
                             void *context, uint32_t headers_heap_type,
                             int64_t *error) noexcept;
/// Host-only variant propagating the active JIT type descriptor domain.
int64_t thesis_http_serve_in_domain(void *net, const void *host, int64_t port,
                                   int64_t max_requests, ThesisHttpHandler handler,
                                   void *context, uint32_t headers_heap_type,
                                   int64_t *error, const void *domain,
                                   ThesisTaskDomainExchange exchange, unsigned connections = 32) noexcept;
/// Explicit Fs is borrowed for the entire serve call and passed by the thunk.
/// Non-null fake Fs is served serially, avoiding concurrent fake-state mutation.
int64_t thesis_http_serve_with_fs_raw(void *net, void *fs, const void *host,
                                     int64_t port, int64_t max_requests,
                                     ThesisHttpHandler handler, void *context,
                                     uint32_t headers_heap_type, int64_t *error) noexcept;
/// TLS service credentials are explicit PEM Bytes, never implicit filesystem I/O.
/// Error codes map to TlsServeError: listen/configuration/accept/cancelled.
int64_t thesis_http_serve_tls_raw(void *net, const void *certificate, const void *key,
                                 const void *host, int64_t port, int64_t max_requests,
                                 ThesisHttpHandler handler, void *context,
                                 uint32_t headers_heap_type, int64_t *error) noexcept;
int64_t thesis_http_serve_tls_with_fs_raw(void *net, void *fs, const void *certificate,
                                         const void *key, const void *host,
                                         int64_t port, int64_t max_requests,
                                         ThesisHttpHandler handler, void *context,
                                         uint32_t headers_heap_type, int64_t *error) noexcept;
/// Host-only entry preserves the active JIT descriptor table in TLS callbacks.
int64_t thesis_http_serve_tls_in_domain(void *net, const void *certificate, const void *key,
                                       const void *host, int64_t port, int64_t max_requests,
                                       ThesisHttpHandler handler, void *context,
                                       uint32_t headers_heap_type, int64_t *error,
                                       const void *domain, ThesisTaskDomainExchange exchange,
                                       unsigned connections = 32) noexcept;
}
