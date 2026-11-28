#include "memory.h"
#include "trap.h"
#include "hash.h"
#include "int_parse.h"

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define THESIS_TEXT_SSE2 1
#include <emmintrin.h>
#endif

#include <charconv>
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
  const auto *h = reinterpret_cast<const ThesisHeader *>(payload) - 1;
  // 可增长 Text 的字节数由**容量**决定，不是长度：容量之外的尾巴也要算在
  // live_bytes 里，否则就地追加会悄悄绕过预算和泄漏检查。
  if (h->type_index == THESIS_HEAP_TEXTBUF) {
    const int64_t capacity = static_cast<const int64_t *>(payload)[1];
    return static_cast<uint64_t>(capacity) + 17;
  }
  return static_cast<uint64_t>(length) + 9;
}
/// 字段布局：type 1 `[i64 len][bytes][NUL]`，type 6 `[i64 len][i64 cap][bytes][NUL]`。
constexpr int64_t kBufPrefix = 2 * static_cast<int64_t>(sizeof(int64_t));
static_assert(kBufPrefix == 16, "memory.h 的 thesis_text_start 按 16 字节前缀取可增长 Text 的数据");
bool isBuf(const void *payload) noexcept {
  return (reinterpret_cast<const ThesisHeader *>(payload) - 1)->type_index == THESIS_HEAP_TEXTBUF;
}
/// 分配一块可增长缓冲，容量至少是 `capacity`。载荷长度按容量算。
void *allocBuf(int64_t length, int64_t capacity) {
  if (length < 0 || capacity < length) capacity = length;
  if (capacity < 0 || static_cast<uint64_t>(capacity) + 17 > std::numeric_limits<size_t>::max())
    fail("Text is too large");
  auto *payload = static_cast<int64_t *>(
      thesis_alloc(THESIS_HEAP_TEXTBUF, static_cast<uint64_t>(capacity) + 17));
  payload[0] = length;
  payload[1] = capacity;
  auto *data = reinterpret_cast<char *>(payload) + kBufPrefix;
  data[length] = '\0';
  return payload;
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

// The scalar path also defines the grouping of malformed byte sequences.
int64_t countScalar(const char *s, int64_t n) noexcept {
  int64_t count = 0;
  int64_t i = 0;
  while (i < n) {
    const auto b = static_cast<unsigned char>(s[i]);
    if (b < 0x80) {
      ++count;
      ++i;
      continue;
    }
    // 多字节序列：只做一次边界检查，再按 lead byte 要求 1–3 个续字节。
    // 非法/截断序列按 1 个码点消费 1 字节，和 `cpWidth` 的规则一致。
    // 连续 ASCII 不单独批处理：混合文本（这里 2/5 是 ASCII）上，批处理循环
    // 的分支比直接计数更贵。
    const int width = (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3
                      : (b & 0xF8) == 0xF0 ? 4 : 1;
    if (width > 1 && i + width <= n) {
      bool ok = true;
      for (int k = 1; k < width; ++k) {
        if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) { ok = false; break; }
      }
      if (ok) {
        i += width;
        ++count;
        continue;
      }
    }
    ++i;
    ++count;
  }
  return count;
}

int64_t countCodepoints(const char *s, int64_t n) noexcept {
#ifdef THESIS_TEXT_SSE2
  if (n >= 16) {
    // Compare actual continuation positions with those required by structural
    // leads. F8..FF never demand a continuation. C0/C1 and F5..F7 do, matching
    // cpWidth even where strict Unicode validation would reject the sequence.
    unsigned carry = 0;
    __m128i totals = _mm_setzero_si128();
    int64_t i = 0;
    for (; n - i >= 16; i += 16) {
      const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i *>(s + i));
      if (!carry && !_mm_movemask_epi8(b)) continue;
      const __m128i cont = _mm_cmpgt_epi8(_mm_set1_epi8(-64), b); // 80..BF
      const unsigned actual = _mm_movemask_epi8(cont);
      const unsigned valid = _mm_movemask_epi8(_mm_cmpgt_epi8(_mm_set1_epi8(-8), b)); // 80..F7
      const unsigned lead = valid & ~actual;
      const unsigned longLead = valid & _mm_movemask_epi8(_mm_cmpgt_epi8(b, _mm_set1_epi8(-33)));
      const unsigned four = valid & _mm_movemask_epi8(_mm_cmpgt_epi8(b, _mm_set1_epi8(-17)));
      const unsigned required = carry | (lead << 1) | (longLead << 2) | (four << 3);
      if ((required & 0xffff) != actual) break;
      carry = required >> 16;
      // Each continuation contributes 1. SSE2 has no POPCNT requirement.
      const __m128i ones = _mm_and_si128(cont, _mm_set1_epi8(1));
      totals = _mm_add_epi64(totals, _mm_sad_epu8(ones, _mm_setzero_si128()));
    }
    const auto sum = _mm_add_epi64(totals, _mm_srli_si128(totals, 8));
    int64_t skipped;
    _mm_storel_epi64(reinterpret_cast<__m128i *>(&skipped), sum);
    int64_t count = i - skipped;
    if (carry) {
      // Recheck the single lead straddling the boundary. Its continuation
      // bytes in the next block might be missing or malformed.
      do { --i; } while ((static_cast<unsigned char>(s[i]) & 0xC0) == 0x80);
      --count;
    }
    return count + countScalar(s + i, n - i);
  }
#endif
  return countScalar(s, n);
}
}

extern const ThesisHeapTypeInfo thesis_text_heap_type{0, textSize, nullptr, nullptr};
extern const ThesisHeapTypeInfo thesis_textbuf_heap_type{0, textSize, nullptr, nullptr};

