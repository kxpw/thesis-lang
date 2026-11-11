#pragma once

#include <charconv>
#include <cmath>
#include <limits>
#include <string_view>

#include "../../runtime/float_format.h"

namespace thesis {
static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559,
              "Float requires IEEE binary64");

// One locale-independent, full-range parser for Float token and constant text
// conversion. Literal callers additionally require finite values. Range errors
// (including values rounding below the representable subnormal range) are never
// guessed from exponent spelling or silently replaced with zero.
inline bool parseFloatText(std::string_view text, double &value) {
  return thesis_runtime::parseFloat(text.data(), text.data() + text.size(), value);
}

using thesis_runtime::formatFloat;
using thesis_runtime::formatFloatLiteral;
}  // namespace thesis
