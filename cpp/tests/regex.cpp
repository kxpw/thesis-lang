// 正则三内建的运行期契约测试。
//
// 这里钉的是 `runtime/regex.cpp` 的**语义**（匹配 / 查找 / 替换 / 捕获 /
// 拒绝的语法），不是语法层的端到端 —— 后者在 `thesis test examples` 的
// `examples/regex.ths` 里。
//
// 三条不能松的验收：
//   ① 线性时间：`(a*)*b` 对 10 万字符输入必须 1 秒内跑完（回溯引擎在这里
//      会跑上几十年）。这条是「example 必须确定」的可测形式。
//   ② 下标按**码点**：`regex_find("(世界)", "你好世界!")` 的 start/end 与
//      `text_slice` 的下标同一套（2 / 4），不是字节下标。
//   ③ 非法 pattern 的 `at` 指到第一个看不懂的字符（码点下标），不吞错。

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "../runtime/memory.h"
#include "../runtime/regex.h"

namespace {

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}

const uint32_t kTextListHeap = THESIS_FIRST_DYNAMIC_HEAP + 1;

void *textOf(std::string_view raw) {
  return thesis_text_from_utf8(raw.data(), static_cast<int64_t>(raw.size()));
}
std::string asString(const void *text) {
  return std::string(thesis_text_data(text), static_cast<size_t>(thesis_text_byte_length(text)));
}

struct Owner {
  void *payload;
  explicit Owner(void *p) : payload(p) {}
  ~Owner() { thesis_release(payload); }
  Owner(const Owner &) = delete;
  Owner &operator=(const Owner &) = delete;
};

/// `regex_match` 的原始形态：1 / 0 / -1。
int64_t matchRaw(const char *pattern, const char *text, int64_t *at = nullptr) {
  void *p = textOf(pattern);
  void *t = textOf(text);
  int64_t local = 0;
  const int64_t ok = thesis_regex_match_raw(p, t, at ? at : &local);
  thesis_release(p);
  thesis_release(t);
  return ok;
}

struct Found {
  int64_t status = -2;  // -1 非法、0 没有、1 找到
  int64_t start = -1;
  int64_t end = -1;
  std::vector<std::string> groups;
  int64_t at = -1;
};

Found findRaw(std::string_view pattern, std::string_view text) {
  Found found;
  void *p = textOf(pattern);
  void *t = textOf(text);
  void *groups = nullptr;
  int64_t at = 0;
  found.status = thesis_regex_find_raw(p, t, &found.start, &found.end, &groups, kTextListHeap,
                                      &at);
  found.at = at;
  if (groups != nullptr) {
    const auto *payload = static_cast<const ThesisListPayload *>(groups);
    const auto *slots = reinterpret_cast<const void *const *>(
        reinterpret_cast<const char *>(groups) + sizeof(ThesisListPayload));
    for (int64_t i = 0; i < payload->count; ++i) found.groups.push_back(asString(slots[i]));
    thesis_release(groups);
  }
  thesis_release(p);
  thesis_release(t);
  return found;
}

std::string replaceRaw(const char *pattern, const char *text, const char *to, int64_t *at = nullptr) {
  void *p = textOf(pattern);
  void *t = textOf(text);
  void *r = textOf(to);
  int64_t local = 0;
  void *out = thesis_regex_replace_raw(p, t, r, at ? at : &local);
  std::string result;
  if (out != nullptr) {
    result = asString(out);
    thesis_release(out);
  } else {
    result = "<invalid>";
  }
  thesis_release(p);
  thesis_release(t);
  thesis_release(r);
  return result;
}

