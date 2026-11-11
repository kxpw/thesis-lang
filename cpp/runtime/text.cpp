#include "memory.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>

namespace {
[[noreturn]] void fail(const char *message) noexcept {
  std::fprintf(stderr, "thesis text error: %s\n", message);
  std::abort();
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
extern "C" void *thesis_env_get(const void *name, const void *fallback) noexcept {
  return boundary([&] {
    const char *value = std::getenv(thesis_text_data(name));
    return makeText(value ? value : thesis_text_data(fallback));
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
  return std::strcmp(thesis_text_data(a), thesis_text_data(b)) == 0;
}
extern "C" int64_t thesis_text_compare(const void *a, const void *b) noexcept {
  return std::strcmp(thesis_text_data(a), thesis_text_data(b));
}
extern "C" int64_t thesis_text_len(const void *text) noexcept {
  const char *data = thesis_text_data(text);
  const auto n = static_cast<int64_t>(std::strlen(data));
  int64_t count = 0;
  for (int64_t i = 0; i < n; i += cpWidth(data, i, n)) ++count;
  return count;
}
extern "C" void *thesis_text_slice(const void *text, int64_t begin, int64_t end) noexcept {
  return boundary([&] {
    const char *data = thesis_text_data(text);
    if (begin < 0) begin = 0;
    if (end < 0) end = 0;
    const auto n = static_cast<int64_t>(std::strlen(data));
    int64_t i = 0, cp = 0, from = n, to = n;
    while (i < n) {
      if (cp == begin) from = i;
      if (cp == end) { to = i; break; }
      i += cpWidth(data, i, n);
      ++cp;
    }
    if (cp == begin) from = i;
    if (cp == end) to = i;
    return makeText(from > to ? std::string() : std::string(data).substr(
        static_cast<size_t>(from), static_cast<size_t>(to - from)));
  });
}
extern "C" bool thesis_text_contains(const void *text, const void *needle) noexcept {
  return std::strstr(thesis_text_data(text), thesis_text_data(needle)) != nullptr;
}
extern "C" void *thesis_text_from_int(int64_t value) noexcept {
  return boundary([&] { return makeText(std::to_string(value)); });
}
extern "C" int64_t thesis_text_int(const void *text, int64_t fallback) noexcept {
  const char *data = thesis_text_data(text);
  const char *p = data;
  if (*p == '+' || *p == '-') ++p;
  if (!*p) return fallback;
  for (const char *q = p; *q; ++q) if (*q < '0' || *q > '9') return fallback;
  errno = 0;
  const long long value = std::strtoll(data, nullptr, 10);
  return errno == ERANGE ? fallback : static_cast<int64_t>(value);
}
