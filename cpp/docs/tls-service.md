# TLS services

`runtime/tls_engine.h` exposes a platform-neutral Mbed TLS 3.6.8 LTS byte engine.
It is statically embedded in the existing runtime archive and keeps the old
SChannel client ABI unchanged. Run `python tools/bootstrap_tls_deps.py` once
before building if the CMake download backend is unavailable; CMake discovers
the ignored verified archive cache and still checks its SHA-256 on extraction.
The provider license is copied into `build/service-codecs/licenses/mbedtls.txt`.

Create a server `Context` from an explicit PEM certificate chain and private key,
or a client `Context` from explicit PEM trust roots. Empty roots and empty client
hostnames are rejected. Hostnames are used for both SNI and certificate checks.
The engine defaults to TLS 1.2/1.3, AEAD suites, no early data, and HTTP/1.1 ALPN.
The initial server does not require client certificates.

Each `Session` owns its native state and retains its context. It performs no
socket operations. Drivers feed received ciphertext, drain outbound ciphertext,
and progress `handshake`, `readPlain`, or `writePlain` based on the result state.
A positive `Step.bytes` must be consumed even with `NeedOutput`. A pending
zero-byte write requires the exact same pointer/length on retry. Input/output
queues are bounded, and the driver applies transport deadlines and cancellation.
Bare transport EOF fails; authenticated close_notify is `Closed`.

`tls_engine_tests` exercises native and real TCP behavior. The independent
`python tools/test_tls_interop.py` uses Python's OpenSSL with default strict
verification to authenticate a loopback service. Ordinary testing uses committed
public test PEM files and does not require Python's cryptography package.
`tools/generate_tls_test_identity.py` is an optional developer-only fixture
regenerator. Certificate rotation replaces the shared context, while active
sessions retain the original identity until their normal cleanup.

POSIX compilation/behavior must still be run in CI. Session resumption, mTLS,
HTTP/2 ALPN and 0-RTT have no public API in this initial engine.

## Existing client ABI

POSIX `thesis_tls_connect/send/recv/close` now delegate to the same mature engine.
Trust comes from a system PEM bundle (macOS can export system anchors) or explicit
`THESIS_TLS_CA_FILE` / `SSL_CERT_FILE`. Missing explicit roots fail closed. Windows
keeps SChannel and uses an exclusive memory certificate-chain engine for explicit
PEM roots; nothing is added to the OS certificate store. Hostname/validity/server
usage checks stay on. The portable adapter never disables verification.

`thesis_tls_connect_timeout` and `thesis_tls_set_deadline_ms` reuse the shared net
monotonic budget for TCP, handshake, and transfers. Handshakes are bounded by
elapsed time and cumulative input (1 MiB), not by the number of partial reads.
Real peers delivering a flight one byte at a time are therefore supported.
Synchronous DNS/configuration operations are not forcibly interrupted.

Both clients use never-reused tokens and shared operation leases. Close removes
registry ownership, cancels transport waits, and releases native state after the
last operation. Mutable operations on one session must be serialized; concurrent
misuse fails fast. Bare EOF/incomplete records are errors on both adapters.