void testMatch() {
  check(matchRaw("abc", "abc") == 1, "match literal");
  check(matchRaw("abc", "abcd") == 0, "match is whole-string (longer text)");
  check(matchRaw("abc", "xabc") == 0, "match is whole-string (prefix)");
  check(matchRaw("", "") == 1, "empty pattern matches empty text");
  check(matchRaw("", "a") == 0, "empty pattern does not match non-empty text");
  check(matchRaw("a*", "") == 1, "a* matches empty");
  check(matchRaw("a*", "aaa") == 1, "a* matches aaa");
  check(matchRaw("^a$", "a") == 1, "explicit anchors are the same semantics");
  check(matchRaw("b", "ab") == 0, "unanchored pattern with match() is still whole-string");
  check(matchRaw("a|ab", "ab") == 1, "whole-string tries the second alternative");
  check(matchRaw(".", "你") == 1, "dot matches one codepoint");
  check(matchRaw("..", "你好") == 1, "dot twice matches two codepoints");
}

void testCharClasses() {
  check(matchRaw("[abc]+", "abcab") == 1, "class range of literals");
  check(matchRaw("[a-c]{3}", "cab") == 1, "class with range and bounded repeat");
  check(matchRaw("[^abc]", "d") == 1, "negated class matches other");
  check(matchRaw("[^abc]", "a") == 0, "negated class rejects member");
  check(matchRaw("[a-]", "-") == 1, "trailing dash is a literal");
  check(matchRaw("[]]", "]") == 1, "leading close bracket is a literal");
  check(matchRaw("\\d+", "12345") == 1, "\\d matches digits");
  check(matchRaw("\\d+", "12a") == 0, "\\d rejects letters");
  check(matchRaw("\\w+", "a_1Z") == 1, "\\w matches word characters");
  check(matchRaw("\\s", " ") == 1, "\\s matches space");
  check(matchRaw("\\s", "\t") == 1, "\\s matches tab");
  check(matchRaw("a\\.b", "a.b") == 1, "escaped dot is literal");
  check(matchRaw("a\\.b", "axb") == 0, "escaped dot is not any-char");
  check(matchRaw("[\\d-]+", "1-2") == 1, "escaped set inside class");
  check(matchRaw("\\.", ".") == 1, "escape outside class");
  check(matchRaw("[一-龥]+", "你好") == 1, "class over non-ASCII range");
}

void testQuantifiers() {
  check(matchRaw("a?", "") == 1, "? allows zero");
  check(matchRaw("ab?c", "ac") == 1, "? allows one skipped");
  check(matchRaw("a+", "") == 0, "+ requires one");
  check(matchRaw("(ab)+", "ababab") == 1, "+ over a group");
  check(matchRaw("a{2,3}", "aa") == 1, "bounded repeat lower bound");
  check(matchRaw("a{2,3}", "a") == 0, "bounded repeat rejects too short");
  check(matchRaw("a{2,3}", "aaaa") == 0, "bounded repeat rejects too long (whole match)");
  check(matchRaw("a{3}", "aaa") == 1, "exact repeat");
  check(matchRaw("a{2,}", "aaaaa") == 1, "open-ended repeat");
  check(matchRaw("a{0,}", "") == 1, "{0,} behaves like *");
}

void testFind() {
  {
    const Found found = findRaw("a+", "baaac");
    check(found.status == 1 && found.start == 1 && found.end == 4, "find is leftmost, greedy");
    check(found.groups.empty(), "no groups -> empty list");
  }
  {
    const Found found = findRaw("^b", "ab");
    check(found.status == 0, "^ only matches the beginning of the whole text");
  }
  {
    const Found found = findRaw("b$", "ab");
    check(found.status == 1 && found.start == 1 && found.end == 2, "$ matches the end");
  }
  {
    const Found found = findRaw("c", "ab");
    check(found.status == 0, "no match returns 0 and no groups");
  }
  {
    const Found found = findRaw("", "abc");
    check(found.status == 1 && found.start == 0 && found.end == 0, "empty pattern matches at 0");
  }
  {
    const Found found = findRaw("", "");
    check(found.status == 1 && found.start == 0 && found.end == 0, "empty pattern, empty text");
  }
  {
    const Found found = findRaw("a|ab", "ab");
    check(found.start == 0 && found.end == 1, "alternation is left-first: a|ab picks a");
  }
  {
    const Found found = findRaw("x*", "abc");
    check(found.start == 0 && found.end == 0, "x* matches empty at 0");
  }
}

