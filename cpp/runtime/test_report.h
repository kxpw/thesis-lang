#pragma once

#include <cstdint>
#include "value_type.h"

extern "C" {
// sink is an opaque runtime-owned string builder. All formatting borrows values.
void thesis_format_raw(void *sink, const char *text) noexcept;
void thesis_format_int(void *sink, int64_t value) noexcept;
void thesis_format_text(void *sink, const void *text) noexcept;
void thesis_format_collection(void *sink, void *handle) noexcept;
// 6.4 派生：`derive Show` 需要把同一个渲染器的输出收成 `Text`。
// `new` 造一个 sink，`finish` 消费它并返回 Text（所有权归调用方）。
void *thesis_format_sink_new() noexcept;
void *thesis_format_sink_finish(void *sink) noexcept;
// Native collection storage contains std::string bytes, not Thesis Text headers.
void thesis_format_quoted_bytes(void *sink, const char *bytes, int64_t length) noexcept;

/// 只跑某个 example 的模式（THESIS_EXAMPLE_INDEX>=0）；否则返回 -1。
int64_t thesis_test_only(void) noexcept;
void *thesis_test_open(const char *utf8Path, int64_t count) noexcept;
void *thesis_test_open_leak(const char *utf8Path, int64_t count) noexcept;
void thesis_test_leaks(void *writer, int64_t index,
                       int64_t before_objects, int64_t after_objects,
                       uint64_t before_bytes, uint64_t after_bytes) noexcept;
void thesis_test_record(void *writer, int64_t index, int64_t passed,
                        const ThesisValueType *type, const void *actual,
                        const void *expected) noexcept;
void thesis_test_close(void *writer) noexcept;
}
