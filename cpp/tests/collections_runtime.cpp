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
}

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "double-release") == 0) {
    auto h = thesis_collection_new(0, 2, 2);
    thesis_collection_release(h);
    thesis_collection_release(h);  // must abort, not touch freed memory
    return 0;
  }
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
    inner[0] = 7; inner[1] = 8;
    auto *outer = static_cast<int64_t *>(thesis_list_new(1, sizeof(int64_t) * 3, 2));
    // 元素布局就是 `{ i64 len, ptr data, i64 cursor }`,所以按 3 个 i64 写。
    outer[0] = 2;
    *reinterpret_cast<int64_t **>(&outer[1]) = inner;
    outer[2] = 0;
    // 先给内层多留一个引用,这样释放外层之后内层还活着 —— 才能**验证**
    // 递归真的发生了:内层的 refs 必须从 2 掉到 1,而不是被 free 掉。
    thesis_list_retain(inner);
    const int64_t *ih = reinterpret_cast<const int64_t *>(inner) - 3;
    assert(ih[0] == 2);
    thesis_list_release(outer);
    assert(ih[0] == 1);          // 外层那次 drop 递归到了内层
    assert(ih[1] == 2);          // 内层内容没被动过
    thesis_list_release(inner);  // 收尾:refs 1 -> 0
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
  // Permanent (literal) header: refs == -1 is never counted.
  struct { int64_t refs, size; char bytes[3]; } literal = {-1, 2, "hi"};
  thesis_retain(literal.bytes);
  thesis_release(literal.bytes);
  thesis_release(literal.bytes);
  assert(literal.refs == -1);
  return 0;
}
