#include "memory.h"
#include "trap.h"
#include "int_parse.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
[[noreturn]] void fail(const char *message) noexcept {
  (void)message;
  thesis_trap("运行时内部错误", nullptr, 0, nullptr);
}
template<class F> auto boundary(F f) noexcept -> decltype(f()) {
  try { return f(); }
  catch (...) { fail("text operation failed"); }
}
uint64_t textSize(const void *payload) {
  const int64_t length = thesis_text_byte_length(payload);
  return static_cast<uint64_t>(length) + 9;
}
void *makeText(const std::string &text) {
  if (text.size() > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) fail("Text is too large");
  return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
}
int64_t cpWidth(const char *s, int64_t i, int64_t n) noexcept {
  const auto b = static_cast<unsigned char>(s[i]);
  auto cont = [&](int64_t at) { return at < n && (static_cast<unsigned char>(s[at]) & 0xc0) == 0x80; };
  if (b < 0x80) return 1;
  if ((b & 0xe0) == 0xc0 && cont(i + 1)) return 2;
  if ((b & 0xf0) == 0xe0 && cont(i + 1) && cont(i + 2)) return 3;
  if ((b & 0xf8) == 0xf0 && cont(i + 1) && cont(i + 2) && cont(i + 3)) return 4;
  return 1;
}
}

extern const ThesisHeapTypeInfo thesis_text_heap_type{0, textSize, nullptr, nullptr};

extern "C" const char *thesis_text_data(const void *text) noexcept {
  if (!text) fail("null Text");
  return static_cast<const char *>(text) + sizeof(int64_t);
}
extern "C" int64_t thesis_text_byte_length(const void *text) noexcept {
  if (!text || *static_cast<const int64_t *>(text) < 0) fail("invalid Text length");
  return *static_cast<const int64_t *>(text);
}
extern "C" void *thesis_text_from_utf8(const char *bytes, int64_t length) noexcept {
  if (length < 0 || (!bytes && length)) fail("invalid Text byte range");
  auto *payload = static_cast<int64_t *>(thesis_alloc(THESIS_HEAP_TEXT, static_cast<uint64_t>(length) + 9));
  *payload = length;
  auto *data = reinterpret_cast<char *>(payload + 1);
  if (length) std::memcpy(data, bytes, static_cast<size_t>(length));
  data[length] = '\0';
  return payload;
}
extern "C" void *thesis_concat(const void *a, const void *b) noexcept {
  return boundary([&] { return makeText(std::string(thesis_text_data(a)) + thesis_text_data(b)); });
}
// A missing variable is null, not a sentinel string: the caller wraps the
// result in Option<Text>. An empty value is present (Some("")).
extern "C" void *thesis_env_get(const void *name) noexcept {
  return boundary([&]() -> void * {
    const char *key = thesis_text_data(name);
#ifdef _WIN32
    // getenv 看不见空字符串值;用 GetLastError 区分「未设置」和「设为空」。
    SetLastError(ERROR_SUCCESS);
    char stack[256];
    const DWORD n = GetEnvironmentVariableA(key, stack, sizeof(stack));
    if (n == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND) return nullptr;
    if (n < sizeof(stack)) return makeText(std::string(stack, n));
    std::string value(n, '\0');
    const DWORD m = GetEnvironmentVariableA(key, value.data(), n);
    value.resize(m);
    return makeText(value);
#else
    const char *value = std::getenv(key);
    return value ? makeText(value) : nullptr;
#endif
  });
}
extern "C" void *thesis_path_join(const void *base, const void *child) noexcept {
  return boundary([&] {
    return makeText((std::filesystem::path(thesis_text_data(base)) /
        std::filesystem::path(thesis_text_data(child))).generic_string());
  });
}
extern "C" void *thesis_path_name(const void *path) noexcept {
  return boundary([&] { return makeText(std::filesystem::path(thesis_text_data(path)).filename().generic_string()); });
}
extern "C" int64_t thesis_text_equal(const void *a, const void *b) noexcept {
  // 按**字节长度**比,不用 `strcmp`:`Text` 可以含 NUL(ROADMAP §10 第 1 条),
  // `strcmp` 会在第一个 NUL 处截断,把 `"a\0b"` 和 `"a\0c"` 判成相等。
  const int64_t na = thesis_text_byte_length(a);
  const int64_t nb = thesis_text_byte_length(b);
  if (na != nb) return 0;
  return std::memcmp(thesis_text_data(a), thesis_text_data(b), static_cast<size_t>(na)) == 0;
}
extern "C" int64_t thesis_text_compare(const void *a, const void *b) noexcept {
  // 定序按 `memcmp`(无符号字节序),不是 `strcmp` 的语言环境序:
  // 标准②要求三平台结果逐字节相同,语言环境排序做不到。
  const int64_t na = thesis_text_byte_length(a);
  const int64_t nb = thesis_text_byte_length(b);
  const int64_t n = na < nb ? na : nb;
  const int order = std::memcmp(thesis_text_data(a), thesis_text_data(b), static_cast<size_t>(n));
  if (order != 0) return order < 0 ? -1 : 1;
  if (na == nb) return 0;
  return na < nb ? -1 : 1;
}
extern "C" int64_t thesis_text_len(const void *text) noexcept {
  const char *data = thesis_text_data(text);
  const auto n = thesis_text_byte_length(text);
  int64_t count = 0;
  for (int64_t i = 0; i < n; i += cpWidth(data, i, n)) ++count;
  return count;
}
extern "C" void *thesis_text_slice(const void *text, int64_t begin, int64_t end) noexcept {
  return boundary([&] {
    const char *data = thesis_text_data(text);
    if (begin < 0) begin = 0;
    if (end < 0) end = 0;
    const auto n = thesis_text_byte_length(text);
    int64_t i = 0, cp = 0, from = n, to = n;
    while (i < n) {
      if (cp == begin) from = i;
      if (cp == end) { to = i; break; }
      i += cpWidth(data, i, n);
      ++cp;
    }
    if (cp == begin) from = i;
    if (cp == end) to = i;
    return makeText(from > to ? std::string() : std::string(data, static_cast<size_t>(n)).substr(
        static_cast<size_t>(from), static_cast<size_t>(to - from)));
  });
}
extern "C" bool thesis_text_contains(const void *text, const void *needle) noexcept {
  // 同样不能用 `strstr`(NUL 截断)。用 `std::string_view` 的 `find`,
  // 它按长度处理,和 `Text` 的语义一致。
  const auto haystack = std::string_view(thesis_text_data(text),
                                         static_cast<size_t>(thesis_text_byte_length(text)));
  const auto pin = std::string_view(thesis_text_data(needle),
                                    static_cast<size_t>(thesis_text_byte_length(needle)));
  return haystack.find(pin) != std::string_view::npos;
}
extern "C" void *thesis_text_from_int(int64_t value) noexcept {
  return boundary([&] { return makeText(std::to_string(value)); });
}
extern "C" int64_t thesis_text_parse_int(const void *text, int64_t *out) noexcept {
  if (!out) return 0;
  const char *begin = thesis_text_data(text);
  const char *end = begin + thesis_text_byte_length(text);
  int64_t value = 0;
  if (!thesis_runtime::parseInt(begin, end, value)) return 0;
  *out = value;
  return 1;
}
