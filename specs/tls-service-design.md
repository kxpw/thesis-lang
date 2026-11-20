# TLS service engine

The socket owner and TLS engine are separate. `thesis::tls::Context` contains
an immutable certificate/trust configuration and synchronized native entropy
state; `Session` owns one TLS record/handshake state. No engine operation opens,
reads, writes, or closes a socket. The HTTP driver owns deadlines, cancellation,
backpressure, and transport lifetime.

## Provider and defaults

Mbed TLS 3.6.8 LTS is selected instead of an additional OpenSSL source build
because it can be built as C sources by the already required toolchain; no
Perl/NASM setup is required. This is a mature provider, not a new crypto
implementation. Its official archive hash and license are recorded in
`third_party/service-tls.lock.json` / `cpp/cmake/TlsEngine.cmake`.

TLS 1.2 and 1.3 are enabled, with only ephemeral ECDHE/AES-GCM/ChaCha20-Poly1305
TLS 1.2 suites and the three standard TLS 1.3 AEAD suites. Early data is disabled.
ALPN advertises HTTP/1.1. Clients require explicit nonempty PEM roots and a
hostname; certificate chain, validity and hostname validation remain enabled.
Server context construction rejects missing or mismatched identity keys.
The initial server endpoint does not require client certificates.

## Progress and lifetime

`feedEncrypted` appends bounded ciphertext; `drainEncrypted` removes pending
ciphertext. A step yields `NeedInput`, `NeedOutput`, `Ready`, `Closed`, or a
typed failure. On writes, nonzero `bytes` has already been consumed even if
the state is `NeedOutput`. A zero-byte pending write must be retried with the
same data pointer and length; the engine rejects changed retry arguments.
The handshake reports `Ready` only after its pending final flight is drained.

The caller serializes calls to a session. Contexts can be shared by sessions;
alternate platform-neutral mutex callbacks are installed before PSA init so
shared crypto state is synchronized on Windows and POSIX. Replacing a context
shared_ptr permits identity rotation; existing sessions retain their old
configuration until they are destroyed. Native RAII clears provider contexts
and key parsing buffers on all exits.

Transport EOF is marked explicitly. A TLS `close_notify` is a normal close;
bare EOF is `UnexpectedEof`, preventing a truncated stream from being accepted
as a completed TLS conversation. Input/output queues are separately bounded
(256 KiB default). Network cancellation never frees a session while a caller
still executes one of its operations.

## Verification and boundaries

Native checks include fragmented TLS 1.3 handshakes, multi-record payloads,
expired/wrong-host/untrusted certificates, mismatched private keys, input
bounds, authenticated close, transport truncation, concurrent context use,
and a real loopback TLS server. Independent Python/OpenSSL interop uses
default strict certificate verification, TLS 1.3, and explicit test roots.
Modern public fixtures have CA key usage, SKI/AKI, and localhost SAN; verification
flags are not lowered to accommodate older malformed test identities.

The existing SChannel ABI remains intact for current clients. The HTTP work
package attaches this provider to `ServerOptions::tls_context` and language
`http_serve_tls`. Native engine verification alone does not certify the entire
HTTP integration or POSIX scheduler backend. Session resumption APIs, mTLS,
HTTP/2 ALPN, and 0-RTT are outside this first service engine slice.
