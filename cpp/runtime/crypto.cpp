#include "crypto.h"
#include "bytes.h"
#include "memory.h"

#include <sodium.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace thesis::crypto {
namespace {
constexpr size_t kMaximumBytes = 256 * 1024 * 1024;
constexpr int64_t kMaximumOps = 10;
constexpr int64_t kMaximumMemory = 256 * 1024 * 1024;
std::atomic<int64_t> live{0};

bool initialize() noexcept {
  static const bool initialized = sodium_init() >= 0;
  return initialized;
}

/// Guard allocations and wipe them even when a later provider operation fails.
struct Guarded {
  void *pointer;
  explicit Guarded(size_t length) : pointer(nullptr) {
    if (!initialize()) throw std::runtime_error("sodium initialization failed");
    pointer = sodium_malloc(length);
    if (!pointer) throw std::bad_alloc();
    live.fetch_add(1, std::memory_order_relaxed);
  }
  ~Guarded() {
    sodium_free(pointer);
    live.fetch_sub(1, std::memory_order_relaxed);
  }
  Guarded(const Guarded &) = delete;
  Guarded &operator=(const Guarded &) = delete;
};

struct WipeVector {
  std::vector<unsigned char> bytes;
  ~WipeVector() { if (!bytes.empty()) sodium_memzero(bytes.data(), bytes.size()); }
};

bool validRange(const void *pointer, size_t length) noexcept {
  return (pointer || !length) && length <= kMaximumBytes;
}
bool validBudgets(int64_t ops, int64_t memory) noexcept {
  return ops >= crypto_pwhash_OPSLIMIT_MIN && ops <= kMaximumOps &&
      memory >= static_cast<int64_t>(crypto_pwhash_MEMLIMIT_MIN) && memory <= kMaximumMemory;
}
}

struct SecretKey::Impl {
  Guarded key{crypto_aead_xchacha20poly1305_ietf_KEYBYTES};
};
SecretKey::SecretKey(const void *bytes, size_t length) {
  if (!bytes || length != crypto_aead_xchacha20poly1305_ietf_KEYBYTES)
    throw std::invalid_argument("SecretKey requires 32 bytes");
  impl_ = std::make_unique<Impl>();
  std::memcpy(impl_->key.pointer, bytes, length);
}
SecretKey::~SecretKey() = default;
SecretKey::SecretKey(SecretKey &&) noexcept = default;
SecretKey &SecretKey::operator=(SecretKey &&) noexcept = default;
const unsigned char *SecretKey::data() const noexcept {
  return impl_ ? static_cast<const unsigned char *>(impl_->key.pointer) : nullptr;
}

struct SecretStream::Impl {
  Guarded state{sizeof(crypto_secretstream_xchacha20poly1305_state)};
  std::vector<unsigned char> header;
  bool encrypting, ended = false, failed = false;
  explicit Impl(bool encrypt) : header(crypto_secretstream_xchacha20poly1305_HEADERBYTES),
                                encrypting(encrypt) {}
  crypto_secretstream_xchacha20poly1305_state *get() noexcept {
    return static_cast<crypto_secretstream_xchacha20poly1305_state *>(state.pointer);
  }
};
SecretStream::SecretStream(const SecretKey &key) : impl_(std::make_unique<Impl>(true)) {
  if (!key.data() || crypto_secretstream_xchacha20poly1305_init_push(
      impl_->get(), impl_->header.data(), key.data()) != 0)
    throw std::invalid_argument("invalid secretstream key");
}
SecretStream::SecretStream(const SecretKey &key, const void *header, size_t length)
    : impl_(std::make_unique<Impl>(false)) {
  if (!key.data() || !header || length != impl_->header.size())
    throw std::invalid_argument("invalid secretstream header");
  std::memcpy(impl_->header.data(), header, length);
  if (crypto_secretstream_xchacha20poly1305_init_pull(impl_->get(), impl_->header.data(), key.data()))
    throw std::invalid_argument("invalid secretstream header");
}
SecretStream::~SecretStream() = default;
SecretStream::SecretStream(SecretStream &&) noexcept = default;
SecretStream &SecretStream::operator=(SecretStream &&) noexcept = default;
const std::vector<unsigned char> &SecretStream::header() const noexcept { return impl_->header; }
bool SecretStream::finished() const noexcept { return impl_ && impl_->ended && !impl_->failed; }

