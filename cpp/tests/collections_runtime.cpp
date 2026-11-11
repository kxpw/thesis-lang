#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

extern "C" {
void* thesis_collection_new(int64_t, int64_t, int64_t);
int64_t thesis_collection_size(void*);
void thesis_collection_write(void*, int64_t, int64_t, const char*, int64_t, const char*);
int64_t thesis_collection_read_int(void*, int64_t, int64_t, const char*, int64_t);
const char* thesis_collection_read_text(void*, int64_t, int64_t, const char*, const char*);
int64_t thesis_collection_query(void*, int64_t, int64_t, const char*, int64_t, const char*);
void* thesis_list_new(int64_t, int64_t, int64_t);
void* thesis_list_retain(void*);
void thesis_list_release(void*);
void thesis_collection_release(void*);
void* thesis_collection_retain(void*);
int64_t thesis_collection_live();
const char* thesis_concat(const char*, const char*);
const char* thesis_path_join(const char*, const char*);
const char* thesis_retain(const char*);
void thesis_release(const char*);
int64_t thesis_text_len(const char*);
const char* thesis_text_slice(const char*, int64_t, int64_t);
bool thesis_text_contains(const char*, const char*);
const char* thesis_text_from_int(int64_t);
int64_t thesis_text_int(const char*, int64_t);
}

