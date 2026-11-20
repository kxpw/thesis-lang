#pragma once

// C-compatible storage used by Mbed TLS's alternate mutex backend.
typedef struct mbedtls_threading_mutex_t {
  void *opaque;
} mbedtls_threading_mutex_t;
