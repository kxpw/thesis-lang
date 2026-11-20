# TLS service verification

Environment: Windows x64, MSVC 14.51, LLVM 23.1.5, Release, 2026-11-20.

| Check | Measured result |
|---|---|
| Native `tls_engine_tests` | Passed |
| Default protocol/cipher | TLSv1.3 / TLS1-3-AES-128-GCM-SHA256 |
| Fragmented handshake and 128 KiB plaintext | Passed |
| Hostname/root/key/buffer/EOF checks | Passed |
| Real TCP TLS server ping/pong | Passed |
| Four simultaneous sessions sharing contexts | Passed |
| Native session resource count after tests | Zero |
| Independent Python TLS client | OpenSSL 3.5.9, TLSv1.3, TLS_AES_256_GCM_SHA384 |
| Independent verification | Default strict CA/hostname validation, HTTP/1.1 ALPN |

The first independent check rejected upstream's older CA fixture because it
lacked a key usage extension. New public P-256/SHA-256 fixtures include explicit
CA usage, SKI/AKI and SAN. The failure was corrected without disabling strict
verification or adding test roots to the operating-system store.

The mature provider is pinned by SHA-256 to official Mbed TLS 3.6.8 LTS. It has
TLS 1.2/1.3 and AEAD suites enabled, early data disabled, and synchronized
alternate mutexes for shared PSA and RNG state. All native input/output queues
are bounded; the transport remains responsible for deadlines and cancellation.

This certifies the standalone engine on Windows. The HTTP agent must also test
the integrated language TLS service. POSIX integration, TLS performance under
load, resumption, mTLS, HTTP/2 and early data are not marked complete here.
