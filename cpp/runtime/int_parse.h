#pragma once

#include <cstdint>

namespace thesis_runtime {
// One Int parser shared by the runtime and example constant evaluation:
// optional sign, decimal digits, full signed 64-bit range. Anything else
// (empty, spaces, hex, overflow) fails rather than guessing a value.
inline bool parseInt(const char *begin, const char *end, int64_t &value) {
  if (begin == end) return false;
  const char *p = begin;
  const bool negative = *p == '-';
  if (*p == '+' || *p == '-') ++p;
  if (p == end) return false;
  const uint64_t limit = negative ? 9223372036854775808ULL : 9223372036854775807ULL;
  uint64_t acc = 0;
  for (; p != end; ++p) {
    if (*p < '0' || *p > '9') return false;
    const uint64_t digit = static_cast<uint64_t>(*p - '0');
    if (acc > (limit - digit) / 10) return false;
    acc = acc * 10 + digit;
  }
  if (negative) value = acc == 9223372036854775808ULL ? INT64_MIN : -static_cast<int64_t>(acc);
  else value = static_cast<int64_t>(acc);
  return true;
}
}  // namespace thesis_runtime