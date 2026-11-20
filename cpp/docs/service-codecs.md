# Compression and cryptography

The runtime embeds pinned zlib 1.4, Zstandard 1.5.7, and libsodium 1.0.22
provider objects in its existing AOT archive. Source archives have SHA-256
verification in `cpp/cmake/ServiceCodecs.cmake`; the dependency manifest is
`third_party/service-codecs.lock.json`. Provider licenses are copied into
`build/service-codecs/licenses` and must accompany redistribution.

For an offline/reproducible configure, run `python tools/bootstrap_service_deps.py`
once before `cpp/build.cmd`. CMake automatically discovers the verified archive
cache in this checkout; `THESIS_SERVICE_ARCHIVE_DIR` can override its location.
The bootstrap uses Python's HTTPS provider and is also useful on machines where
CMake's built-in download backend is blocked. CMake still verifies each hash.

## Compression

`gzip_compress(data, level)` accepts level 0..9; `zstd_compress(data, level)`
accepts 1..22. `gzip_decompress(data, maximum)` and
`zstd_decompress(data, maximum)` require an explicit decoded-output budget.
All return `Result<Bytes, CompressionError>`. A single complete frame is
required; trailing bytes and concatenated frames are rejected. Gzip timestamp
is zero, OS is 255, and filename/comment fields are absent, so encoding does
not vary with the clock or platform.

Value helpers accept at most 256 MiB input/output. They stream internally in
64 KiB chunks rather than allocating from an untrusted frame length. Zstd's
decoder window is limited to 64 MiB. Native `thesis::compression::Stream`
supports bounded caller-owned buffers and arbitrary fragmentation; each live
stream owns its own context. Completion drains all frame finalization bytes.
Value drivers also limit input to 64 KiB per step and offer scheduler safepoints
between steps. Finishing a frame at an intermediate input boundary does not
permit trailing caller data to be discarded.
An errored context is discarded, not reused without reset. Native destructors
release contexts on every exit.

## Crypto

`crypto_sha256(data)` returns a 32-byte digest. `crypto_seal(key, nonce, data,
aad)` and `crypto_open(key, nonce, ciphertext, aad)` use XChaCha20-Poly1305.
Key length is 32 bytes and nonce length is 24 bytes. The nonce is public but
must not be repeated under the same key. Associated data is authenticated
without being encrypted. `open` returns `CryptoError.Authentication` for a
forged message and never returns an unauthenticated plaintext.

`crypto_random_bytes(ffi, length)` uses OS entropy and requires a `Foreign`
capability. Length is 0..16 MiB. `fake_foreign()` is the existing FFI test
authorization marker, not a deterministic random generator; examples should
assert properties such as length, never particular random bytes.

`crypto_password_hash(ffi, password, ops, memory_bytes)` returns an Argon2id
encoded `Text` with a random salt. `crypto_password_verify(encoded, password,
max_ops, max_memory_bytes)` checks encoded costs before provider dispatch.
Work is capped at 10 and memory at 256 MiB; applications should choose an
explicit appropriate budget. The demonstrated interactive budget is two
passes and 64 MiB. These CPU operations are synchronous and must be placed in
a bounded computation service for latency-sensitive server workloads.

The initial value API accepts caller-owned key `Bytes`. The provider copy is
guarded and erased with RAII, but this does not erase other caller-owned copies
or prevent callers from printing them. Native `SecretKey` stores the key in a
noncopyable guarded allocation; native `SecretStream` provides per-record
authenticated file encryption, an explicit final record, and no plaintext
on record authentication failure. A decoded file is complete only when
`finished()` is true. Language streaming/key resources require the shared
resource-scope integration rather than becoming freely copied pointers.

## Verification

`service_codecs` covers standard gzip/zstd frames, SHA-256 known vectors,
binary/empty round trips, every-byte fragmentation, limits, truncation,
trailing bytes, AEAD forgery and key/nonce length errors, Argon2id, random
lengths, secretstream final markers, and live-resource baselines.
`examples/service_codecs.ths` exercises the same primitives through language
types and `Result` branches. JIT and AOT use identical provider objects.
