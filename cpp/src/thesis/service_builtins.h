#pragma once

#include <algorithm>
#include <array>
#include <string>

namespace thesis {
/// Single source of names for parser, imports, type checking, and emission.
inline const std::array<const char *, 10> &serviceBuiltinNames() {
  static const std::array<const char *, 10> names{{
    "gzip_compress", "gzip_decompress", "zstd_compress", "zstd_decompress",
    "crypto_sha256", "crypto_seal", "crypto_open", "crypto_random_bytes",
    "crypto_password_hash", "crypto_password_verify"}};
  return names;
}
/// True for a compiler-provided service codec/crypto value operation.
inline bool isServiceBuiltinName(const std::string &name) {
  const auto &names = serviceBuiltinNames();
  return std::any_of(names.begin(), names.end(), [&](const char *candidate) { return name == candidate; });
}
/// Entropy consumers require explicit Foreign authorization in their signature.
inline bool serviceNeedsForeign(const std::string &name) {
  return name == "crypto_random_bytes" || name == "crypto_password_hash";
}
/// Compression error names in runtime-code order.
inline const std::array<const char *, 7> &compressionErrorNames() {
  static const std::array<const char *, 7> names{{"InvalidData", "OutputLimit", "InvalidLevel",
    "OutOfMemory", "InvalidState", "Truncated", "TrailingData"}};
  return names;
}
/// Crypto error names in runtime-code order.
inline const std::array<const char *, 7> &cryptoErrorNames() {
  static const std::array<const char *, 7> names{{"InvalidKey", "InvalidNonce", "Authentication",
    "InvalidInput", "ResourceLimit", "OutOfMemory", "InvalidState"}};
  return names;
}
} // namespace thesis
