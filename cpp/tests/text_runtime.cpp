// ROADMAP 2.4 的文本算法运行期契约测试。
//
// 这里钉的是 `runtime/text_ops.cpp` 与 `runtime/text.cpp` 里原语的**语义**，
// 不是语法：语法层的端到端在 `thesis test`（examples/text_ops.ths）里。
//
// 对应 ROADMAP-DETAIL §2.4 的测试标准：
//   ① 空文本、非 ASCII、分隔符在开头和结尾，每个函数都能过。
//   ② 往返：`text_join(text_split(s, sep), sep) == s`；
//      `text_from_bytes(text_bytes(s)) == Ok(s)`。
//   ③ 循环里拼接 10 万次是线性时间 —— 用「这一轮新增多少次分配」证明，不用计时器。
//   ④ 三种自然语言的大小写与查找。
//
// `List<Text>` 的堆类型用测试解析器的 1 号表项（`runtime_type_resolver.cpp`
// 里的 `listPointer`）：它就是一个元素为指针、按 visitor 释放的列表。

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../runtime/bytes.h"
#include "../runtime/memory.h"
#include "../runtime/text_ops.h"

namespace {

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}

const uint32_t kTextListHeap = THESIS_FIRST_DYNAMIC_HEAP + 1;

void *textFrom(const char *raw, int64_t length) { return thesis_text_from_utf8(raw, length); }
void *textOf(const char *raw) {
  return thesis_text_from_utf8(raw, static_cast<int64_t>(std::strlen(raw)));
}

std::string asString(const void *text) {
  return std::string(thesis_text_data(text), static_cast<size_t>(thesis_text_byte_length(text)));
}

std::vector<std::string> partsOf(const void *list) {
  const auto *payload = static_cast<const ThesisListPayload *>(list);
  const auto *slots = reinterpret_cast<const void *const *>(
      reinterpret_cast<const char *>(list) + sizeof(ThesisListPayload));
  std::vector<std::string> out;
  for (int64_t i = 0; i < payload->count; ++i) out.push_back(asString(slots[i]));
  return out;
}

struct Owner {
  void *payload;
  explicit Owner(void *p) : payload(p) {}
  ~Owner() { thesis_release(payload); }
  Owner(const Owner &) = delete;
  Owner &operator=(const Owner &) = delete;
};

void checkParts(const std::vector<std::string> &expected, const char *what, const char *raw,
                const char *sep, int64_t rawLength = -1) {
  void *text = rawLength < 0 ? textOf(raw) : textFrom(raw, rawLength);
  void *separator = textOf(sep);
  void *list = thesis_text_split(text, separator, kTextListHeap);
  check(partsOf(list) == expected, what);
  thesis_release(list);
  thesis_release(separator);
  thesis_release(text);
}

void testSplit() {
  checkParts({"a", "b", "c"}, "split a,b,c", "a,b,c", ",");
  checkParts({"", "a", ""}, "split leading and trailing separator", ",a,", ",");
  checkParts({""}, "split empty text", "", ",");
  checkParts({"你好", "世界"}, "split non-ASCII", "你好,世界", ",");
  checkParts({"abc"}, "split empty separator does not split", "abc", "");
  checkParts({"", ""}, "split only a separator", ",", ",");
  checkParts({"a", "", "b"}, "split double separator", "a,,b", ",");
}

void testJoin() {
  // 空列表 = 空串。
  Owner emptyList(thesis_list_alloc(kTextListHeap, 0, 8));
  Owner comma(textOf(","));
  Owner commaSpace(textOf(", "));
  {
    Owner joined(thesis_text_join(emptyList.payload, comma.payload));
    check(asString(joined.payload) == "", "join empty list");
  }
  // 单元素不带分隔符。
  Owner one(thesis_list_alloc(kTextListHeap, 1, 8));
  *reinterpret_cast<void **>(reinterpret_cast<char *>(one.payload) +
                             sizeof(ThesisListPayload)) = textOf("x");
  static_cast<ThesisListPayload *>(one.payload)->count = 1;
  {
    Owner joined(thesis_text_join(one.payload, commaSpace.payload));
    check(asString(joined.payload) == "x", "join single element has no separator");
  }
}

