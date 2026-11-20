#include "../runtime/bytes.h"
#include "../runtime/compression.h"
#include "../runtime/crypto.h"
#include "../runtime/memory.h"
#include "../runtime/sched.h"
#include "../runtime/task.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {
int failures = 0;
void check(bool condition, const char *name) {
  if (!condition) { ++failures; std::printf("FAIL %s\n", name); }
}
struct Owner {
  void *value;
  explicit Owner(void *v) : value(v) {}
  ~Owner() { thesis_release(value); }
  Owner(const Owner &) = delete;
  Owner &operator=(const Owner &) = delete;
};
void *bytes(std::string_view value) {
  return thesis_bytes_from_raw(value.data(), static_cast<int64_t>(value.size()));
}
std::string asBytes(const void *value) {
  return value ? std::string(thesis_bytes_data(value), static_cast<size_t>(thesis_bytes_length(value))) : "";
}
std::string hex(const void *value) {
  if (!value) return {};
  std::string out;
  const char *digits = "0123456789abcdef";
  for (int64_t i = 0; i < thesis_bytes_length(value); ++i) {
    auto c = static_cast<unsigned char>(thesis_bytes_data(value)[i]);
    out += digits[c >> 4]; out += digits[c & 15];
  }
  return out;
}
using Compress = void *(*)(const void *, int64_t, int64_t *) noexcept;
void codecValues(Compress encode, Compress decode) {
  for (const auto &input : {std::string(), std::string("foo\0bar", 7), std::string(1024 * 1024, 'x')}) {
    Owner source(bytes(input));
    int64_t error = -1;
    Owner compressed(encode(source.value, 3, &error));
    check(compressed.value && error == -1, "compress binary input");
    Owner restored(decode(compressed.value, static_cast<int64_t>(input.size()), &error));
    check(restored.value && error == -1 && asBytes(restored.value) == input, "decode exact budget");
    Owner again(encode(source.value, 3, &error));
    check(again.value && asBytes(again.value) == asBytes(compressed.value), "deterministic encoding");
    if (!input.empty()) {
      Owner tooSmall(decode(compressed.value, static_cast<int64_t>(input.size() - 1), &error));
      check(!tooSmall.value && error == static_cast<int64_t>(thesis::compression::Error::OutputLimit),
            "actual decoded output limit");
    }
    std::string encoded = asBytes(compressed.value);
    Owner truncated(bytes(std::string_view(encoded).substr(0, encoded.size() - 1)));
    Owner bad(decode(truncated.value, 2 * 1024 * 1024, &error));
    check(!bad.value && error >= 0, "truncated frame rejected");
    encoded.push_back('x');
    Owner trailing(bytes(encoded));
    Owner extra(decode(trailing.value, 2 * 1024 * 1024, &error));
    check(!extra.value && error == static_cast<int64_t>(thesis::compression::Error::TrailingData),
          "trailing bytes rejected");
  }
  Owner input(bytes("data"));
  int64_t error = -1;
  Owner invalid(decode(input.value, -1, &error));
  check(!invalid.value && error == 1, "negative decode budget rejected");
  Owner level(encode(input.value, 99, &error));
  check(!level.value && error == 2, "invalid codec level rejected");
}

void codecStreaming(thesis::compression::Codec codec) {
  using namespace thesis::compression;
  const std::string source(131071, 'z');
  Stream encoder(codec, Direction::Compress, 3, 1024 * 1024);
  std::vector<char> encoded;
  size_t position = 0;
  std::array<char, 17> output{};
  for (unsigned attempts = 0; attempts < 1000000; ++attempts) {
    const size_t inputSize = position < source.size() ? 1 : 0;
    const bool finish = position + inputSize == source.size();
    const auto step = encoder.process(source.data() + position, inputSize, output.data(), output.size(), finish);
    check(step.status != Status::Failed, "incremental encode");
    position += step.consumed;
    encoded.insert(encoded.end(), output.begin(), output.begin() + step.produced);
    if (step.status == Status::Finished || step.status == Status::Failed) break;
  }
  Stream decoder(codec, Direction::Decompress, 0, source.size());
  position = 0;
  std::string decoded;
  bool done = false;
  for (unsigned attempts = 0; attempts < 1000000; ++attempts) {
    const size_t inputSize = position < encoded.size() ? 1 : 0;
    const auto step = decoder.process(encoded.data() + position, inputSize, output.data(), output.size(),
                                       position + inputSize == encoded.size());
    check(step.status != Status::Failed, "incremental decode");
    position += step.consumed;
    decoded.append(output.data(), step.produced);
    if (step.status == Status::Finished) { done = true; break; }
    if (step.status == Status::Failed) break;
  }
  check(done && decoded == source, "every-byte fragmentation and bounded output");
}

