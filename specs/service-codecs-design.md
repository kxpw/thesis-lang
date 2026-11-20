# Compression and cryptography service primitives

Status: implementation in progress. This document precedes the implementation.

## Dependency and publication policy

The old TLS-only policy of no third-party runtime dependencies is revised for
this work package: the frontend remains independent of codec and crypto APIs;
the runtime may statically link a small, explicitly pinned set of reviewed
upstream libraries. Archives must have SHA-256 verification, their licenses must
be retained, and release builds are responsible for bringing the dependencies.
Users do not install these libraries separately. No algorithm is reimplemented
in thesis and no absent provider silently substitutes another algorithm.

## Public value operations

The first language slice exposes `gzip_compress`, `gzip_decompress`,
`zstd_compress`, `zstd_decompress`, `crypto_sha256`, `crypto_seal`, `crypto_open`,
`crypto_password_hash`, `crypto_password_verify`, and `crypto_random_bytes`.
All binary inputs and outputs are `Bytes`. Codec errors are a named
`CompressionError`; crypto errors are a named `CryptoError`.

Compression takes a fixed level and decompression always takes an explicit
maximum output length. Gzip metadata is deterministic (mtime zero, no filename).
Decompression validates framing and finalization, rejects trailing data and
truncation, and enforces both maximum output and decoder window budgets. Empty
inputs and embedded NUL bytes are valid data.

AEAD uses libsodium XChaCha20-Poly1305, with 32-byte keys and 24-byte nonces.
`crypto_seal` / `crypto_open` accept explicit nonce and associated data and are
deterministic operations; they do not generate randomness implicitly.
Authentication failure never exposes an unauthenticated plaintext. Keys and
nonces are length checked. The initial value API cannot erase caller-owned
copies of key `Bytes`; this limitation must be documented rather than claiming
that all user key copies are secure-memory objects.

`crypto_random_bytes` and password hashing require `Foreign` authorization in
this first slice; their implementations use the mature library's OS entropy.
Password hashing is Argon2id, includes a generated salt, and has explicit work
and memory budgets. Hash verification is deterministic. A future dedicated
entropy capability can replace the broad authorization without changing the
primitive boundary.

## Streaming and ownership

The C++ streaming interface owns its codec context and exposes incremental
input consumption/output production with `more`, `finished`, and typed error
states. Each active stream owns one context, including when fibers migrate
between workers. Contexts never belong to a worker-wide mutable singleton.
Input buffers are borrowed only during an operation; output is bounded by the
caller-provided capacity. `finish` drains the codec until the frame is complete.
RAII frees contexts on all normal and exceptional exits.

Language value helpers use that same incremental implementation and therefore
do not allocate a buffer from an untrusted advertised decoded length. A future
language streaming resource is subject to the shared resource-scope mechanism;
it must not be introduced as a freely copied `ForeignHandle`.

## TLS integration boundary

TLS is a byte transform state machine, not another socket owner. Any additional
provider must accept encrypted bytes, expose bytes to send, and report required
read/write progress. The HTTP/transport agent remains the owner of socket I/O,
timeouts, cancellation, and backpressure. Existing SChannel behavior is retained
until the replacement is tested. TLS changes may not mask missing providers or
disable certificate verification to make tests pass.

## Verification

Native tests cover binary round trips, known gzip/zstd inputs, deterministic
gzip headers, every-byte stream fragmentation, finalization/truncation/trailing
data, output/window limits, and contexts freed after failure. Crypto tests cover
upstream-compatible known vectors, key/nonce validation, modified ciphertext,
modified associated data, password hash verification, random-byte length, and
memory live-object baselines. Language tests exercise both `check` and JIT
`test`; AOT links the same primitives and libraries.