void testSplitJoinRoundTrip() {
  const char *samples[] = {"", "a", ",a,", "a,b,c", "你好,世界,!!!", ",,", "a,,b"};
  for (const char *sample : samples) {
    void *text = textOf(sample);
    void *separator = textOf(",");
    void *list = thesis_text_split(text, separator, kTextListHeap);
    void *again = thesis_text_join(list, separator);
    check(asString(again) == sample, "join(split(s, sep), sep) == s");
    thesis_release(again);
    thesis_release(list);
    thesis_release(separator);
    thesis_release(text);
  }
}

void testTrim() {
  struct Case { const char *in; int64_t length; const char *out; const char *what; };
  const Case cases[] = {
      {"  hi  ", 6, "hi", "trim spaces"},
      {"", 0, "", "trim empty"},
      {"\t\n\r x \n\t", 8, "x", "trim tabs and newlines"},
      {"\xE3\x80\x80你好\xE3\x80\x80", 12, "你好", "trim full-width space"},
      {"hi", 2, "hi", "trim already trimmed"},
      {"   ", 3, "", "trim all whitespace"},
  };
  for (const Case &c : cases) {
    void *text = textFrom(c.in, c.length);
    void *trimmed = thesis_text_trim(text);
    check(asString(trimmed) == c.out, c.what);
    thesis_release(trimmed);
    thesis_release(text);
  }
}

void testTrimRetainsBuffer() {
  Owner suffix(textOf("!"));
  void *source = thesis_text_append_take(textOf("π"), suffix.payload);
  const uint64_t before = thesis_total_allocations();
  Owner trimmed(thesis_text_trim(source));
  check(before == thesis_total_allocations(), "unchanged trim avoids allocation");
  Owner appended(thesis_text_append_take(source, suffix.payload));
  check(asString(trimmed.payload) == "π!" && asString(appended.payload) == "π!!",
        "unchanged trim owns a stable result across append");
}

void testPrefixSuffix() {
  Owner text(textOf("hello"));
  Owner he(textOf("he"));
  Owner lo(textOf("lo"));
  Owner empty(textOf(""));
  Owner longer(textOf("hello!"));
  Owner whole(textOf("hello"));
  check(thesis_text_starts_with(text.payload, he.payload), "starts_with yes");
  check(!thesis_text_starts_with(text.payload, lo.payload), "starts_with no");
  check(thesis_text_ends_with(text.payload, lo.payload), "ends_with yes");
  check(!thesis_text_ends_with(text.payload, he.payload), "ends_with no");
  check(thesis_text_starts_with(text.payload, empty.payload), "empty is a prefix");
  check(thesis_text_ends_with(text.payload, empty.payload), "empty is a suffix");
  check(!thesis_text_starts_with(text.payload, longer.payload), "longer needle is not a prefix");
  check(thesis_text_starts_with(text.payload, whole.payload), "whole string is a prefix");
  // 多字节：前缀必须落在码点边界上。
  Owner nonAscii(textOf("你好世界"));
  Owner hi(textOf("你好"));
  Owner world(textOf("世界"));
  check(thesis_text_starts_with(nonAscii.payload, hi.payload), "non-ASCII prefix");
  check(thesis_text_ends_with(nonAscii.payload, world.payload), "non-ASCII suffix");
}

void testFind() {
  int64_t at = 0;
  Owner text(textOf("你好world"));
  Owner hi(textOf("你好"));
  Owner world(textOf("world"));
  Owner missing(textOf("missing"));
  Owner empty(textOf(""));
  check(thesis_text_find(text.payload, hi.payload, &at) == 1 && at == 0, "find at codepoint 0");
  // 「你好」是 2 个码点（6 个字节），所以 world 从码点 2 开始。
  check(thesis_text_find(text.payload, world.payload, &at) == 1 && at == 2, "find reports codepoints");
  check(thesis_text_find(text.payload, missing.payload, &at) == 0, "find missing");
  check(thesis_text_find(text.payload, empty.payload, &at) == 1 && at == 0, "find empty needle");
  // 三种自然语言的查找（标准④）。
  struct Case { const char *hay; const char *needle; int64_t expected; };
  const Case cases[] = {
      {"the quick brown fox", "brown", 10},
      {"le café est chaud", "est", 8},
      {"Здравствуй мир", "мир", 11},
  };
  for (const Case &c : cases) {
    Owner hay(textOf(c.hay));
    Owner needle(textOf(c.needle));
    check(thesis_text_find(hay.payload, needle.payload, &at) == 1 && at == c.expected,
          "find in a language");
  }
}