extern "C" const char *thesis_text_data(const void *text) noexcept {
  if (!text) fail("null Text");
  // 两个 Text 堆类型的偏移不同；偏移本身定义在 memory.h 的 `thesis_text_start`。
  return thesis_text_start(text);
}
extern "C" int64_t thesis_text_capacity(const void *text) noexcept {
  if (!text) return 0;
  if (isBuf(text)) return static_cast<const int64_t *>(text)[1];
  return static_cast<const int64_t *>(text)[0];  // 不可变的：容量就是长度
}
extern "C" int64_t thesis_text_byte_length(const void *text) noexcept {
  if (!text || *static_cast<const int64_t *>(text) < 0) fail("invalid Text length");
  return *static_cast<const int64_t *>(text);
}
extern "C" void *thesis_text_alloc_uninit(int64_t length) noexcept;

extern "C" void *thesis_text_from_utf8(const char *bytes, int64_t length) noexcept {
  if (length < 0 || (!bytes && length)) fail("invalid Text byte range");
  void *payload = thesis_text_alloc_uninit(length);
  if (length) std::memcpy(const_cast<char *>(thesis_text_data(payload)), bytes,
                         static_cast<size_t>(length));
  return payload;
}
extern "C" void *thesis_text_alloc_uninit(int64_t length) noexcept {
  if (length < 0) fail("invalid Text length");
  auto *payload = static_cast<int64_t *>(thesis_alloc(THESIS_HEAP_TEXT, static_cast<uint64_t>(length) + 9));
  *payload = length;
  reinterpret_cast<char *>(payload + 1)[length] = '\0';
  return payload;
}
extern "C" void *thesis_concat(const void *a, const void *b) noexcept {
  // 按**长度**拼，不用 `std::string(const char*)`：那条路会在第一个 NUL
  // 处截断，和 `Text` 可以含 NUL 的语义（ROADMAP §10 第 1 条）相反。
  return boundary([&] {
    const int64_t na = thesis_text_byte_length(a);
    const int64_t nb = thesis_text_byte_length(b);
    std::string joined;
    joined.reserve(static_cast<size_t>(na + nb));
    joined.append(thesis_text_data(a), static_cast<size_t>(na));
    joined.append(thesis_text_data(b), static_cast<size_t>(nb));
    return makeText(joined);
  });
}
/// `s = s + x` 的追加路径（ROADMAP 2.4：拼接不再是每次整份拷贝）。
///
/// `owned` 是调用方**移交**给我们的唯一一份引用（发射器在赋值处把槽清空，
/// 见 `Emitter::assignmentTransfer_`）。所以：
///   * 它是一块我们分配、且当前唯一持有的可增长 Text，容量还够 → 就地追加；
///   * 否则另分配一块，容量按几何级数长大（摊销 O(1)），再释放旧的那一份。
/// 唯一的判据是「当前只有一个持有者」：有人共享时改它就等于改了别人的值。
extern "C" void *thesis_text_append_take(void *owned, const void *other) noexcept {
  return boundary([&]() -> void * {
    if (!owned) fail("null Text in append");
    const int64_t na = thesis_text_byte_length(owned);
    const int64_t nb = other ? thesis_text_byte_length(other) : 0;
    if (nb == 0) return owned;
    const auto *h = reinterpret_cast<const ThesisHeader *>(owned) - 1;
    if (h->type_index == THESIS_HEAP_TEXTBUF && h->refs == 1 &&
        static_cast<const int64_t *>(owned)[1] >= na + nb) {
      auto *data = reinterpret_cast<char *>(owned) + kBufPrefix;
      std::memcpy(data + na, thesis_text_data(other), static_cast<size_t>(nb));
      data[na + nb] = '\0';
      static_cast<int64_t *>(owned)[0] = na + nb;
      return owned;
    }
    int64_t capacity = thesis_text_capacity(owned);
    if (capacity < 16) capacity = 16;
    const int64_t want = na + nb;
    while (capacity < want) {
      if (capacity > std::numeric_limits<int64_t>::max() / 2) { capacity = want; break; }
      capacity *= 2;
    }
    void *grown = allocBuf(want, capacity);
    auto *data = reinterpret_cast<char *>(grown) + kBufPrefix;
    std::memcpy(data, thesis_text_data(owned), static_cast<size_t>(na));
    std::memcpy(data + na, thesis_text_data(other), static_cast<size_t>(nb));
    thesis_release(owned);
    return grown;
  });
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
  // 同一个对象不用比：Map 里查一个刚从同一处取出来的键时常常就是这种情况。
  if (a == b && a) return 1;
  const int64_t na = thesis_text_byte_length(a);
  const int64_t nb = thesis_text_byte_length(b);
  if (na != nb) return 0;
  return std::memcmp(thesis_text_data(a), thesis_text_data(b), static_cast<size_t>(na)) == 0;
}
extern "C" uint64_t thesis_text_hash(const void *text) noexcept {
  // 和上面的相等同一口径：只看长度和字节。两种 Text 堆类型（不可变 / 可增长）
  // 内容相同就同值，所以走 `thesis_text_data`，不直接读载荷。
  return thesis_runtime::hash::bytes(thesis_text_data(text),
                                     static_cast<size_t>(thesis_text_byte_length(text)));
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
  return countCodepoints(thesis_text_data(text), thesis_text_byte_length(text));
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
  // digits10 + 1 magnitude digits and one sign cover INT64_MIN.
  char digits[std::numeric_limits<int64_t>::digits10 + 2];
  const auto result = std::to_chars(digits, digits + sizeof(digits), value);
  return thesis_text_from_utf8(digits, result.ptr - digits);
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