Error SecretStream::push(const void *input, size_t length, const void *aad, size_t aadLength,
                         bool final, std::vector<unsigned char> &output) noexcept {
  output.clear();
  if (!impl_ || !impl_->encrypting || impl_->ended || impl_->failed) return Error::InvalidState;
  if (!validRange(input, length) || !validRange(aad, aadLength)) return Error::ResourceLimit;
  try {
    output.resize(length + crypto_secretstream_xchacha20poly1305_ABYTES);
    unsigned long long written = 0;
    if (crypto_secretstream_xchacha20poly1305_push(impl_->get(), output.data(), &written,
        static_cast<const unsigned char *>(input), length,
        static_cast<const unsigned char *>(aad), aadLength,
        final ? crypto_secretstream_xchacha20poly1305_TAG_FINAL
              : crypto_secretstream_xchacha20poly1305_TAG_MESSAGE)) {
      output.clear();
      impl_->failed = true;
      return Error::InvalidState;
    }
    output.resize(static_cast<size_t>(written));
    impl_->ended = final;
    return success;
  } catch (...) { output.clear(); impl_->failed = true; return Error::OutOfMemory; }
}

Error SecretStream::pull(const void *input, size_t length, const void *aad, size_t aadLength,
                         std::vector<unsigned char> &output, bool &final) noexcept {
  output.clear();
  final = false;
  if (!impl_ || impl_->encrypting || impl_->ended || impl_->failed) return Error::InvalidState;
  if (!validRange(input, length) || !validRange(aad, aadLength)) return Error::ResourceLimit;
  if (length < crypto_secretstream_xchacha20poly1305_ABYTES) return Error::Authentication;
  try {
    WipeVector plaintext;
    plaintext.bytes.resize(length - crypto_secretstream_xchacha20poly1305_ABYTES);
    unsigned long long written = 0;
    unsigned char tag = 0;
    if (crypto_secretstream_xchacha20poly1305_pull(impl_->get(), plaintext.bytes.data(), &written,
        &tag, static_cast<const unsigned char *>(input), length,
        static_cast<const unsigned char *>(aad), aadLength)) {
      impl_->failed = true;
      return Error::Authentication;
    }
    plaintext.bytes.resize(static_cast<size_t>(written));
    output = plaintext.bytes;
    final = tag == crypto_secretstream_xchacha20poly1305_TAG_FINAL;
    impl_->ended = final;
    return success;
  } catch (...) { output.clear(); impl_->failed = true; return Error::OutOfMemory; }
}

int64_t liveSecrets() noexcept { return live.load(std::memory_order_relaxed); }

namespace {
void setError(int64_t *error, Error code) noexcept {
  if (error) *error = static_cast<int64_t>(code);
}
template <class F> void *boundary(int64_t *error, F operation) noexcept {
  setError(error, success);
  if (!initialize()) { setError(error, Error::InvalidState); return nullptr; }
  try { return operation(); }
  catch (const std::bad_alloc &) { setError(error, Error::OutOfMemory); return nullptr; }
  catch (...) { setError(error, Error::InvalidState); return nullptr; }
}
const unsigned char *data(const void *bytes) noexcept {
  return reinterpret_cast<const unsigned char *>(thesis_bytes_data(bytes));
}
bool bounded(const void *bytes) noexcept {
  return bytes && thesis_bytes_length(bytes) <= static_cast<int64_t>(kMaximumBytes);
}
void *aead(const void *key, const void *nonce, const void *input, const void *aad,
           int64_t *error, bool decrypt) noexcept {
  return boundary(error, [&]() -> void * {
    if (!key || thesis_bytes_length(key) != crypto_aead_xchacha20poly1305_ietf_KEYBYTES) {
      setError(error, Error::InvalidKey); return nullptr;
    }
    if (!nonce || thesis_bytes_length(nonce) != crypto_aead_xchacha20poly1305_ietf_NPUBBYTES) {
      setError(error, Error::InvalidNonce); return nullptr;
    }
    if (!bounded(input) || !bounded(aad)) { setError(error, Error::ResourceLimit); return nullptr; }
    const auto length = static_cast<size_t>(thesis_bytes_length(input));
    const auto aadLength = static_cast<size_t>(thesis_bytes_length(aad));
    if (decrypt && length < crypto_aead_xchacha20poly1305_ietf_ABYTES) {
      setError(error, Error::Authentication); return nullptr;
    }
    SecretKey secret(data(key), crypto_aead_xchacha20poly1305_ietf_KEYBYTES);
    WipeVector result;
    result.bytes.resize(decrypt ? length - crypto_aead_xchacha20poly1305_ietf_ABYTES
                                : length + crypto_aead_xchacha20poly1305_ietf_ABYTES);
    unsigned long long written = 0;
    const int status = decrypt
        ? crypto_aead_xchacha20poly1305_ietf_decrypt(result.bytes.data(), &written, nullptr,
            data(input), length, data(aad), aadLength, data(nonce), secret.data())
        : crypto_aead_xchacha20poly1305_ietf_encrypt(result.bytes.data(), &written,
            data(input), length, data(aad), aadLength, nullptr, data(nonce), secret.data());
    if (status) { setError(error, Error::Authentication); return nullptr; }
    return thesis_bytes_from_raw(reinterpret_cast<const char *>(result.bytes.data()),
                                 static_cast<int64_t>(written));
  });
}
}
} // namespace thesis::crypto