void testReplace() {
  Owner text(textOf("a-b-c"));
  Owner dash(textOf("-"));
  Owner dot(textOf("."));
  Owner empty(textOf(""));
  {
    Owner replaced(thesis_text_replace(text.payload, dash.payload, dot.payload));
    check(asString(replaced.payload) == "a.b.c", "replace all occurrences");
  }
  {
    Owner replaced(thesis_text_replace(text.payload, empty.payload, dot.payload));
    check(asString(replaced.payload) == "a-b-c", "replace with empty needle is a no-op");
  }
  {
    Owner replaced(thesis_text_replace(text.payload, dash.payload, empty.payload));
    check(asString(replaced.payload) == "abc", "replace with empty replacement deletes");
  }
  {
    Owner xx(textOf("xx"));
    Owner x(textOf("x"));
    Owner replaced(thesis_text_replace(xx.payload, x.payload, xx.payload));
    check(asString(replaced.payload) == "xxxx", "replace does not rescan the replacement");
  }
}

void testCase() {
  // 三种自然语言：英语、法语（Latin-1）、希腊语、俄语（西里尔）。
  struct Case { const char *lower; const char *upper; };
  const Case cases[] = {
      {"the quick brown fox", "THE QUICK BROWN FOX"},
      {"le café est chaud", "LE CAFÉ EST CHAUD"},
      {"αβγδε", "ΑΒΓΔΕ"},
      {"привет мир", "ПРИВЕТ МИР"},
      {"héllo", "HÉLLO"},
  };
  for (const Case &c : cases) {
    void *lower = textOf(c.lower);
    void *upper = textOf(c.upper);
    void *up = thesis_text_upper(lower);
    void *down = thesis_text_lower(upper);
    check(asString(up) == c.upper, "upper matches for a natural language");
    check(asString(down) == c.lower, "lower matches for a natural language");
    thesis_release(up);
    thesis_release(down);
    thesis_release(lower);
    thesis_release(upper);
  }
  void *empty = textOf("");
  void *up = thesis_text_upper(empty);
  check(asString(up) == "", "upper of empty text");
  thesis_release(up);
  thesis_release(empty);
}

void testChars() {
  {
    Owner text(textOf("你好a"));
    Owner chars(thesis_text_chars(text.payload, kTextListHeap));
    check(partsOf(chars.payload) == std::vector<std::string>({"你", "好", "a"}),
          "chars splits by codepoint");
  }
  {
    Owner empty(textOf(""));
    Owner chars(thesis_text_chars(empty.payload, kTextListHeap));
    check(partsOf(chars.payload).empty(), "chars of empty text is empty");
  }
  // 码点数必须和 `text_len` 一致。
  Owner text(textOf("héllo 你好"));
  Owner again(thesis_text_chars(text.payload, kTextListHeap));
  check(static_cast<int64_t>(partsOf(again.payload).size()) == thesis_text_len(text.payload),
        "chars count equals text_len");
}

void testRawCharBoundaries() {
  // from_utf8 also carries arbitrary raw bytes. Structurally complete overlong,
  // surrogate and out-of-range sequences each occupy one element, unchanged.
  const std::vector<std::string> pieces = {"\xC0\xAF", "\xED\xA0\x80", "\xF5\x80\x80\x80",
      std::string(1, '\0'), "\xFF", "\xC3", "X", "\x80", "\xE4", "\xBD"};
  for (int prefix = 0; prefix <= 65; ++prefix) {
    std::vector<std::string> expected(prefix, "A");
    expected.insert(expected.end(), pieces.begin(), pieces.end());
    std::string raw;
    for (const auto &piece : expected) raw += piece;
    Owner text(textFrom(raw.data(), static_cast<int64_t>(raw.size())));
    check(thesis_text_len(text.payload) == static_cast<int64_t>(expected.size()),
          "raw length preserves structural boundaries across blocks");
    Owner chars(thesis_text_chars(text.payload, kTextListHeap));
    check(partsOf(chars.payload) == expected, "chars preserves exact raw bytes");
  }
}

