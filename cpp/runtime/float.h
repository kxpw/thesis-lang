#pragma once

#include <cstdint>

extern "C" {
// Both APIs use the existing canonical Text layout and ownership conventions.
void *thesis_text_from_float(double value) noexcept;
// Parses the whole Text byte range, independently of locale. On failure leaves
// out unchanged. Out-pointer avoids platform-dependent aggregate C ABI returns.
int64_t thesis_text_parse_float(const void *text, double *out) noexcept;
// sink is the same opaque native string builder used by structural formatters.
void thesis_format_float(void *sink, double value) noexcept;
}