void testGroups() {
  {
    const Found found = findRaw("(a+)(b+)", "xaabbby");
    check(found.status == 1 && found.start == 1 && found.end == 6, "grouped find span");
    check(found.groups.size() == 2, "two groups");
    check(found.groups.size() == 2 && found.groups[0] == "aa" && found.groups[1] == "bbb",
          "group texts");
  }
  {
    const Found found = findRaw("(a)|(b)", "b");
    check(found.groups.size() == 2, "two groups, one participated");
    check(found.groups.size() == 2 && found.groups[0].empty() && found.groups[1] == "b",
          "unmatched group is empty text");
  }
  {
    const Found found = findRaw("((a)(b))", "ab");
    check(found.groups.size() == 3, "nested groups are numbered by open paren");
    check(found.groups.size() == 3 && found.groups[0] == "ab" && found.groups[1] == "a" &&
              found.groups[2] == "b",
          "nested group texts");
  }
  {
    // 捕获槽在重复里取**最后一次**迭代（和回溯引擎一致）。
    const Found found = findRaw("(ab)+", "abab");
    check(found.groups.size() == 1 && found.groups[0] == "ab", "capture keeps the last iteration");
  }
}

void testUtf8Indices() {
  {
    const Found found = findRaw("(世界)", "你好世界!");
    check(found.status == 1 && found.start == 2 && found.end == 4, "UTF-8 indices are codepoints");
    check(found.groups.size() == 1 && found.groups[0] == "世界", "UTF-8 group text");
  }
  {
    const Found found = findRaw(".", "你好");
    check(found.start == 0 && found.end == 1, "dot consumes one codepoint (3 bytes)");
  }
  {
    const Found found = findRaw("好", "你好");
    check(found.start == 1 && found.end == 2, "literal non-ASCII codepoint index");
  }
  {
    const Found found = findRaw("\\d+", "价格:1234元");
    check(found.status == 1 && found.start == 3 && found.end == 7, "ASCII class in mixed text");
  }
}

void testInputAndCapturePaths() {
  const Found nul = findRaw(std::string_view("(\0.)", 4), std::string_view("x\0y", 3));
  check(nul.status == 1 && nul.start == 1 && nul.end == 3 &&
            nul.groups == std::vector<std::string>{std::string("\0y", 2)},
        "ASCII input and pattern preserve embedded NUL");

  const Found bad = findRaw("(�)", "x\xc0\x80!");
  check(bad.status == 1 && bad.start == 1 && bad.end == 2 &&
            bad.groups == std::vector<std::string>{"\xc0\x80"},
        "overlong sequence is one replacement codepoint and retains its captured bytes");

  const Found branch = findRaw("(a(b)c)|(a(b))", "ab!");
  check(branch.status == 1 && branch.groups == std::vector<std::string>{"", "", "ab", "b"},
        "failed higher-priority branch cannot overwrite sibling captures");

  Owner pat(textOf("(界+)"));
  Owner hay(textOf("🙂界界!"));
  int64_t start = -1, end = -1;
  check(thesis_regex_find_raw(pat.payload, hay.payload, &start, &end, nullptr, kTextListHeap,
                             nullptr) == 1 && start == 1 && end == 3,
        "find without capture output returns greedy codepoint span");
  check(replaceRaw("", "🙂界", "-") == "-🙂-界-", "empty match advances one Unicode codepoint");
}