extern "C" void *thesis_crypto_sha256_raw(const void *input, int64_t *error) noexcept {
  using namespace thesis::crypto;
  return boundary(error, [&]() -> void * {
    if (!bounded(input)) { setError(error, Error::ResourceLimit); return nullptr; }
    std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
    crypto_hash_sha256(digest.data(), data(input), static_cast<unsigned long long>(thesis_bytes_length(input)));
    return thesis_bytes_from_raw(reinterpret_cast<const char *>(digest.data()), digest.size());
  });
}
extern "C" void *thesis_crypto_seal_raw(const void *key, const void *nonce, const void *input,
                                       const void *aad, int64_t *error) noexcept {
  return thesis::crypto::aead(key, nonce, input, aad, error, false);
}
extern "C" void *thesis_crypto_open_raw(const void *key, const void *nonce, const void *input,
                                       const void *aad, int64_t *error) noexcept {
  return thesis::crypto::aead(key, nonce, input, aad, error, true);
}
extern "C" void *thesis_crypto_random_bytes_raw(void *, int64_t length, int64_t *error) noexcept {
  using namespace thesis::crypto;
  return boundary(error, [&]() -> void * {
    if (length < 0 || length > 16 * 1024 * 1024) { setError(error, Error::ResourceLimit); return nullptr; }
    WipeVector random;
    random.bytes.resize(static_cast<size_t>(length));
    randombytes_buf(random.bytes.data(), random.bytes.size());
    return thesis_bytes_from_raw(reinterpret_cast<const char *>(random.bytes.data()), length);
  });
}
extern "C" void *thesis_crypto_password_hash_raw(void *, const void *password,
                                                int64_t ops, int64_t memory, int64_t *error) noexcept {
  using namespace thesis::crypto;
  return boundary(error, [&]() -> void * {
    if (!bounded(password) || !validBudgets(ops, memory)) {
      setError(error, Error::ResourceLimit); return nullptr;
    }
    std::array<char, crypto_pwhash_STRBYTES> hash{};
    if (crypto_pwhash_str_alg(hash.data(), thesis_bytes_data(password),
        static_cast<unsigned long long>(thesis_bytes_length(password)),
        static_cast<unsigned long long>(ops), static_cast<size_t>(memory), crypto_pwhash_ALG_ARGON2ID13)) {
      setError(error, Error::OutOfMemory); return nullptr;
    }
    return const_cast<void *>(thesis_text_from_utf8(hash.data(), static_cast<int64_t>(std::strlen(hash.data()))));
  });
}
extern "C" int64_t thesis_crypto_password_verify_raw(const void *hash, const void *password,
                                                     int64_t ops, int64_t memory, int64_t *error) noexcept {
  using namespace thesis::crypto;
  setError(error, success);
  if (!initialize()) { setError(error, Error::InvalidState); return -1; }
  if (!hash || !bounded(password) || !validBudgets(ops, memory)) {
    setError(error, Error::ResourceLimit); return -1;
  }
  const auto size = thesis_text_byte_length(hash);
  if (size <= 0 || size >= crypto_pwhash_STRBYTES) { setError(error, Error::InvalidInput); return -1; }
  // Parse only the costs before dispatch. The provider authenticates the full
  // encoded syntax, but may otherwise allocate attacker-selected memory first.
  const char *encoded = thesis_text_data(hash);
  unsigned long long encodedMemory = 0, encodedOps = 0, parallelism = 0;
  int prefixEnd = 0;
  if (std::memchr(encoded, 0, static_cast<size_t>(size)) ||
      std::sscanf(encoded, "$argon2id$v=19$m=%llu,t=%llu,p=%llu$%n",
                   &encodedMemory, &encodedOps, &parallelism, &prefixEnd) != 3 || !prefixEnd ||
      encodedMemory == 0 || encodedOps == 0 || parallelism != 1) {
    setError(error, Error::InvalidInput); return -1;
  }
  if (encodedMemory > static_cast<unsigned long long>(memory / 1024) ||
      encodedOps > static_cast<unsigned long long>(ops)) {
    setError(error, Error::ResourceLimit); return -1;
  }
  return crypto_pwhash_str_verify(encoded, thesis_bytes_data(password),
      static_cast<unsigned long long>(thesis_bytes_length(password))) == 0 ? 1 : 0;
}