void testCodepointConstruction() {
  {
    Owner source(textFrom("A\0A", 3));
    const auto before = thesis_total_allocations();
    Owner chars(thesis_text_chars(source.payload, kTextListHeap));
    Owner letter(thesis_text_from_codepoint('A', nullptr));
    check(thesis_total_allocations() == before + 1, "ASCII chars allocate only the result list");
    thesis_share(chars.payload);
    Owner grown(thesis_text_append_take(thesis_retain(letter.payload), letter.payload));
    check(asString(grown.payload) == "AA" && partsOf(chars.payload) ==
              std::vector<std::string>({"A", std::string(1, '\0'), "A"}),
          "shared ASCII chars survive append and retain NUL");
  }
  struct Case { int64_t cp; std::string bytes; };
  const Case cases[] = {{0, std::string(1, '\0')}, {127, "\x7F"}, {128, "\xC2\x80"},
      {0x7FF, "\xDF\xBF"}, {0x800, "\xE0\xA0\x80"}, {0xFFFF, "\xEF\xBF\xBF"},
      {0x10000, "\xF0\x90\x80\x80"}, {0x10FFFF, "\xF4\x8F\xBF\xBF"}};
  for (const auto &c : cases) {
    int64_t at = 42;
    Owner text(thesis_text_from_codepoint(c.cp, &at));
    check(text.payload && at == -1 && asString(text.payload) == c.bytes, "codepoint UTF-8 bytes");
  }
  for (const auto cp : {-1, 0xD800, 0xDFFF, 0x110000}) {
    int64_t at = 42;
    Owner text(thesis_text_from_codepoint(cp, &at));
    check(!text.payload && at == 0, "invalid codepoint rejected");
  }
}

void testIntConstruction() {
  struct Case { int64_t value; const char *digits; };
  const Case cases[] = {{INT64_MIN, "-9223372036854775808"}, {INT64_MAX, "9223372036854775807"},
                        {-1, "-1"}, {0, "0"}, {10, "10"}, {100, "100"}};
  for (const auto &c : cases) {
    Owner text(thesis_text_from_int(c.value));
    check(asString(text.payload) == c.digits, "integer formatted in decimal");
  }
}

void testBytes() {
  // 标准②：`text_from_bytes(text_bytes(s)) == Ok(s)`，含 NUL。
  struct Case { const char *raw; int64_t length; };
  const Case cases[] = {
      {"", 0}, {"hi", 2}, {"你好", 6}, {"a\0b", 3}, {"\xC3\xA9", 2},
  };
  for (const Case &c : cases) {
    void *text = textFrom(c.raw, c.length);
    void *bytes = thesis_text_bytes(text);
    int64_t at = 0;
    void *back = thesis_text_from_bytes(bytes, &at);
    check(back != nullptr && at == -1, "text_from_bytes(text_bytes(s)) is Ok");
    if (back) check(asString(back) == asString(text), "bytes round trip keeps content");
    thesis_release(back);
    thesis_release(bytes);
    thesis_release(text);
  }
  // 非法 UTF-8 拒绝并报**非法序列起始**那个字节的下标。
  struct Bad { const char *raw; int64_t length; int64_t at; const char *what; };
  const Bad bad[] = {
      {"\xC3\x28", 2, 0, "invalid continuation rejected"},
      {"\xC0\xAF", 2, 0, "overlong encoding rejected"},
      {"\xED\xA0\x80", 3, 0, "surrogate rejected"},
      {"\xF5\x80\x80\x80", 4, 0, "code point above U+10FFFF rejected"},
      {"\xE4\xBD", 2, 0, "truncated sequence rejected"},
  };
  for (const Bad &b : bad) {
    void *raw = thesis_bytes_from_raw(b.raw, b.length);
    int64_t at = -1;
    void *out = thesis_text_from_bytes(raw, &at);
    check(out == nullptr && at == b.at, b.what);
    thesis_release(out);
    thesis_release(raw);
  }
}

void testBytesRange() {
  const char raw[] = "A\0b\xC3\xA9\xFF";
  const int64_t n = sizeof(raw) - 1;
  void *bytes = thesis_bytes_from_raw(raw, n);
  for (int64_t begin = -1; begin <= n + 1; ++begin) {
    for (int64_t end = -1; end <= n + 1; ++end) {
      void *slice = thesis_bytes_slice(bytes, begin, end);
      int64_t expectedAt = -2;
      void *expected = thesis_text_from_bytes(slice, &expectedAt);
      const uint64_t before = thesis_total_allocations();
      int64_t actualAt = -3;
      void *actual = thesis_text_from_bytes_range(bytes, begin, end, &actualAt);
      check(thesis_total_allocations() - before == (actual ? 1u : 0u),
            "range conversion allocates only the resulting Text");
      check(actualAt == expectedAt && !!actual == !!expected,
            "range conversion preserves clamping and relative error offset");
      if (actual && expected)
        check(asString(actual) == asString(expected), "range conversion preserves bytes including NUL");
      thesis_release(actual);
      thesis_release(expected);
      thesis_release(slice);
    }
  }
  thesis_release(bytes);
}

