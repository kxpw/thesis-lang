// ROADMAP 2.4 的文本算法。边界写在 text_ops.h 的开头。
//
// 为什么单独一个文件：`text.cpp` 管的是 `Text` 的**表示**（长度前缀、字面量、
// 与 C 字符串的边界），这里管的是**算法**（切分、查找、大小写）。两件事的读者
// 不同：改表示的人不该顺手改大小写表。

#include "text_ops.h"

#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "bytes.h"
#include "memory.h"
#include "trap.h"

namespace {

[[noreturn]] void fail(const char *message) noexcept {
  (void)message;
  thesis_trap("运行时内部错误", nullptr, 0, nullptr);
}

template <class F> auto boundary(F f) noexcept -> decltype(f()) {
  try {
    return f();
  } catch (...) {
    fail("text operation failed");
  }
}

int64_t byteLength(const void *text) { return thesis_text_byte_length(text); }
const char *data(const void *text) { return thesis_text_data(text); }

/// 一个码点的字节宽度；非法首字节按 1（和 `thesis_text_len` 的 `cpWidth` 一致）。
int64_t cpWidth(const char *s, int64_t i, int64_t n) noexcept {
  const auto b = static_cast<unsigned char>(s[i]);
  auto cont = [&](int64_t at) { return at < n && (static_cast<unsigned char>(s[at]) & 0xc0) == 0x80; };
  if (b < 0x80) return 1;
  if ((b & 0xe0) == 0xc0 && cont(i + 1)) return 2;
  if ((b & 0xf0) == 0xe0 && cont(i + 1) && cont(i + 2)) return 3;
  if ((b & 0xf8) == 0xf0 && cont(i + 1) && cont(i + 2) && cont(i + 3)) return 4;
  return 1;
}

/// 把一段字节按码点解码。非法字节给 U+FFFD，正好一个码点一个字节。
std::vector<uint32_t> decode(const char *s, int64_t n) {
  std::vector<uint32_t> out;
  out.reserve(static_cast<size_t>(n));
  for (int64_t i = 0; i < n;) {
    const auto b = static_cast<unsigned char>(s[i]);
    const int64_t width = cpWidth(s, i, n);
    uint32_t cp = 0xFFFD;
    if (b < 0x80) cp = b;
    else if (width == 2) cp = ((b & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
    else if (width == 3) cp = ((b & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                             (static_cast<unsigned char>(s[i + 2]) & 0x3F);
    else if (width == 4) cp = ((b & 0x07) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                              ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                              (static_cast<unsigned char>(s[i + 3]) & 0x3F);
    // 过度长编码、代理对、越界一律当非法（和 `fs_read` 的校验同一套判断）。
    if (width == 2 && cp < 0x80) cp = 0xFFFD;
    if (width == 3 && cp < 0x800) cp = 0xFFFD;
    if (width == 4 && cp < 0x10000) cp = 0xFFFD;
    if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
    if (cp > 0x10FFFF) cp = 0xFFFD;
    out.push_back(cp);
    i += width;
  }
  return out;
}

void encodeTo(std::string &out, uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

bool isSpace(uint32_t cp) {
  switch (cp) {
    case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x20:
    case 0x85: case 0xA0: case 0x1680:
    case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
      return true;
    default:
      return cp >= 0x2000 && cp <= 0x200A;
  }
}

/// simple case mapping：返回 0 表示没有映射。
uint32_t upperOf(uint32_t cp) {
  if (cp >= 'a' && cp <= 'z') return cp - 0x20;
  if (cp == 0xB5) return 0x39C;                       // µ -> Μ
  if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7) return cp - 0x20;
  if (cp == 0xFF) return 0x178;                       // ÿ -> Ÿ
  if (cp >= 0x100 && cp <= 0x137) return (cp & 1) ? cp - 1 : cp;   // 交替对
  if (cp >= 0x139 && cp <= 0x148) return (cp & 1) ? cp : cp + 1;
  if (cp >= 0x14A && cp <= 0x177) return (cp & 1) ? cp - 1 : cp;
  if (cp == 0x17A || cp == 0x17C || cp == 0x17E) return cp - 1;
  if (cp == 0x17F) return 0x17F;                      // ſ 没有简单大写对
  if (cp >= 0x3B1 && cp <= 0x3C1) return cp - 0x20;   // α..ρ
  if (cp == 0x3C2) return 0x3A3;                      // ς -> Σ
  if (cp >= 0x3C3 && cp <= 0x3CB) return cp - 0x20;
  if (cp >= 0x430 && cp <= 0x44F) return cp - 0x20;   // а..я
  if (cp >= 0x450 && cp <= 0x45F) return cp - 0x50;   // ѐ..џ
  return cp;
}

uint32_t lowerOf(uint32_t cp) {
  if (cp >= 'A' && cp <= 'Z') return cp + 0x20;
  if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 0x20;
  if (cp == 0x178) return 0xFF;
  if (cp >= 0x100 && cp <= 0x137) return (cp & 1) ? cp : cp + 1;
  if (cp >= 0x139 && cp <= 0x148) return (cp & 1) ? cp + 1 : cp;
  if (cp >= 0x14A && cp <= 0x177) return (cp & 1) ? cp : cp + 1;
  if (cp == 0x179 || cp == 0x17B || cp == 0x17D) return cp + 1;
  if (cp >= 0x391 && cp <= 0x3A1) return cp + 0x20;   // Α..Ρ
  if (cp >= 0x3A3 && cp <= 0x3AB) return cp + 0x20;   // Σ..Ϋ
  if (cp >= 0x410 && cp <= 0x42F) return cp + 0x20;
  if (cp >= 0x400 && cp <= 0x40F) return cp + 0x50;
  return cp;
}

/// 从一段 `List<Text>` 的载荷里读第 i 个元素（借用，不 retain）。
const void *listElement(const void *list, int64_t index) {
  const auto *payload = static_cast<const ThesisListPayload *>(list);
  const auto *slots = reinterpret_cast<const void *const *>(
      reinterpret_cast<const char *>(list) + sizeof(ThesisListPayload));
  return index < payload->count ? slots[index] : nullptr;
}

}  // namespace

extern "C" void *thesis_text_split(const void *s, const void *sep, uint32_t heap_type) noexcept {
  return boundary([&]() -> void * {
    if (!s || !sep) fail("null Text in split");
    const std::string_view hay(data(s), static_cast<size_t>(byteLength(s)));
    const std::string_view pin(data(sep), static_cast<size_t>(byteLength(sep)));
    std::vector<std::pair<int64_t, int64_t>> spans;
    if (pin.empty()) {
      spans.emplace_back(0, static_cast<int64_t>(hay.size()));
    } else {
      size_t start = 0;
      for (;;) {
        const size_t at = hay.find(pin, start);
        if (at == std::string_view::npos) break;
        spans.emplace_back(static_cast<int64_t>(start), static_cast<int64_t>(at));
        start = at + pin.size();
      }
      spans.emplace_back(static_cast<int64_t>(start), static_cast<int64_t>(hay.size()));
    }
    void *list = thesis_list_alloc(heap_type, static_cast<int64_t>(spans.size()),
                                   static_cast<int64_t>(sizeof(void *)));
    auto *payload = static_cast<ThesisListPayload *>(list);
    auto **slots = reinterpret_cast<void **>(reinterpret_cast<char *>(list) + sizeof(ThesisListPayload));
    for (size_t i = 0; i < spans.size(); ++i) {
      slots[i] = thesis_text_from_utf8(hay.data() + spans[i].first, spans[i].second - spans[i].first);
      payload->count = static_cast<int64_t>(i + 1);
    }
    return list;
  });
}

extern "C" void *thesis_text_join(const void *parts, const void *sep) noexcept {
  return boundary([&]() -> void * {
    if (!parts || !sep) fail("null List or separator in join");
    const auto *payload = static_cast<const ThesisListPayload *>(parts);
    const std::string_view pin(data(sep), static_cast<size_t>(byteLength(sep)));
    // 先量再拷：总长一次算清，只有一次分配。逐段 concat 会是 O(n²)。
    size_t total = 0;
    for (int64_t i = 0; i < payload->count; ++i) {
      const void *item = listElement(parts, i);
      total += static_cast<size_t>(byteLength(item));
    }
    if (payload->count > 1) total += pin.size() * static_cast<size_t>(payload->count - 1);
    std::string out;
    out.reserve(total);
    for (int64_t i = 0; i < payload->count; ++i) {
      if (i) out.append(pin.data(), pin.size());
      const void *item = listElement(parts, i);
      out.append(data(item), static_cast<size_t>(byteLength(item)));
    }
    return thesis_text_from_utf8(out.data(), static_cast<int64_t>(out.size()));
  });
}

extern "C" void *thesis_text_trim(const void *s) noexcept {
  return boundary([&]() -> void * {
    if (!s) fail("null Text in trim");
    const char *bytes = data(s);
    const int64_t n = byteLength(s);
    const auto cps = decode(bytes, n);
    size_t begin = 0, end = cps.size();
    while (begin < end && isSpace(cps[begin])) ++begin;
    while (end > begin && isSpace(cps[end - 1])) --end;
    // 码点下标 -> 字节下标：重新走一遍，避免再开一张表。
    int64_t from = n, to = n;
    for (int64_t i = 0, cp = 0, at = 0; at <= n; ++cp) {
      if (cp == static_cast<int64_t>(begin)) from = i;
      if (cp == static_cast<int64_t>(end)) { to = i; break; }
      if (i >= n) break;
      i += cpWidth(bytes, i, n);
      ++at;
    }
    if (from > to) from = to;
    return thesis_text_from_utf8(bytes + from, to - from);
  });
}

extern "C" int64_t thesis_text_starts_with(const void *s, const void *part) noexcept {
  if (!s || !part) fail("null Text in starts_with");
  const int64_t ns = byteLength(s), np = byteLength(part);
  if (np > ns) return 0;
  return std::memcmp(data(s), data(part), static_cast<size_t>(np)) == 0 ? 1 : 0;
}

extern "C" int64_t thesis_text_ends_with(const void *s, const void *part) noexcept {
  if (!s || !part) fail("null Text in ends_with");
  const int64_t ns = byteLength(s), np = byteLength(part);
  if (np > ns) return 0;
  return std::memcmp(data(s) + (ns - np), data(part), static_cast<size_t>(np)) == 0 ? 1 : 0;
}

extern "C" int64_t thesis_text_find(const void *s, const void *part, int64_t *out) noexcept {
  if (!out) return 0;
  if (!s || !part) fail("null Text in find");
  const std::string_view hay(data(s), static_cast<size_t>(byteLength(s)));
  const std::string_view pin(data(part), static_cast<size_t>(byteLength(part)));
  const size_t at = hay.find(pin);
  if (at == std::string_view::npos) return 0;
  // 字节下标 -> 码点下标。非法字节也算一个码点（和 `text_len` 一致）。
  int64_t count = 0;
  for (int64_t i = 0; i < static_cast<int64_t>(at);) i += cpWidth(hay.data(), i, static_cast<int64_t>(hay.size())), ++count;
  *out = count;
  return 1;
}

extern "C" void *thesis_text_replace(const void *s, const void *from, const void *to) noexcept {
  return boundary([&]() -> void * {
    if (!s || !from || !to) fail("null Text in replace");
    const std::string_view hay(data(s), static_cast<size_t>(byteLength(s)));
    const std::string_view pin(data(from), static_cast<size_t>(byteLength(from)));
    const std::string_view repl(data(to), static_cast<size_t>(byteLength(to)));
    if (pin.empty()) return thesis_text_from_utf8(hay.data(), static_cast<int64_t>(hay.size()));
    std::string out;
    size_t start = 0;
    for (;;) {
      const size_t at = hay.find(pin, start);
      if (at == std::string_view::npos) break;
      out.append(hay.data() + start, at - start);
      out.append(repl.data(), repl.size());
      start = at + pin.size();
    }
    out.append(hay.data() + start, hay.size() - start);
    return thesis_text_from_utf8(out.data(), static_cast<int64_t>(out.size()));
  });
}

extern "C" void *thesis_text_upper(const void *s) noexcept {
  return boundary([&]() -> void * {
    if (!s) fail("null Text in upper");
    const auto cps = decode(data(s), byteLength(s));
    std::string out;
    out.reserve(static_cast<size_t>(byteLength(s)));
    for (uint32_t cp : cps) encodeTo(out, upperOf(cp));
    return thesis_text_from_utf8(out.data(), static_cast<int64_t>(out.size()));
  });
}

extern "C" void *thesis_text_lower(const void *s) noexcept {
  return boundary([&]() -> void * {
    if (!s) fail("null Text in lower");
    const auto cps = decode(data(s), byteLength(s));
    std::string out;
    out.reserve(static_cast<size_t>(byteLength(s)));
    for (uint32_t cp : cps) encodeTo(out, lowerOf(cp));
    return thesis_text_from_utf8(out.data(), static_cast<int64_t>(out.size()));
  });
}

extern "C" void *thesis_text_chars(const void *s, uint32_t heap_type) noexcept {
  return boundary([&]() -> void * {
    if (!s) fail("null Text in chars");
    const char *bytes = data(s);
    const int64_t n = byteLength(s);
    std::vector<std::pair<int64_t, int64_t>> spans;
    for (int64_t i = 0; i < n;) {
      const int64_t width = cpWidth(bytes, i, n);
      spans.emplace_back(i, width);
      i += width;
    }
    void *list = thesis_list_alloc(heap_type, static_cast<int64_t>(spans.size()),
                                   static_cast<int64_t>(sizeof(void *)));
    auto *payload = static_cast<ThesisListPayload *>(list);
    auto **slots = reinterpret_cast<void **>(reinterpret_cast<char *>(list) + sizeof(ThesisListPayload));
    for (size_t i = 0; i < spans.size(); ++i) {
      slots[i] = thesis_text_from_utf8(bytes + spans[i].first, spans[i].second);
      payload->count = static_cast<int64_t>(i + 1);
    }
    return list;
  });
}

extern "C" void *thesis_text_bytes(const void *s) noexcept {
  return boundary([&]() -> void * {
    if (!s) fail("null Text in bytes");
    return thesis_bytes_from_raw(data(s), byteLength(s));
  });
}

extern "C" void *thesis_text_from_bytes(const void *b, int64_t *at) noexcept {
  if (at) *at = -1;
  return boundary([&]() -> void * {
    if (!b) fail("null Bytes in text_from_bytes");
    const char *bytes = thesis_bytes_data(b);
    const int64_t n = thesis_bytes_length(b);
    // 逐字节校验：过度长编码、代理对、> U+10FFFF 全部拒绝，并回报**第一个**
    // 非法字节的下标 —— 报位置才能让人去改那一段输入。
    for (int64_t i = 0; i < n;) {
      const auto c = static_cast<unsigned char>(bytes[i]);
      int64_t width = 1;
      if (c < 0x80) width = 1;
      else if ((c & 0xE0) == 0xC0) width = 2;
      else if ((c & 0xF0) == 0xE0) width = 3;
      else if ((c & 0xF8) == 0xF0) width = 4;
      else { if (at) *at = i; return nullptr; }
      if (i + width > n) { if (at) *at = i; return nullptr; }
      for (int64_t k = 1; k < width; ++k)
        if ((static_cast<unsigned char>(bytes[i + k]) & 0xC0) != 0x80) { if (at) *at = i; return nullptr; }
      uint32_t cp = 0;
      if (width == 1) cp = c;
      else if (width == 2) cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(bytes[i + 1]) & 0x3F);
      else if (width == 3) cp = ((c & 0x0F) << 12) |
          ((static_cast<unsigned char>(bytes[i + 1]) & 0x3F) << 6) |
          (static_cast<unsigned char>(bytes[i + 2]) & 0x3F);
      else cp = ((c & 0x07) << 18) |
          ((static_cast<unsigned char>(bytes[i + 1]) & 0x3F) << 12) |
          ((static_cast<unsigned char>(bytes[i + 2]) & 0x3F) << 6) |
          (static_cast<unsigned char>(bytes[i + 3]) & 0x3F);
      const bool overlong = (width == 2 && cp < 0x80) || (width == 3 && cp < 0x800) ||
                            (width == 4 && cp < 0x10000);
      if (overlong || (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) {
        if (at) *at = i;
        return nullptr;
      }
      i += width;
    }
    return thesis_text_from_utf8(bytes, n);
  });
}

extern "C" void *thesis_text_from_codepoint(int64_t cp, int64_t *at) noexcept {
  if (at) *at = 0;
  return boundary([&]() -> void * {
    if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return nullptr;
    std::string out;
    encodeTo(out, static_cast<uint32_t>(cp));
    if (at) *at = -1;
    return thesis_text_from_utf8(out.data(), static_cast<int64_t>(out.size()));
  });
}
