#pragma once

#include <charconv>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>

#if defined(__APPLE__)
#include <cerrno>
#include <cstdlib>
#include <locale.h>
#include <xlocale.h>
#endif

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
#if defined(__APPLE__)
  // Xcode 16's libc++ implements integral from_chars but not the floating-point
  // overload. strtod_l with the C locale keeps parsing locale-independent and
  // preserves the full binary64 range. Reject the leading whitespace that
  // from_chars would also reject.
  if (*begin == ' ' || *begin == '\t' || *begin == '\n' || *begin == '\r' ||
      *begin == '\f' || *begin == '\v')
    return false;
  const std::string text(begin, end);
  // strtod accepts C99 hex floats; from_chars general does not. Keep the
  // language's decimal-only literal grammar.
  if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    return false;
  static locale_t cLocale = newlocale(LC_NUMERIC_MASK, "C", nullptr);
  if (cLocale == nullptr) return false;
  // strtod honours the current rounding mode; the language requires IEEE
  // round-to-nearest for literals, and from_chars ignores the mode. Pin it.
  const int savedRounding = std::fegetround();
  if (savedRounding != FE_TONEAREST) std::fesetround(FE_TONEAREST);
  errno = 0;
  char *parsedEnd = nullptr;
  const double value = strtod_l(text.c_str(), &parsedEnd, cLocale);
  if (savedRounding != FE_TONEAREST) std::fesetround(savedRounding);
  if (parsedEnd != text.c_str() + text.size()) return false;
  // strtod sets ERANGE for both overflow and subnormal underflow. A subnormal
  // (5e-324) is a valid binary64 value; only overflow and underflow-to-zero
  // are outside the language's finite range.
  if (errno == ERANGE && (value == 0.0 || std::isinf(value))) return false;
  out = value;
  return true;
#else
  double parsed = 0.0;
  const auto result = std::from_chars(begin, end, parsed, std::chars_format::general);
  if (result.ec != std::errc{} || result.ptr != end) return false;
  out = parsed;
  return true;
#endif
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