void testConcatKeepsNul() {
  // `thesis_concat` 以前用 `std::string(const char*)`，在第一个 NUL 处截断。
  void *a = textFrom("a\0b", 3);
  void *b = textOf("c");
  void *joined = thesis_concat(a, b);
  check(thesis_text_byte_length(joined) == 4, "concat keeps NUL in the length");
  check(asString(joined) == std::string("a\0bc", 4), "concat keeps NUL in the content");
  thesis_release(joined);
  thesis_release(a);
  thesis_release(b);
}

void testAppendIsAmortized() {
  // 标准③：循环里拼接 10 万次是线性时间。
  //
  // 用「这一轮循环新增多少次分配」证明，不用计时器（CI 上计时不可信）。
  // 逐份拷贝（`thesis_concat`）会是 10 万次分配；摊销追加的容量按几何级数
  // 长大，10 万次追加只该是常数次。
  const int64_t rounds = 100000;
  const uint64_t before = thesis_total_allocations();
  void *text = textOf("");   // 不可变，第一次追加会另分配一块可增长缓冲
  void *piece = textOf("x");
  for (int64_t i = 0; i < rounds; ++i) {
    void *next = thesis_text_append_take(text, piece);
    check(next != nullptr, "append returns a value");
    text = next;
  }
  const uint64_t allocations = thesis_total_allocations() - before;
  check(allocations < 64, "100k appends do not reallocate every round");
  check(thesis_text_byte_length(text) == rounds, "100k appends give the right length");
  check(asString(text) == std::string(static_cast<size_t>(rounds), 'x'), "100k appends content");
  check(thesis_is_unique(text), "100k appends leave a uniquely owned result");
  const int64_t capacity = thesis_text_capacity(text);
  check(capacity >= rounds && capacity < rounds * 4, "capacity grew geometrically");
  // 容量还够时必须就地追加：指针不动。
  void *grown = thesis_text_append_take(text, piece);
  check(grown == text, "append in place when capacity allows");
  check(thesis_text_byte_length(grown) == rounds + 1, "in-place append keeps the content");
  thesis_release(grown);
  thesis_release(piece);
}

void testAppendShared() {
  // 有人共享时**不能**就地改：那等于改了别人的值。
  void *text = textOf("ab");
  thesis_retain(text);  // 两份持有
  void *piece = textOf("c");
  void *grown = thesis_text_append_take(text, piece);
  check(grown != text, "shared text is copied, not mutated");
  check(asString(grown) == "abc", "shared append result content");
  check(asString(text) == "ab", "shared append leaves the original alone");
  thesis_release(grown);
  thesis_release(piece);
  thesis_release(text);  // append_take 已消费另一份引用。
}

}  // namespace

int testTextRuntime() {
  struct Step { const char *name; void (*fn)(); };
  const Step steps[] = {
      {"split", testSplit}, {"join", testJoin}, {"roundtrip", testSplitJoinRoundTrip},
      {"trim", testTrim}, {"trim alias", testTrimRetainsBuffer},
      {"prefix", testPrefixSuffix}, {"find", testFind},
      {"replace", testReplace}, {"case", testCase}, {"chars", testChars},
      {"raw chars", testRawCharBoundaries}, {"codepoint", testCodepointConstruction},
      {"from int", testIntConstruction}, {"bytes", testBytes}, {"bytes range", testBytesRange},
      {"concat", testConcatKeepsNul},
      {"append", testAppendIsAmortized}, {"shared", testAppendShared},
  };
  for (const Step &step : steps) {
    thesis_drain();
    const int64_t objects = thesis_live_objects();
    const uint64_t bytes = thesis_live_bytes();
    step.fn();
    thesis_drain();
    if (thesis_live_objects() != objects || thesis_live_bytes() != bytes)
      std::printf("LEAK after %s: %lld objects / %llu bytes\n", step.name,
                  static_cast<long long>(thesis_live_objects() - objects),
                  static_cast<unsigned long long>(thesis_live_bytes() - bytes));
    std::fflush(stdout);
  }
  thesis_drain();
  return failures ? 1 : 0;
}
