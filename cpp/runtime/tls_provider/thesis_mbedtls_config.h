#pragma once

// The platform-neutral adapter installs mutex callbacks before PSA init.
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_ALT
// 0-RTT replay policy is intentionally not part of this service API.
#undef MBEDTLS_SSL_EARLY_DATA
