#pragma once

#include <charconv>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>

#if defined(_M_X64) && !defined(_M_ARM64EC)
#include <xmmintrin.h>
#endif

namespace thesis_runtime {

inline bool floatDivisionRoundsToNearest() noexcept {
#if defined(_M_X64) && !defined(_M_ARM64EC)
  // Windows x64 uses MXCSR, not the x87 control word, for scalar doubles.
  return (_mm_getcsr() & _MM_ROUND_MASK) == _MM_ROUND_NEAREST;
#else
  return std::fegetround() == FE_TONEAREST;
#endif
}

// Locale-independent shortest round-trippable binary64 text. NaN payloads are
// deliberately not serialized; finite values (including signed zero) round-trip.
inline std::string formatFloat(double value) {
  if (std::isnan(value)) return "nan";
  if (std::isinf(value)) return std::signbit(value) ? "-inf" : "inf";
  char buffer[128];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                    std::chars_format::general);
  if (result.ec != std::errc{}) throw std::runtime_error("Float formatting failed");
  return std::string(buffer, result.ptr);
}

// Full-range text parsing, shared with constant evaluation. No locale, trimming
// or C-string truncation. An optional leading '+' follows existing Int parsing.
//
// In a short plain decimal, collect the digits as an exact integer. Check the
// binary64 and scale bounds once, not per digit. A nonintegral quotient is
// rounded by hardware, so defer to from_chars outside round-to-nearest mode.
inline bool parseFloat(const char *begin, const char *end, double &out) {
  if (begin == end) return false;
  if (*begin == '+') {
    ++begin;
    if (begin == end || *begin == '+' || *begin == '-') return false;
  }
  const bool negative = *begin == '-';
  const char *digits = begin + negative;
  // 17 decimal digits fit in uint64_t, even before checking the 2^53 bound.
  if (end - digits <= 17) {
    const char *p = digits;
    uint64_t mantissa = 0;
    auto scanDigits = [&] {
      while (p != end && *p >= '0' && *p <= '9') {
        mantissa = mantissa * 10 + static_cast<unsigned>(*p++ - '0');
      }
    };
    scanDigits();
    const bool integerDigits = p != digits;
    int fractionDigits = 0;
    if (p != end && *p == '.') {
      const char *fraction = ++p;
      scanDigits();
      fractionDigits = static_cast<int>(p - fraction);
    }
    if (p == end && (integerDigits || fractionDigits) && mantissa <= (1ULL << 53) &&
        fractionDigits <= 15 && (!fractionDigits || floatDivisionRoundsToNearest())) {
      static constexpr double kPow10[16] = {
          1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7,
          1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15};
      double parsed = static_cast<double>(mantissa);
      if (fractionDigits) parsed /= kPow10[fractionDigits];
      out = negative ? -parsed : parsed;
      return true;
    }
  }
  double parsed = 0.0;
  const auto result = std::from_chars(begin, end, parsed, std::chars_format::general);
  if (result.ec != std::errc{} || result.ptr != end) return false;
  out = parsed;
  return true;
}

// Source literals must retain a decimal point so reformatting never turns a
// Float into Int. Runtime conversion/display need not keep that extra spelling.
inline std::string formatFloatLiteral(double value) {
  std::string text = formatFloat(value);
  if (!std::isfinite(value)) throw std::runtime_error("non-finite Float is not a source literal");
  const auto exponent = text.find_first_of("eE");
  if (text.find('.') == std::string::npos) {
    if (exponent == std::string::npos) text += ".0";
    else text.insert(exponent, ".0");
  }
  return text;
}

}  // namespace thesis_runtime
