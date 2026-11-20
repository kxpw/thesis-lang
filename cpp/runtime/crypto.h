#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace thesis::crypto {
/// Stable language error order; primitive-provider codes remain private.
enum class Error : int64_t {
  InvalidKey, InvalidNonce, Authentication, InvalidInput, ResourceLimit, OutOfMemory, InvalidState
};
/// A noncopyable key in sodium's guarded allocation, erased at destruction.
class SecretKey {
 public:
  /// Copy exactly 32 key bytes into the owned guarded allocation.
  SecretKey(const void *bytes, size_t length);
  ~SecretKey();
  SecretKey(SecretKey &&) noexcept;
  SecretKey &operator=(SecretKey &&) noexcept;
  SecretKey(const SecretKey &) = delete;
  SecretKey &operator=(const SecretKey &) = delete;
  /// Borrow the key only for a provider call; never retain or print it.
  const unsigned char *data() const noexcept;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
/// Authenticated sequential file records with a required final marker.
class SecretStream {
 public:
  /// Create an encrypting stream; header() returns its public random header.
  explicit SecretStream(const SecretKey &key);
  /// Create a decrypting stream from an exact provider header.
  SecretStream(const SecretKey &key, const void *header, size_t headerLength);
  ~SecretStream();
  SecretStream(SecretStream &&) noexcept;
  SecretStream &operator=(SecretStream &&) noexcept;
  SecretStream(const SecretStream &) = delete;
  SecretStream &operator=(const SecretStream &) = delete;
  /// Public file header; contains no private key material.
  const std::vector<unsigned char> &header() const noexcept;
  /// Encrypt one bounded record. final=true ends this stream.
  Error push(const void *input, size_t length, const void *aad, size_t aadLength,
             bool final, std::vector<unsigned char> &output) noexcept;
  /// Authenticate/decrypt one record; output is empty on any failure.
  Error pull(const void *input, size_t length, const void *aad, size_t aadLength,
             std::vector<unsigned char> &output, bool &final) noexcept;
  /// A decoded file is complete only after an authenticated final record.
  bool finished() const noexcept;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
/// Successful operations use this sentinel instead of an error variant.
constexpr Error success = static_cast<Error>(-1);
/// Active guarded key/state allocations, for resource regression assertions.
int64_t liveSecrets() noexcept;
} // namespace thesis::crypto

extern "C" {
/// Return an owned Bytes object on success, null + CryptoError on failure.
void *thesis_crypto_sha256_raw(const void *input, int64_t *error) noexcept;
void *thesis_crypto_seal_raw(const void *key, const void *nonce, const void *input,
                            const void *aad, int64_t *error) noexcept;
void *thesis_crypto_open_raw(const void *key, const void *nonce, const void *input,
                            const void *aad, int64_t *error) noexcept;
/// Entropy operations require Foreign authorization at the language boundary.
void *thesis_crypto_random_bytes_raw(void *foreign, int64_t length, int64_t *error) noexcept;
/// Argon2id hash as owned Text; explicit bounded cost and memory parameters.
void *thesis_crypto_password_hash_raw(void *foreign, const void *password,
                                     int64_t ops, int64_t memory, int64_t *error) noexcept;
/// Return 1/0 for match/mismatch, -1 + error for invalid/over-budget hashes.
int64_t thesis_crypto_password_verify_raw(const void *hash, const void *password,
                                         int64_t maxOps, int64_t maxMemory,
                                         int64_t *error) noexcept;
}
