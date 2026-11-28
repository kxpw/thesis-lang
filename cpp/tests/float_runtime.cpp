#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cfenv>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

#include "../runtime/float.h"
#include "../runtime/float_format.h"
#include "runtime_test_types.h"

namespace {
uint64_t bits(double value) { uint64_t result; std::memcpy(&result, &value, sizeof(result)); return result; }
double value(uint64_t pattern) { double result; std::memcpy(&result, &pattern, sizeof(result)); return result; }
void roundTrip(double original) {
  const auto before = thesis_live_objects();
  const auto beforeBytes = thesis_live_bytes();
  {
    runtime_test::Owner text(thesis_text_from_float(original));
    double parsed = 123.0;
    assert(thesis_text_parse_float(text, &parsed) == 1);
    assert(bits(parsed) == bits(original));
    std::string shown;
    thesis_format_float(&shown, original);
    assert(shown == thesis_text_data(text));
  }
  thesis_drain();
  assert(thesis_live_objects() == before && thesis_live_bytes() == beforeBytes);
}
}

void test_float_runtime() {
  const auto before = thesis_live_objects();
  const auto beforeBytes = thesis_live_bytes();
  // Named IEEE edges, both signs, normal/subnormal and maximum finite values.
  for (double number : {0.0, -0.0, 1.0, -1.0, 0.1, 1.5,
       std::numeric_limits<double>::min(), -std::numeric_limits<double>::min(),
       std::numeric_limits<double>::denorm_min(), -std::numeric_limits<double>::denorm_min(),
       std::numeric_limits<double>::max(), -std::numeric_limits<double>::max()}) roundTrip(number);
  uint64_t state = 0x9e3779b97f4a7c15ULL;
  size_t finite = 0;
  while (finite < 10000) {
    state ^= state >> 12; state ^= state << 25; state ^= state >> 27;
    const uint64_t pattern = state * 0x2545f4914f6cdd1dULL;
    if ((pattern & 0x7ff0000000000000ULL) == 0x7ff0000000000000ULL) continue;
    roundTrip(value(pattern));
    ++finite;
  }
  using runtime_test::Text;
  for (const auto &invalid : {"", " ", " 1.5", "1.5 ", "1.5tail", "0x1.8p2", "+", "--1", "+-1", "1e9999", "1e-9999"}) {
    double out = 77.0;
    assert(thesis_text_parse_float(Text(invalid), &out) == 0 && out == 77.0);
  }
  const char withNul[] = {'1', '.', '5', '\0', 'x'};
  runtime_test::Owner binary(thesis_text_from_utf8(withNul, sizeof(withNul)));
  double out = 77.0;
  assert(thesis_text_parse_float(binary, &out) == 0 && out == 77.0);
  for (const auto &valid : {"1.5", "+1.5", "-2", "1e3"}) {
    assert(thesis_text_parse_float(Text(valid), &out) == 1);
  }
  // Exercise both sides of the short-decimal bounds. Use from_chars as the
  // oracle so even negative zero and adjacent rounded values are checked.
  for (const char *spelling : {"-.0", ".5", "1.", "9007199254740992",
       "9007199254740993", "900719925474099.1", "900719925474099.3",
       ".123456789012345", ".1234567890123456", "99999999999999999",
       "00000000000000000.1"}) {
    const char *end = spelling + std::strlen(spelling);
    double expected = 0;
#if defined(__APPLE__)
    // Apple libc++ 17 has no floating-point from_chars; strtod is the oracle.
    char *referenceEnd = nullptr;
    expected = std::strtod(spelling, &referenceEnd);
    assert(referenceEnd == end);
#else
    const auto reference = std::from_chars(spelling, end, expected);
    assert(reference.ec == std::errc{} && reference.ptr == end);
#endif
    assert(thesis_text_parse_float(Text(spelling), &out) == 1 && bits(out) == bits(expected));
  }
  // A foreign caller may have changed the rounding direction. Inexact short
  // decimals must still parse just as they do under the default mode.
  const int savedRounding = std::fegetround();
  if (savedRounding != -1) {
    for (const int mode : {FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO}) {
      if (std::fesetround(mode) != 0) continue;
      assert(thesis_text_parse_float(Text("0.1"), &out) == 1 && bits(out) == bits(0.1));
      assert(thesis_text_parse_float(Text("-0.1"), &out) == 1 && bits(out) == bits(-0.1));
    }
    assert(std::fesetround(savedRounding) == 0);
  }
  for (const auto &pair : {std::pair<const char *, double>{"inf", std::numeric_limits<double>::infinity()},
                         {"-inf", -std::numeric_limits<double>::infinity()}}) {
    assert(thesis_text_parse_float(Text(pair.first), &out) == 1 && out == pair.second);
    runtime_test::Owner text(thesis_text_from_float(pair.second));
    assert(std::strcmp(thesis_text_data(text), pair.first) == 0);
  }
  assert(thesis_text_parse_float(Text("nan"), &out) == 1 && std::isnan(out));
  runtime_test::Owner nanText(thesis_text_from_float(std::numeric_limits<double>::quiet_NaN()));
  assert(std::strcmp(thesis_text_data(nanText), "nan") == 0);
  assert(thesis_text_parse_float(Text("1"), nullptr) == 0);
  assert(thesis_runtime::formatFloatLiteral(2.0) == "2.0");
  assert(thesis_runtime::formatFloatLiteral(-0.0) == "-0.0");
  // Locale changes are confined to this standalone native test process.
  const char *locale = std::setlocale(LC_NUMERIC, nullptr);
  const std::string saved = locale ? locale : "C";
  for (const auto &candidate : {"de-DE", "de_DE.UTF-8", "German_Germany.1252"}) {
    if (std::setlocale(LC_NUMERIC, candidate)) {
      assert(thesis_runtime::formatFloat(1.5) == "1.5");
      assert(thesis_text_parse_float(Text("1.5"), &out) == 1 && out == 1.5);
      assert(thesis_text_parse_float(Text("1,5"), &out) == 0);
      break;
    }
  }
  std::setlocale(LC_NUMERIC, saved.c_str());
  // Locals still holding two Text owners are dropped when the scope exits. Each
  // randomized round-trip above already proved its own complete RC baseline.
  assert(thesis_live_objects() == before + 2);
  assert(thesis_live_bytes() > beforeBytes);
}
