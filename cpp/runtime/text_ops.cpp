// ROADMAP 2.4 的文本算法。边界写在 text_ops.h 的开头。
//
// 为什么单独一个文件：`text.cpp` 管的是 `Text` 的**表示**（长度前缀、字面量、
// 与 C 字符串的边界），这里管的是**算法**（切分、查找、大小写）。两件事的读者
// 不同：改表示的人不该顺手改大小写表。

#include "text_ops.h"

#include <algorithm>
#include <array>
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

/// 合法 lead byte 的字节宽度；0 表示非法 lead / continuation / 越界 lead。
/// 校验器用它取代「(b & 0xE0)… / (b & 0xF0)…」的分支链。
constexpr std::array<uint8_t, 256> makeLeadWidth() {
  std::array<uint8_t, 256> table{};
  for (int i = 0; i < 256; ++i) {
    if (i < 0x80) table[i] = 1;
    else if (i >= 0xC2 && i <= 0xDF) table[i] = 2;
    else if (i >= 0xE0 && i <= 0xEF) table[i] = 3;
    else if (i >= 0xF0 && i <= 0xF4) table[i] = 4;
    else table[i] = 0;
  }
  return table;
}
constexpr auto kLeadWidth = makeLeadWidth();

/// 解一个码点；非法/截断序列给 U+FFFD，`width` 是该序列消费的字节数。
/// 和 `decode` 的逐条判断一致，只是不建中间数组。
uint32_t decodeOne(const char *s, int64_t i, int64_t n, int64_t &width) noexcept {
  const auto b = static_cast<unsigned char>(s[i]);
  width = cpWidth(s, i, n);
  uint32_t cp = 0xFFFD;
  if (b < 0x80) cp = b;
  else if (width == 2) cp = ((b & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
  else if (width == 3) cp = ((b & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                           (static_cast<unsigned char>(s[i + 2]) & 0x3F);
  else if (width == 4) cp = ((b & 0x07) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                            ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                            (static_cast<unsigned char>(s[i + 3]) & 0x3F);
  if (width == 2 && cp < 0x80) cp = 0xFFFD;
  if (width == 3 && cp < 0x800) cp = 0xFFFD;
  if (width == 4 && cp < 0x10000) cp = 0xFFFD;
  if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
  if (cp > 0x10FFFF) cp = 0xFFFD;
  return cp;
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

// ASCII 单码点使用与编译器字面量相同的永久 Text 布局（refs == 0）。
struct AsciiText {
  ThesisHeader header;
  int64_t length;
  char bytes[2];
};
static_assert(offsetof(AsciiText, length) == sizeof(ThesisHeader));
static_assert(offsetof(AsciiText, bytes) == sizeof(ThesisHeader) + sizeof(int64_t));
constexpr auto asciiTexts = [] {
  std::array<AsciiText, 128> entries{};
  for (size_t i = 0; i < entries.size(); ++i)
    entries[i] = {{0, THESIS_HEAP_TEXT}, 1, {static_cast<char>(i), '\0'}};
  return entries;
}();
void *asciiText(unsigned char b) noexcept {
  return const_cast<int64_t *>(&asciiTexts[b].length);
}

bool isAsciiSpace(unsigned char b) noexcept {
  return b == 0x20 || (b >= 0x09 && b <= 0x0D);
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

/// simple case mapping 的一趟实现。ASCII 输入走查表并就地改一份拷贝；
/// 其余输入逐码点解码/映射/编码，不再建 `vector<uint32_t>` 中间数组。
void *transformCase(const void *s, bool upper) {
  const char *bytes = data(s);
  const int64_t n = byteLength(s);
  bool ascii = true;
  for (int64_t i = 0; i < n; ++i) {
    if (static_cast<unsigned char>(bytes[i]) >= 0x80) { ascii = false; break; }
  }
  if (ascii) {
    void *result = thesis_text_alloc_uninit(n);
    char *out = const_cast<char *>(thesis_text_data(result));
    if (upper) {
      for (int64_t i = 0; i < n; ++i) {
        const auto b = static_cast<unsigned char>(bytes[i]);
        out[i] = (b >= 'a' && b <= 'z') ? static_cast<char>(b - 0x20) : bytes[i];
      }
    } else {
      for (int64_t i = 0; i < n; ++i) {
        const auto b = static_cast<unsigned char>(bytes[i]);
        out[i] = (b >= 'A' && b <= 'Z') ? static_cast<char>(b + 0x20) : bytes[i];
      }
    }
    return result;
  }
  std::string out;
  out.reserve(static_cast<size_t>(n));
  for (int64_t i = 0; i < n;) {
    int64_t width = 0;
    const uint32_t cp = decodeOne(bytes, i, n, width);
    encodeTo(out, upper ? upperOf(cp) : lowerOf(cp));
    i += width;
  }
  return thesis_text_from_utf8(out.data(), static_cast<int64_t>(out.size()));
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
    // ASCII 快路径：两端按字节剥掉 \t\n\v\f\r 和空格，命中时整段直接 memcpy。
    // 全 Unicode White_Space 仍走下面的解码路径（0x85/A0/2000… 都是多字节）。
    int64_t begin = 0, end = n;
    bool ascii = true;
    while (begin < end) {
      const auto b = static_cast<unsigned char>(bytes[begin]);
      if (b >= 0x80) { ascii = false; break; }
      if (!isAsciiSpace(b)) break;
      ++begin;
    }
    if (ascii) {
      while (end > begin) {
        const auto b = static_cast<unsigned char>(bytes[end - 1]);
        if (b >= 0x80) { ascii = false; break; }
        if (!isAsciiSpace(b)) break;
        --end;
      }
      if (ascii) {
        if (begin == 0 && end == n) return thesis_retain(const_cast<void *>(s));
        return thesis_text_from_utf8(bytes + begin, end - begin);
      }
    }
    // 一趟扫完：记下第一个和最后一个非空白码点的字节区间。
    int64_t from = 0, to = 0;
    bool seen = false;
    for (int64_t i = 0; i < n;) {
      int64_t width = 0;
      const uint32_t cp = decodeOne(bytes, i, n, width);
      if (!isSpace(cp)) {
        if (!seen) { from = i; seen = true; }
        to = i + width;
      }
      i += width;
    }
    if (from == 0 && to == n) return thesis_retain(const_cast<void *>(s));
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
    return transformCase(s, true);
  });
}

extern "C" void *thesis_text_lower(const void *s) noexcept {
  return boundary([&]() -> void * {
    if (!s) fail("null Text in lower");
    return transformCase(s, false);
  });
}

extern "C" void *thesis_text_chars(const void *s, uint32_t heap_type) noexcept {
  return boundary([&]() -> void * {
    if (!s) fail("null Text in chars");
    const char *bytes = data(s);
    const int64_t n = byteLength(s);
    void *list = thesis_list_alloc(heap_type, thesis_text_len(s), sizeof(void *));
    auto *payload = static_cast<ThesisListPayload *>(list);
    auto **slots = reinterpret_cast<void **>(reinterpret_cast<char *>(list) + sizeof(ThesisListPayload));
    for (int64_t i = 0; i < n;) {
      const auto b = static_cast<unsigned char>(bytes[i]);
      const int64_t width = cpWidth(bytes, i, n);
      slots[payload->count++] = b < 128 ? asciiText(b) : thesis_text_from_utf8(bytes + i, width);
      i += width;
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

namespace {
void *validatedText(const char *bytes, int64_t n, int64_t *at) noexcept {
  if (at) *at = -1;
  return boundary([&]() -> void * {
    // 逐字节校验：过度长编码、代理对、> U+10FFFF 全部拒绝，并回报**第一个**
    // 非法字节的下标 —— 报位置才能让人去改那一段输入。
    //
    // ASCII 是绝大多数输入：按 8 字节一个字检查最高位，整段跳过，再落到
    // 下面的逐码点校验。旧实现对每个 ASCII 字节都走一遍宽度/续字节分支，
    // 16 KB 的 ASCII 切片要几十微秒。
    for (int64_t i = 0; i < n;) {
      while (i + 8 <= n) {
        uint64_t word = 0;
        std::memcpy(&word, bytes + i, sizeof(word));
        if (word & 0x8080808080808080ULL) break;
        i += 8;
      }
      while (i < n && static_cast<unsigned char>(bytes[i]) < 0x80) ++i;
      if (i == n) break;
      const auto c = static_cast<unsigned char>(bytes[i]);
      const int width = kLeadWidth[c];
      if (width == 0 || i + width > n) {
        if (at) *at = i;
        return nullptr;
      }
      if (width == 2) {
        if ((static_cast<unsigned char>(bytes[i + 1]) & 0xC0) != 0x80) {
          if (at) *at = i;
          return nullptr;
        }
        const uint32_t cp = ((c & 0x1F) << 6) |
                            (static_cast<unsigned char>(bytes[i + 1]) & 0x3F);
        if (cp < 0x80) {
          if (at) *at = i;
          return nullptr;
        }
        i += 2;
        continue;
      }
      if (width == 3) {
        if ((static_cast<unsigned char>(bytes[i + 1]) & 0xC0) != 0x80 ||
            (static_cast<unsigned char>(bytes[i + 2]) & 0xC0) != 0x80) {
          if (at) *at = i;
          return nullptr;
        }
        const uint32_t cp = ((c & 0x0F) << 12) |
                            ((static_cast<unsigned char>(bytes[i + 1]) & 0x3F) << 6) |
                            (static_cast<unsigned char>(bytes[i + 2]) & 0x3F);
        if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) {
          if (at) *at = i;
          return nullptr;
        }
        i += 3;
        continue;
      }
      if (width == 4) {
        if ((static_cast<unsigned char>(bytes[i + 1]) & 0xC0) != 0x80 ||
            (static_cast<unsigned char>(bytes[i + 2]) & 0xC0) != 0x80 ||
            (static_cast<unsigned char>(bytes[i + 3]) & 0xC0) != 0x80) {
          if (at) *at = i;
          return nullptr;
        }
        const uint32_t cp = ((c & 0x07) << 18) |
                            ((static_cast<unsigned char>(bytes[i + 1]) & 0x3F) << 12) |
                            ((static_cast<unsigned char>(bytes[i + 2]) & 0x3F) << 6) |
                            (static_cast<unsigned char>(bytes[i + 3]) & 0x3F);
        if (cp < 0x10000 || cp > 0x10FFFF) {
          if (at) *at = i;
          return nullptr;
        }
        i += 4;
        continue;
      }
      ++i;
    }
    return thesis_text_from_utf8(bytes, n);
  });
}
}  // namespace

extern "C" void *thesis_text_from_bytes(const void *b, int64_t *at) noexcept {
  return validatedText(thesis_bytes_data(b), thesis_bytes_length(b), at);
}

/// `extern fn … -> Text` 的返回值转换：把 C 的 `const char*` **复制**成运行时
/// 对象。
///
/// 为什么必须复制：C 库返回的指针归它自己（静态区、或者下次调用就失效的缓冲），
/// 而 thesis 的 `Text` 是有引用计数的运行时对象，可能活过这次调用。不复制就等于
/// 借用一块随时会变的内存（实测：直接把 `const char*` 当 `Text` 用会立刻段错误，
/// 因为它的头部不是按运行时布局写的）。
///
/// 非法 UTF-8 返回 nullptr 并把 `*at` 置成第一个坏字节的位置 —— 与其它
/// `text_from_*` 一致，由发射层决定这是不是一个可观察的错误。
extern "C" void *thesis_text_from_c_str(const char *text, int64_t *at) noexcept {
  if (text == nullptr) return validatedText("", 0, at);
  return validatedText(text, static_cast<int64_t>(std::strlen(text)), at);
}

extern "C" void *thesis_text_from_bytes_range(const void *b, int64_t begin,
                                                int64_t end, int64_t *at) noexcept {
  const int64_t length = thesis_bytes_length(b);
  begin = std::clamp(begin, int64_t{0}, length);
  end = std::clamp(end, begin, length);
  return validatedText(thesis_bytes_data(b) + begin, end - begin, at);
}

extern "C" void *thesis_text_from_codepoint(int64_t cp, int64_t *at) noexcept {
  if (at) *at = 0;
  if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return nullptr;
  const auto value = static_cast<uint32_t>(cp);
  if (at) *at = -1;
  if (value < 128) return asciiText(static_cast<unsigned char>(value));
  const int width = value <= 0x7FF ? 2 : value <= 0xFFFF ? 3 : 4;
  // 直接写 Text 缓冲区：这个用例每次只造 1–4 字节，`std::string` 的
  // 一次分配 + 拷贝比编码本身还贵。这里没有可能抛异常的 C++ 操作，
  // 不套 boundary（那层 try/catch 在 65,536 次调用里也要付钱）。
  void *result = thesis_text_alloc_uninit(width);
  char *out = const_cast<char *>(thesis_text_data(result));
  if (width == 2) {
    out[0] = static_cast<char>(0xC0 | (value >> 6));
    out[1] = static_cast<char>(0x80 | (value & 0x3F));
  } else if (width == 3) {
    out[0] = static_cast<char>(0xE0 | (value >> 12));
    out[1] = static_cast<char>(0x80 | ((value >> 6) & 0x3F));
    out[2] = static_cast<char>(0x80 | (value & 0x3F));
  } else {
    out[0] = static_cast<char>(0xF0 | (value >> 18));
    out[1] = static_cast<char>(0x80 | ((value >> 12) & 0x3F));
    out[2] = static_cast<char>(0x80 | ((value >> 6) & 0x3F));
    out[3] = static_cast<char>(0x80 | (value & 0x3F));
  }
  return result;
}