void knownFrames() {
  const unsigned char gzip[] = {0x1f,0x8b,0x08,0,0,0,0,0,0,3,0x4b,0xcb,0xcf,7,0,
                                0x21,0x65,0x73,0x8c,3,0,0,0};
  const unsigned char zstd[] = {0x28,0xb5,0x2f,0xfd,0x20,3,0x19,0,0,'f','o','o'};
  int64_t error = -1;
  Owner gz(thesis_bytes_from_raw(reinterpret_cast<const char *>(gzip), sizeof(gzip)));
  Owner zs(thesis_bytes_from_raw(reinterpret_cast<const char *>(zstd), sizeof(zstd)));
  Owner g(thesis_gzip_decompress_raw(gz.value, 3, &error));
  check(g.value && error == -1 && asBytes(g.value) == "foo", "known gzip fixture");
  Owner z(thesis_zstd_decompress_raw(zs.value, 3, &error));
  check(z.value && error == -1 && asBytes(z.value) == "foo", "known raw-block zstd fixture");
  // A raw-block frame ends exactly at the value driver's 64 KiB input boundary.
  const uint32_t payload = 65536 - 10;
  const uint32_t block = (payload << 3) | 1;
  std::string boundary;
  for (const unsigned char byte : {0x28, 0xb5, 0x2f, 0xfd, 0x60}) boundary.push_back(static_cast<char>(byte));
  boundary.push_back(static_cast<char>((payload - 256) & 255));
  boundary.push_back(static_cast<char>((payload - 256) >> 8));
  for (unsigned shift = 0; shift < 24; shift += 8) boundary.push_back(static_cast<char>(block >> shift));
  boundary.append(payload, '\0');
  check(boundary.size() == 65536, "fixture ends at driver chunk boundary");
  Owner complete(bytes(boundary));
  Owner decoded(thesis_zstd_decompress_raw(complete.value, payload, &error));
  check(decoded.value && error == -1 && thesis_bytes_length(decoded.value) == payload,
        "complete boundary frame decodes");
  boundary.push_back('x');
  Owner extra(bytes(boundary));
  Owner refused(thesis_zstd_decompress_raw(extra.value, payload, &error));
  check(!refused.value && error == static_cast<int64_t>(thesis::compression::Error::TrailingData),
        "trailing data in next input chunk rejected");
}

struct CodecContext { const void *input; std::atomic<bool> *started, *finished; };
void codecTask(void *opaque, void *result) {
  const auto &context = *static_cast<const CodecContext *>(opaque);
  context.started->store(true, std::memory_order_release);
  int64_t error = -1;
  void *encoded = thesis_gzip_compress_raw(context.input, 9, &error);
  *static_cast<int64_t *>(result) = encoded && error == -1;
  thesis_release(encoded);
  context.finished->store(true, std::memory_order_release);
}
void controlTask(void *opaque, void *result) {
  const auto *finished = *static_cast<std::atomic<bool> **>(opaque);
  *static_cast<int64_t *>(result) = !finished->load(std::memory_order_acquire);
}
void codecFairness() {
  if (thesis::sched::threadBackend()) return; // Explicit compatibility mode is not M:N.
#ifdef _WIN32
  _putenv_s("THESIS_WORKERS", "1");
#else
  setenv("THESIS_WORKERS", "1", 1);
#endif
  Owner input(bytes(std::string(32 * 1024 * 1024, 'x')));
  thesis_share(input.value);
  std::atomic<bool> started{false}, finished{false};
  auto *context = static_cast<CodecContext *>(thesis_task_context_new(sizeof(CodecContext)));
  *context = {input.value, &started, &finished};
  void *codec = thesis_spawn(codecTask, context, sizeof(int64_t), nullptr);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!started.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  auto **control = static_cast<std::atomic<bool> **>(thesis_task_context_new(sizeof(void *)));
  *control = &finished;
  void *tiny = thesis_spawn(controlTask, control, sizeof(int64_t), nullptr);
  check(*static_cast<int64_t *>(thesis_join(tiny)) == 1, "single-worker codec yields before completion");
  check(*static_cast<int64_t *>(thesis_join(codec)) == 1, "yielded codec result is correct");
  check(thesis_sched_workers() == 1, "fairness regression uses one worker");
  thesis_task_destroy(tiny);
  thesis_task_destroy(codec);
}

