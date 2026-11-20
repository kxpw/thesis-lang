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

## Legacy-client adapter follow-up

The portable client is exercised on Windows through its own C ABI and is selected
by the existing public C ABI on POSIX. Explicit-root real TCP request/reply,
subject, authenticated EOF, stale token, live-control and RC checks pass. The
native public Windows ABI passes the same checks with verify=1 and a memory-only
exclusive certificate-chain engine. Nothing is added to the OS trust store.

Both adapters pass a real TCP peer writing a handshake flight one byte at a time
with TCP_NODELAY and a controlled small delay. Handshake limits use elapsed time
plus cumulative input (1 MiB), not 64/256 reads. Independent OpenSSL validation
uses suppress_ragged_eofs=False: close_notify succeeds and deliberate bare TCP
EOF raises SSLEOFError. Probe startup has a ten-second bound; Windows helpers
are launched without a console window.

Registry/operation lifetime and immutable net-token setters have direct C++
review evidence. Native Windows stress is separate from sanitizer coverage;
TSan/ASan are not claimed here. POSIX OS-store extraction/integration and
platform sanitizers still require CI.

## Concurrent client lifecycle follow-up

`tls_engine_tests` passes twelve concurrent valid connections and twelve
concurrent expired-certificate rejections for each of the portable adapter and
native Windows SChannel ABI. Every successful constructor uses verify=1 with
explicit in-memory trust roots. All four groups report 12/12 expected outcomes,
registered controls zero, physical control count zero, and restored RC baseline.

The busy-close regression starts a pending authenticated read, runs four threads
repeatedly updating timeout/deadline metadata, and closes the connection. The read
exits with failure within one second while the peer is deliberately still open;
only afterwards is the peer released. Reader/setter joins leave live/storage
counts at zero. The immutable published net token prevents setter/close races,
and operation leases defer native SSL cleanup while mutable operations execute.

These results are native Windows stress and direct C++ review evidence. They are
not a TSan/ASan report, and they do not substitute for POSIX runtime/sanitizer CI.
