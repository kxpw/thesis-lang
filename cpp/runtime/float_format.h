#pragma once

#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string>
#include <system_error>

#ifdef __APPLE__
#include <cerrno>
#include <cfenv>
#include <cstdlib>
#include <xlocale.h>
#endif

namespace thesis_runtime {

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
inline bool parseFloat(const char *begin, const char *end, double &out) {
  if (begin == end) return false;
  if (*begin == '+') {
    ++begin;
    if (begin == end || *begin == '+' || *begin == '-') return false;
  }
  double parsed = 0.0;
#ifdef __APPLE__
  // Apple libc++ lacks floating-point from_chars on macOS 15. Match its
  // grammar by rejecting leading whitespace and C-style hexadecimal numbers.
  if (*begin == ' ' || (*begin >= '\t' && *begin <= '\r')) return false;
  const char *digits = begin + (*begin == '-');
  if (end - digits >= 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) return false;
  static const locale_t cLocale = newlocale(LC_NUMERIC_MASK, "C", nullptr);
  if (!cLocale) return false;
  const std::string text(begin, end);
  char *parsedEnd = nullptr;
  std::fenv_t environment;
  if (std::feholdexcept(&environment) != 0) return false;
  if (std::fesetround(FE_TONEAREST) != 0) {
    std::fesetenv(&environment);
    return false;
  }
  const int savedErrno = errno;
  errno = 0;
  parsed = strtod_l(text.c_str(), &parsedEnd, cLocale);
  const bool outOfRange = errno == ERANGE && (parsed == 0.0 || !std::isfinite(parsed));
  errno = savedErrno;
  std::fesetenv(&environment);
  // A rounded, nonzero subnormal is representable even when strtod sets ERANGE.
  if (outOfRange || parsedEnd != text.c_str() + text.size()) return false;
#else
  const auto result = std::from_chars(begin, end, parsed, std::chars_format::general);
  if (result.ec != std::errc{} || result.ptr != end) return false;
#endif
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
