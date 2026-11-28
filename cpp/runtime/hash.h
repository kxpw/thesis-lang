#pragma once

// Hashing for Map/Set keys.
//
// A hash value is never visible to a program: Map and Set iterate in insertion
// order, and nothing in the language returns a hash. The only contract is the
// one equality imposes: two keys that compare equal must hash equal. Everything
// else (the constants, the byte order of the loads) is free to change.
//
// The functions are not keyed. An attacker who controls the keys can still build
// collisions and push a table back to linear probing, which is what every lookup
// cost before there was a hash table at all. Seeding belongs here if that needs
// to change: `word` and `bytes` are the only two places a seed would enter.

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace thesis_runtime::hash {

constexpr uint64_t kK0 = 0xa0761d6478bd642full;
constexpr uint64_t kK1 = 0xe7037ed1a0b428dbull;
constexpr uint64_t kK2 = 0x8ebc6af09c88c6e3ull;

/// 64 x 64 -> 128 bits.
inline void multiply(uint64_t a, uint64_t b, uint64_t &low, uint64_t &high) noexcept {
#if defined(_MSC_VER) && defined(_M_X64)
  low = _umul128(a, b, &high);
#elif defined(_MSC_VER) && defined(_M_ARM64)
  low = a * b;
  high = __umulh(a, b);
#elif defined(__SIZEOF_INT128__)
  const __uint128_t product = static_cast<__uint128_t>(a) * b;
  low = static_cast<uint64_t>(product);
  high = static_cast<uint64_t>(product >> 64);
#else
  const uint64_t a0 = a & 0xffffffffull, a1 = a >> 32;
  const uint64_t b0 = b & 0xffffffffull, b1 = b >> 32;
  const uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
  const uint64_t middle = (p00 >> 32) + (p01 & 0xffffffffull) + (p10 & 0xffffffffull);
  low = (middle << 32) | (p00 & 0xffffffffull);
  high = p11 + (p01 >> 32) + (p10 >> 32) + (middle >> 32);
#endif
}

/// Both halves of the product folded together: every input bit reaches the low
/// bits of the result, which is where a power-of-two table takes its index from.
inline uint64_t fold(uint64_t a, uint64_t b) noexcept {
  uint64_t low = 0, high = 0;
  multiply(a, b, low, high);
  return low ^ high;
}

/// One machine word. Also the last step for a hash composed from parts, so a
/// weak combination (or a raw integer) still spreads over the whole table.
inline uint64_t word(uint64_t value) noexcept { return fold(value ^ kK0, kK1); }

inline uint64_t load64(const unsigned char *p) noexcept {
  uint64_t value;
  std::memcpy(&value, p, sizeof value);
  return value;
}
inline uint64_t load32(const unsigned char *p) noexcept {
  uint32_t value;
  std::memcpy(&value, p, sizeof value);
  return value;
}

/// Bytes by content. Up to 16 bytes take two multiplications; longer inputs take
/// one more per 16 bytes. The length is mixed in, so "a" and "a\0" differ.
inline uint64_t bytes(const void *data, size_t length) noexcept {
  const auto *p = static_cast<const unsigned char *>(data);
  uint64_t state = kK2;
  uint64_t a = 0, b = 0;
  if (length <= 16) {
    if (length >= 4) {
      // Four overlapping 32-bit loads cover every length from 4 to 16.
      const size_t step = (length >> 3) << 2;
      a = (load32(p) << 32) | load32(p + step);
      b = (load32(p + length - 4) << 32) | load32(p + length - 4 - step);
    } else if (length > 0) {
      a = (static_cast<uint64_t>(p[0]) << 16) | (static_cast<uint64_t>(p[length >> 1]) << 8) |
          p[length - 1];
    }
  } else {
    size_t left = length;
    while (left > 16) {
      state = fold(load64(p) ^ kK1, load64(p + 8) ^ state);
      p += 16;
      left -= 16;
    }
    // The last 16 bytes; they may overlap what the loop already consumed.
    a = load64(p + left - 16);
    b = load64(p + left - 8);
  }
  uint64_t low = 0, high = 0;
  multiply(a ^ kK1, b ^ state, low, high);
  return fold(low ^ kK0 ^ static_cast<uint64_t>(length), high ^ kK1);
}

}  // namespace thesis_runtime::hash
