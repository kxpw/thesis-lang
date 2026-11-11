#pragma once

#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string>
#include <system_error>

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