void test_value_collections_runtime();

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "double-release") == 0) {
    auto h = thesis_collection_new(0, 2, 2);
    thesis_collection_release(h);
    thesis_collection_release(h);  // must abort, not touch freed memory
    return 0;
  }
  test_value_collections_runtime();
  {
    auto h = thesis_collection_new(0, 2, 2);
    thesis_collection_write(h, 0, 0, "k", 0, "v");
    thesis_collection_release(h);
    std::string cmd = std::string("\"") + argv[0] + "\" double-release 2>nul";
    assert(std::system(cmd.c_str()) != 0);
  }
  // 句柄引用计数(memory-design.md §3.6 第 4 步)。
  // 计数漏掉一对 retain/release 在功能上完全看不出来 —— 集合照样能读写,
  // 只是内存只涨不停。所以这里用 `thesis_collection_live()` 断言 registry
  // 真的回到 0,而不是只断言「没崩」。
  {
    const int64_t before = thesis_collection_live();
    auto *h = thesis_collection_new(1, 0, 0);
    assert(thesis_collection_live() == before + 1);
    assert(thesis_collection_retain(h) == h);
    thesis_collection_release(h);              // refs 2 -> 1,still live
    assert(thesis_collection_live() == before + 1);
    thesis_collection_size(h);                 // 还活着,所以这一步不能 abort
    thesis_collection_release(h);              // refs 1 -> 0,unregistered
    assert(thesis_collection_live() == before);
  }

  auto map = thesis_collection_new(0, 2, 2);
  thesis_collection_write(map, 0, 0, "key", 0, "old");
  thesis_collection_write(map, 0, 0, "key", 0, "new");
  assert(thesis_collection_size(map) == 1 && thesis_collection_query(map, 0, 0, "key", 0, nullptr));
  assert(std::strcmp(thesis_collection_read_text(map, 0, 0, "key", "fallback"), "new") == 0);
  assert(std::strcmp(thesis_collection_read_text(map, 0, 0, "missing", "fallback"), "fallback") == 0);

  auto set = thesis_collection_new(1, 2, 2);
  thesis_collection_write(set, 0, 0, "a", 0, "ignored");
  thesis_collection_write(set, 0, 0, "a", 0, "ignored");
  thesis_collection_write(set, 0, 0, "b", 0, "ignored");
  assert(thesis_collection_size(set) == 2);
  auto stack = thesis_collection_new(2, 0, 0);
  thesis_collection_write(stack, 0, 1, nullptr, 0, nullptr);
  thesis_collection_write(stack, 0, 2, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(stack, 1, 0, nullptr, -1) == 2);
  assert(thesis_collection_read_int(stack, 1, 0, nullptr, -1) == 1);
  assert(thesis_collection_read_int(stack, 1, 0, nullptr, -1) == -1);

  auto queue = thesis_collection_new(3, 0, 2);
  thesis_collection_write(queue, 0, 0, "a", 0, nullptr);
  thesis_collection_write(queue, 0, 0, "b", 0, nullptr);
  assert(std::strcmp(thesis_collection_read_text(queue, 2, 0, nullptr, "x"), "a") == 0);
  assert(std::strcmp(thesis_collection_read_text(queue, 2, 0, nullptr, "x"), "b") == 0);
  assert(std::strcmp(thesis_collection_read_text(queue, 2, 2, nullptr, "x"), "x") == 0);

  auto deq = thesis_collection_new(4, 0, 0);
  thesis_collection_write(deq, 0, 2, nullptr, 0, nullptr);
  thesis_collection_write(deq, 1, 1, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(deq, 0, 0, nullptr, -1) == 1);
  assert(thesis_collection_read_int(deq, 1, 0, nullptr, -1) == 2);

  auto list = thesis_collection_new(5, 0, 0);
  for (int i = 0; i < 3; ++i) thesis_collection_write(list, 0, i, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(list, 0, 1, nullptr, -1) == 1);
  assert(thesis_collection_read_int(list, 1, 0, nullptr, -1) == 2);
  assert(thesis_collection_read_int(list, 2, 0, nullptr, -1) == 0);

  auto tree = thesis_collection_new(6, 0, 0);
  thesis_collection_write(tree, 0, 3, nullptr, 0, nullptr);
  thesis_collection_write(tree, 0, 1, nullptr, 0, nullptr);
  thesis_collection_write(tree, 0, 3, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(tree, 0, 0, nullptr, -1) == 1);
  assert(thesis_collection_size(tree) == 2 && thesis_collection_query(tree, 0, 1, nullptr, 0, nullptr));

  auto graph = thesis_collection_new(7, 0, 0);
  thesis_collection_write(graph, 0, 1, nullptr, 0, nullptr);
  thesis_collection_write(graph, 0, 2, nullptr, 0, nullptr);
  thesis_collection_write(graph, 3, 1, nullptr, 2, nullptr);
  assert(thesis_collection_query(graph, 1, 1, nullptr, 2, nullptr) == 1);
  assert(thesis_collection_query(graph, 2, 1, nullptr, 0, nullptr) == 1);
  thesis_collection_write(graph, 2, 2, nullptr, 0, nullptr);
  assert(!thesis_collection_query(graph, 0, 2, nullptr, 0, nullptr));
  assert(thesis_collection_query(graph, 1, 1, nullptr, 2, nullptr) == 0);

  char key[] = "copy";
  char text[] = "saved";
  thesis_collection_write(map, 0, 0, key, 0, text);
  key[0] = 'X'; text[0] = 'X';
  assert(std::strcmp(thesis_collection_read_text(map, 0, 0, "copy", "missing"), "saved") == 0);
  thesis_collection_write(map, 2, 0, "copy", 0, nullptr);
  assert(!thesis_collection_query(map, 0, 0, "copy", 0, nullptr));
  assert(thesis_collection_read_int(list, 0, -1, nullptr, -9) == -9);
  assert(thesis_collection_read_int(tree, 0, 100, nullptr, -9) == -9);
  auto bools = thesis_collection_new(2, 1, 1);
  thesis_collection_write(bools, 0, 1, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(bools, 1, 0, nullptr, 0) == 1);
  assert(thesis_collection_read_int(bools, 1, 0, nullptr, 0) == 0);
  thesis_collection_write(queue, 0, 0, "stable", 0, nullptr);
  const char *popped = thesis_collection_read_text(queue, 2, 0, nullptr, "missing");
  for (int i = 0; i < 1000; ++i) {
    thesis_collection_write(queue, 0, 0, "other", 0, nullptr);
    thesis_collection_read_text(queue, 2, 0, nullptr, "missing");
  }
  assert(std::strcmp(popped, "stable") == 0);
  auto *buffer = static_cast<int64_t *>(thesis_list_new(2, sizeof(int64_t), 0));
  buffer[0] = 42; buffer[1] = -1;
  assert(buffer[0] == 42 && buffer[1] == -1);
  {
    // List RC (memory-design.md §3.6 step 3): `refs | count | elemKind` sits before the payload.
    const int64_t *lh = reinterpret_cast<const int64_t *>(buffer) - 3;
    assert(lh[0] == 1 && lh[1] == 2 && lh[2] == 0);
    thesis_list_retain(buffer);
    assert(lh[0] == 2);
    thesis_list_release(buffer);
    assert(lh[0] == 1);
  }
  thesis_list_release(buffer);
  assert(thesis_list_new(0, sizeof(int64_t), 0) == nullptr);
  // Text elements are dropped with the buffer.
  {
    const char *a = thesis_concat("x", "");
    const char *b = thesis_concat("y", "");
    auto **items = static_cast<const char **>(thesis_list_new(2, sizeof(char *), 1));
    items[0] = a; items[1] = b;
    const int64_t *ha = reinterpret_cast<const int64_t *>(a) - 2;
    const int64_t *hb = reinterpret_cast<const int64_t *>(b) - 2;
    assert(ha[0] == 1 && hb[0] == 1);
    thesis_list_release(items);
    // 元素计数在最后一次 drop 时被降掉 —— 这里只能断言「没崩」,
    // 因为读已释放的头本身就是 use-after-free。
    (void)ha; (void)hb;
  }
  // 嵌套列表(elemKind == 2)必须递归释放:外层 buffer 释放时,
  // 里面每个 `{len, data}` 的 data 都是一块独立的缓冲区。
  {
    auto *inner = static_cast<int64_t *>(thesis_list_new(2, sizeof(int64_t), 0));
    auto *second = static_cast<int64_t *>(thesis_list_new(1, sizeof(int64_t), 0));
    inner[0] = 7; inner[1] = 8; second[0] = 9;
    struct ListValue { int64_t length; void *data; };
    auto *outer = static_cast<ListValue *>(thesis_list_new(2, sizeof(ListValue), 2));
    // 与发射器的两字布局一致,第二个元素也要释放,防止错误步长只通过单元素用例。
    outer[0] = {2, inner};
    outer[1] = {1, second};
    // 先给内层多留一个引用,这样释放外层之后内层还活着 —— 才能**验证**
    // 递归真的发生了:内层的 refs 必须从 2 掉到 1,而不是被 free 掉。
    thesis_list_retain(inner);
    thesis_list_retain(second);
    const int64_t *ih = reinterpret_cast<const int64_t *>(inner) - 3;
    const int64_t *sh = reinterpret_cast<const int64_t *>(second) - 3;
    assert(ih[0] == 2 && sh[0] == 2);
    thesis_list_release(outer);
    assert(ih[0] == 1 && sh[0] == 1);  // 两个元素均递归释放
    assert(ih[1] == 2 && sh[1] == 1);  // 内层内容没被动过
    thesis_list_release(inner);
    thesis_list_release(second);
  }
  thesis_list_release(nullptr);  // free(nullptr) 语义:无操作

  // Text RC (memory-design.md §3.2): `refs | size` sits right before the payload.
  const char *joined = thesis_concat("ab", "cd");
  const int64_t *header = reinterpret_cast<const int64_t *>(joined) - 2;
  assert(std::strcmp(joined, "abcd") == 0 && header[0] == 1 && header[1] == 4);
  assert(thesis_retain(joined) == joined && header[0] == 2);
  thesis_release(joined);
  assert(header[0] == 1);
  const char *path = thesis_path_join("a", "b");
  assert(std::strcmp(path, "a/b") == 0 && (reinterpret_cast<const int64_t *>(path) - 2)[0] == 1);
  thesis_release(path);
  thesis_release(joined);  // last reference: freed, must not crash

  // ---- Text 操作 ----
  //
  // 下标按**码点**算。这两条是真正的风险点:切在多字节字符中间会把
  // 半个汉字交给使用者,而那种 bug 在 ASCII 样例里完全看不出来。
  {
    // "你好" = 6 字节 / 2 码点;"héllo" 里的 é = 2 字节,所以是 6 字节 / 5 码点。
    assert(thesis_text_len("") == 0);
    assert(thesis_text_len("hello") == 5);
    assert(thesis_text_len("\xE4\xBD\xA0\xE5\xA5\xBD") == 2);
    assert(thesis_text_len("h\xC3\xA9llo") == 5);
    // 4 字节 emoji:一个码点,四个字节。
    assert(thesis_text_len("\xF0\x9F\x98\x80") == 1);

    const char *cjk = "\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96";  // 你好世
    const char *s = thesis_text_slice(cjk, 0, 2);
    assert(std::strcmp(s, "\xE4\xBD\xA0\xE5\xA5\xBD") == 0);  // 你好,不是半个字
    thesis_release(s);
    s = thesis_text_slice(cjk, 1, 3);
    assert(std::strcmp(s, "\xE5\xA5\xBD\xE4\xB8\x96") == 0);  // 好世
    thesis_release(s);

    // 越界一律夹紧:负数当 0,超长当串尾,起点在终点之后给空串。
    s = thesis_text_slice("abcd", -5, 100);
    assert(std::strcmp(s, "abcd") == 0);
    thesis_release(s);
    s = thesis_text_slice("abcd", 4, 2);
    assert(std::strcmp(s, "") == 0);
    thesis_release(s);
    s = thesis_text_slice("abcd", 2, 2);
    assert(std::strcmp(s, "") == 0);
    thesis_release(s);
    s = thesis_text_slice("", 0, 10);
    assert(std::strcmp(s, "") == 0);
    thesis_release(s);

    // 一个合法 UTF-8 片段不会出现在另一个多字节字符内部 —— 子串可以按字节找。
    assert(thesis_text_contains("hello world", "world"));
    assert(!thesis_text_contains("hello", "xyz"));
    assert(thesis_text_contains("hello", ""));      // 空串总在
    assert(thesis_text_contains("\xE4\xBD\xA0\xE5\xA5\xBD", "\xE5\xA5\xBD"));  // 你好 含 好
    // 合法片段不会在另一个字符的内部:含「好」的串里找不到「世」。
    // (注意 cannot 断言「找不到半个字的字节」—— `\xE4\xBD` 本身不是合法
    //  UTF-8,而 strstr 当然会按字节命中它。语言里也造不出这种 needle:
    //  text_slice 永远切在码点边界上。)
    assert(!thesis_text_contains("\xE4\xBD\xA0\xE5\xA5\xBD", "\xE4\xB8\x96"));  // 你好 不含 世

    // Int -> Text -> Int 往返,包括符号和 64 位端点。
    const char *n = thesis_text_from_int(-9223372036854775807LL);
    assert(thesis_text_int(n, 0) == -9223372036854775807LL);
    thesis_release(n);
    assert(thesis_text_int(thesis_text_from_int(0), -1) == 0);
    assert(thesis_text_int(thesis_text_from_int(42), -1) == 42);

    // 严格解析:任何非十进制的东西都退回 fallback,不用 0 冒充失败。
    assert(thesis_text_int("42", -1) == 42);
    assert(thesis_text_int("-7", 0) == -7);
    assert(thesis_text_int("+7", 0) == 7);
    assert(thesis_text_int("0", -1) == 0);
    assert(thesis_text_int("12 ", -1) == -1);   // 尾随空格
    assert(thesis_text_int(" 12", -1) == -1);   // 前导空格
    assert(thesis_text_int("0x10", -1) == -1);  // 十六进制
    assert(thesis_text_int("", -1) == -1);
    assert(thesis_text_int("+", -1) == -1);
    assert(thesis_text_int("-", -1) == -1);
    // 超范围必须退回 fallback,而不是静默截断。
    assert(thesis_text_int("9223372036854775808", -1) == -1);
  }
  // Permanent (literal) header: refs == -1 is never counted.
  struct { int64_t refs, size; char bytes[3]; } literal = {-1, 2, "hi"};
  thesis_retain(literal.bytes);
  thesis_release(literal.bytes);
  thesis_release(literal.bytes);
  assert(literal.refs == -1);
  return 0;
}
