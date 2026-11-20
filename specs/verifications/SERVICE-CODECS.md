# Service codec and crypto verification

Environment: Windows x64, MSVC 14.51, LLVM 23.1.5, Release, 2026-11-20.
Worktree: `feat/service-codecs`. This is a feature-specific result, not a claim
that the complete integration suite or POSIX targets have passed.

## Implemented

- Pinned zlib 1.4, Zstandard 1.5.7, libsodium 1.0.22 with archive SHA-256 and
  copied licenses. Real provider objects are embedded in the existing runtime
  archive. Aborting LLVM compression substitutes are no longer linked.
- Ten language value builtins with named `CompressionError` / `CryptoError`.
  Random-byte and random-salt operations require explicit `Foreign` capability.
- Deterministic gzip metadata; bounded streaming codec C++ contexts; exact
  finalization, malformed/truncated/trailing data and actual output limits.
- SHA-256, XChaCha20-Poly1305, bounded Argon2id encoded hashes, OS entropy,
  guarded noncopyable `SecretKey`, authenticated `SecretStream` with final marker.

## Measured checks

| Check | Result |
|---|---|
| Native `service_codecs_tests` | Passed; includes codec/secret/RC baselines |
| `thesis check examples/service_codecs.ths` | Passed, two helper-without-example warnings |
| JIT `test --leak-check examples/service_codecs.ths` | 14 examples, zero imbalances |
| `stdlib_docs_tests thesis.exe` | 146 builtin examples pass check and test; 153 names covered |
| Generated docs consistency | Six pages match `gen_stdlib_docs.py --check` |
| `run --aot examples/service_codecs.ths` | Passed, `codec and crypto ready` |
| `build --static` full codec/AEAD/random/Argon2id probe | Built and ran successfully |
| Probe PE import directory | Only `ADVAPI32.dll` and `KERNEL32.dll`; no VC runtime DLLs |

The static probe exercises both gzip and zstd plus authenticated encryption,
random generation, and password hashing, rather than testing scalar hello.
MSVC runtime and provider object compilations use `-MT` in this build.

## Reproduction and scope

`python tools/bootstrap_service_deps.py` prepares ignored, hash-verified
archives; CMake detects the cache and validates `URL_HASH` again before
extracting. This machine's CMake HTTPS backend received an HTTP rejection,
while Python's HTTPS backend could download the same official archives. The
first development build used explicit `FETCHCONTENT_SOURCE_DIR_*` overrides
for those separately verified sources. No absolute development path is stored
in committed CMake configuration.

Limits: value helpers are capped at 256 MiB, decoder window at 64 MiB, random
output at 16 MiB, password work at 10 and memory at 256 MiB. Concatenated codec
frames are deliberately rejected. Password work remains synchronous; latency
sensitive handlers must dispatch it through a bounded computation service.
Caller-owned `Bytes` key copies are not erased by clearing the provider copy.
The C++ secret and codec streaming resources are usable; language streaming
resources depend on the common resource-scope work package.

TLS service support is a separate follow-up commit with its own verification.

## Cooperative value-driver follow-up

The value driver now supplies at most 64 KiB input to each native step, marks
only the final input chunk as finishing, and calls a task-safe safepoint between
steps. A completed frame is accepted only when cumulative consumption equals
the entire caller input length. Native regression passes a raw Zstd frame
ending exactly at 64 KiB followed by one trailing byte and requires rejection.
A single-worker M:N regression starts a 32 MiB gzip operation, then verifies a
small control task runs before compression completes and the final compressed
result remains correct. Native service-codec contracts passed after this change.