void cryptoValues() {
  int64_t error = -1;
  Owner abc(bytes("abc"));
  Owner digest(thesis_crypto_sha256_raw(abc.value, &error));
  check(error == -1 && hex(digest.value) ==
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 known vector");
  // Fixed upstream libsodium aead_xchacha20poly1305 test vector.
  std::string vectorKey, vectorNonce(4, '\0'), vectorAad;
  for (unsigned c = 0x80; c <= 0x9f; ++c) vectorKey.push_back(static_cast<char>(c));
  vectorNonce[0] = 7;
  for (unsigned c = 0x40; c <= 0x53; ++c) vectorNonce.push_back(static_cast<char>(c));
  for (unsigned c = 0x50; c <= 0x53; ++c) vectorAad.push_back(static_cast<char>(c));
  for (unsigned c = 0xc0; c <= 0xc7; ++c) vectorAad.push_back(static_cast<char>(c));
  Owner vk(bytes(vectorKey)), vn(bytes(vectorNonce)), va(bytes(vectorAad));
  Owner vm(bytes("Ladies and Gentlemen of the class of '99: If I could offer you "
                 "only one tip for the future, sunscreen would be it."));
  Owner vc(thesis_crypto_seal_raw(vk.value, vn.value, vm.value, va.value, &error));
  check(error == -1 && hex(vc.value) ==
      "f8ebea4875044066fc162a0604e171feecfb3d20425248563bcfd5a155dcc47bbda70b86e5ab9b55"
      "002bd1274c02db35321acd7af8b2e2d25015e136b7679458e9f43243bf719d639badb5feac03f80a"
      "19a96ef10cb1d15333a837b90946ba3854ee74da3f2585efc7e1e170e17e15e563e77601f4f85caf"
      "a8e5877614e143e68420"
      , "XChaCha20-Poly1305 upstream vector");
  Owner key(bytes(std::string(32, 'k'))), nonce(bytes(std::string(24, 'n'))), aad(bytes("metadata"));
  Owner input(bytes(std::string("foo\0bar", 7)));
  Owner sealed(thesis_crypto_seal_raw(key.value, nonce.value, input.value, aad.value, &error));
  check(sealed.value && error == -1 && thesis_bytes_length(sealed.value) == 23, "AEAD seal");
  Owner opened(thesis_crypto_open_raw(key.value, nonce.value, sealed.value, aad.value, &error));
  check(opened.value && error == -1 && asBytes(opened.value) == asBytes(input.value), "AEAD binary roundtrip");
  auto modified = asBytes(sealed.value); modified[0] ^= 1;
  Owner forged(bytes(modified));
  Owner rejected(thesis_crypto_open_raw(key.value, nonce.value, forged.value, aad.value, &error));
  check(!rejected.value && error == 2, "AEAD modified ciphertext rejected");
  Owner wrongAad(bytes("wrong"));
  Owner rejectedAad(thesis_crypto_open_raw(key.value, nonce.value, sealed.value, wrongAad.value, &error));
  check(!rejectedAad.value && error == 2, "AEAD modified AAD rejected");
  Owner wrongKey(thesis_crypto_seal_raw(abc.value, nonce.value, input.value, aad.value, &error));
  check(!wrongKey.value && error == 0, "AEAD key length checked");
  Owner wrongNonce(thesis_crypto_seal_raw(key.value, abc.value, input.value, aad.value, &error));
  check(!wrongNonce.value && error == 1, "AEAD nonce length checked");
  Owner empty(bytes(""));
  Owner emptySealed(thesis_crypto_seal_raw(key.value, nonce.value, empty.value, empty.value, &error));
  Owner emptyOpened(thesis_crypto_open_raw(key.value, nonce.value, emptySealed.value, empty.value, &error));
  check(emptyOpened.value && error == -1 && thesis_bytes_length(emptyOpened.value) == 0, "AEAD empty message");
  Owner random(thesis_crypto_random_bytes_raw(nullptr, 32, &error));
  check(random.value && error == -1 && thesis_bytes_length(random.value) == 32, "OS entropy length");
  Owner badRandom(thesis_crypto_random_bytes_raw(nullptr, -1, &error));
  check(!badRandom.value && error == 4, "entropy length bound");
  Owner passwordHash(thesis_crypto_password_hash_raw(nullptr, abc.value, 2, 64 * 1024 * 1024, &error));
  check(passwordHash.value && error == -1, "Argon2id password hash");
  if (passwordHash.value) {
    check(thesis_crypto_password_verify_raw(passwordHash.value, abc.value, 2, 64 * 1024 * 1024, &error) == 1,
          "Argon2id password match");
    check(thesis_crypto_password_verify_raw(passwordHash.value, input.value, 2, 64 * 1024 * 1024, &error) == 0,
          "Argon2id password mismatch");
    check(thesis_crypto_password_verify_raw(passwordHash.value, abc.value, 1, 64 * 1024 * 1024, &error) == -1 && error == 4,
          "encoded password work budget checked before provider");
  }
}

void secretStreams() {
  using namespace thesis::crypto;
  const std::string keyBytes(32, 'k');
  SecretKey key(keyBytes.data(), keyBytes.size());
  SecretStream encoder(key);
  SecretStream decoder(key, encoder.header().data(), encoder.header().size());
  std::vector<unsigned char> c1, c2, plaintext;
  check(encoder.push("first", 5, "aad", 3, false, c1) == success, "secretstream first record");
  check(encoder.push("last", 4, "aad", 3, true, c2) == success, "secretstream final record");
  bool final = false;
  check(decoder.pull(c1.data(), c1.size(), "aad", 3, plaintext, final) == success && !final &&
      std::string(plaintext.begin(), plaintext.end()) == "first", "secretstream authenticated record");
  check(!decoder.finished(), "truncated secretstream is incomplete");
  check(decoder.pull(c2.data(), c2.size(), "aad", 3, plaintext, final) == success && final &&
      decoder.finished(), "secretstream authenticated final marker");
  check(decoder.pull(c2.data(), c2.size(), "aad", 3, plaintext, final) == Error::InvalidState && plaintext.empty(),
        "no records accepted after final");
  SecretStream forged(key, encoder.header().data(), encoder.header().size());
  c1[0] ^= 1;
  check(forged.pull(c1.data(), c1.size(), "aad", 3, plaintext, final) == Error::Authentication && plaintext.empty(),
        "secretstream forgery exposes no plaintext");
}
}

int main() {
  const auto objects = thesis_live_objects();
  codecValues(thesis_gzip_compress_raw, thesis_gzip_decompress_raw);
  codecValues(thesis_zstd_compress_raw, thesis_zstd_decompress_raw);
  knownFrames();
  codecStreaming(thesis::compression::Codec::Gzip);
  codecStreaming(thesis::compression::Codec::Zstd);
  cryptoValues();
  secretStreams();
  codecFairness();
  thesis_drain();
  check(thesis::compression::liveStreams() == 0, "codec contexts released");
  check(thesis::crypto::liveSecrets() == 0, "guarded secret allocations released");
  check(thesis_live_objects() == objects, "runtime object baseline restored");
  if (!failures) std::puts("service codec and crypto contracts passed");
  return failures ? 1 : 0;
}
