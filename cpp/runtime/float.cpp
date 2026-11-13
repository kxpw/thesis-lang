#include "float.h"
#include "trap.h"
#include "float_format.h"
#include "memory.h"
#include "test_report.h"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <system_error>

namespace {
[[noreturn]] void failed() noexcept {
  thesis_trap("运行时内部错误", nullptr, 0, nullptr);
}
}

extern "C" void *thesis_text_from_float(double value) noexcept {
  try {
    const auto text = thesis_runtime::formatFloat(value);
    return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
  } catch (...) { failed(); }
}

extern "C" int64_t thesis_text_parse_float(const void *text, double *out) noexcept {
  if (!out) return 0;
  const char *begin = thesis_text_data(text);
  const char *end = begin + thesis_text_byte_length(text);
  double value = 0.0;
  if (!thesis_runtime::parseFloat(begin, end, value)) return 0;
  *out = value;
  return 1;
}

extern "C" void thesis_format_float(void *sink, double value) noexcept {
  try {
    const auto text = thesis_runtime::formatFloat(value);
    thesis_format_raw(sink, text.c_str());
  } catch (...) { failed(); }
}