void testInvalidPatterns() {
  struct Case {
    const char *pattern;
    int64_t at;
    const char *what;
  };
  const Case cases[] = {
      {"(", 0, "unterminated group points at the paren"},
      {"🙂界(", 2, "invalid pattern after multibyte prefix uses codepoint offset"},
      {")", 0, "stray close paren"},
      {"a)", 1, "stray close paren after an atom"},
      {"*", 0, "quantifier without atom"},
      {"a**", 2, "double quantifier"},
      {"[abc", 0, "unterminated class points at the bracket"},
      {"[z-a]", 2, "reversed range points at the dash"},
      {"[a", 0, "unterminated class with one element"},
      {"\\1", 0, "backreference is rejected"},
      {"\\b", 0, "word boundary is rejected"},
      {"\\q", 0, "unknown escape is rejected"},
      {"(?=x)", 0, "lookahead is rejected"},
      {"(?:x)", 0, "non-capturing group is rejected"},
      {"(?<name>x)", 0, "named group is rejected"},
      {"a{2,1}", 1, "reversed bounds point at the brace"},
      {"a{1001}", 1, "repeat above the documented cap"},
      {"a{", 1, "unterminated brace"},
      {"a{}", 1, "brace without digits"},
  };
  for (const Case &item : cases) {
    int64_t at = -100;
    check(matchRaw(item.pattern, "x", &at) == -1, item.what);
    check(at == item.at, (std::string(item.what) + " (at)").c_str());
    // 三个原语走同一张解析器：find / replace 的 at 必须一致。
    const Found found = findRaw(item.pattern, "x");
    check(found.status == -1 && found.at == item.at, (std::string(item.what) + " (find at)").c_str());
    int64_t replaceAt = -100;
    const std::string replaced = replaceRaw(item.pattern, "x", "y", &replaceAt);
    check(replaced == "<invalid>" && replaceAt == item.at,
          (std::string(item.what) + " (replace at)").c_str());
  }
}

void testReplace() {
  check(replaceRaw("a+", "baaacaa", "X") == "bXcX", "replace all non-overlapping matches");
  check(replaceRaw("(\\w+)@(\\w+)", "bob@example", "$2:$1") == "example:bob",
        "$1/$2 swap captures");
  check(replaceRaw("a", "abc", "[$0]") == "[a]bc", "$0 is the whole match");
  check(replaceRaw("a", "abc", "$$") == "$bc", "$$ is a literal dollar");
  check(replaceRaw("a", "abc", "$9") == "bc", "group beyond the pattern count is empty");
  check(replaceRaw("(b)", "abc", "$1$1") == "abbc", "group repeated in the replacement");
  check(replaceRaw("z", "abc", "x") == "abc", "no match leaves the text alone");
  check(replaceRaw("", "abc", "-") == "-a-b-c-", "empty pattern replaces at every boundary");
  check(replaceRaw("", "", "-") == "-", "empty pattern, empty text");
  check(replaceRaw("a*", "baa", "-") == "-b--",
        "empty match adjacent to the previous non-empty one is replaced (Python 3.7+ rule)");
  check(replaceRaw("你", "你好你", "X") == "X好X", "UTF-8 replace");
  check(replaceRaw("[0-9]+", "a1b22c", "#") == "a#b#c", "class-based replace");
  check(replaceRaw("$", "abc", "!") == "abc!", "$ matches the end and replaces empty there");
  check(replaceRaw("^", "abc", ">") == ">abc", "^ matches the start");
  check(replaceRaw("b", "abc", "$") == "a$c", "a lone dollar at the end is literal");
}

void testRedos() {
  // `(a*)*b`：回溯引擎在这里是 2^n；Pike VM 必须线性跑完。
  const std::string text(100000, 'a');
  void *p = textOf("(a*)*b");
  void *t = thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
  const auto begun = std::chrono::steady_clock::now();
  int64_t at = 0;
  const int64_t matched = thesis_regex_match_raw(p, t, &at);
  const auto elapsed = std::chrono::steady_clock::now() - begun;
  const double seconds = std::chrono::duration<double>(elapsed).count();
  std::printf("ReDoS regression: (a*)*b over %zu chars in %.3fs\n", text.size(), seconds);
  check(matched == 0, "ReDoS pattern does not match");
  check(seconds < 1.0, "ReDoS pattern finishes within one second");
  thesis_release(p);
  thesis_release(t);
}

}  // namespace

int main() {
  testMatch();
  testCharClasses();
  testQuantifiers();
  testFind();
  testGroups();
  testUtf8Indices();
  testInputAndCapturePaths();
  testInvalidPatterns();
  testReplace();
  testRedos();
  if (failures) {
    std::printf("%d 处正则契约不满足\n", failures);
    return 1;
  }
  std::printf("正则运行期契约全部通过\n");
  return 0;
}
