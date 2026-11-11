#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../runtime/collections.h"
#include "runtime_test_types.h"

using runtime_test::Owner;
using runtime_test::Text;
using runtime_test::header;

void test_value_collections_runtime();
void test_float_runtime();

namespace {
void legacyCollections() {
  {
    const auto before = thesis_collection_live();
    void *h = thesis_collection_new(1, 0, 0);
    assert(thesis_collection_live() == before + 1);
    assert(thesis_collection_retain(h) == h && header(h).refs == 2);
    thesis_collection_release(h);
    assert(thesis_collection_live() == before + 1 && header(h).refs == 1);
    thesis_collection_size(h);
    thesis_collection_release(h);
    assert(thesis_collection_live() == before);
  }
  Owner map(thesis_collection_new(0, 2, 2));
  thesis_collection_write(map, 0, 0, Text("key"), 0, Text("old"));
  thesis_collection_write(map, 0, 0, Text("key"), 0, Text("new"));
  assert(thesis_collection_size(map) == 1);
  assert(thesis_collection_query(map, 0, 0, Text("key"), 0, nullptr));
  assert(std::strcmp(Text(thesis_collection_read_text(map, 0, 0, Text("key"), Text("fallback"))).data(), "new") == 0);
  assert(std::strcmp(Text(thesis_collection_read_text(map, 0, 0, Text("missing"), Text("fallback"))).data(), "fallback") == 0);
  Owner set(thesis_collection_new(1, 2, 2));
  thesis_collection_write(set, 0, 0, Text("a"), 0, Text("ignored"));
  thesis_collection_write(set, 0, 0, Text("a"), 0, Text("ignored"));
  thesis_collection_write(set, 0, 0, Text("b"), 0, Text("ignored"));
  assert(thesis_collection_size(set) == 2);
  Owner stack(thesis_collection_new(2, 0, 0));
  thesis_collection_write(stack, 0, 1, nullptr, 0, nullptr);
  thesis_collection_write(stack, 0, 2, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(stack, 1, 0, nullptr, -1) == 2);
  assert(thesis_collection_read_int(stack, 1, 0, nullptr, -1) == 1);
  assert(thesis_collection_read_int(stack, 1, 0, nullptr, -1) == -1);
  Owner queue(thesis_collection_new(3, 0, 2));
  thesis_collection_write(queue, 0, 0, Text("a"), 0, nullptr);
  thesis_collection_write(queue, 0, 0, Text("b"), 0, nullptr);
  assert(std::strcmp(Text(thesis_collection_read_text(queue, 2, 0, nullptr, Text("x"))).data(), "a") == 0);
  assert(std::strcmp(Text(thesis_collection_read_text(queue, 2, 0, nullptr, Text("x"))).data(), "b") == 0);
  assert(std::strcmp(Text(thesis_collection_read_text(queue, 2, 2, nullptr, Text("x"))).data(), "x") == 0);
  Owner deque(thesis_collection_new(4, 0, 0));
  thesis_collection_write(deque, 0, 2, nullptr, 0, nullptr);
  thesis_collection_write(deque, 1, 1, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(deque, 0, 0, nullptr, -1) == 1);
  assert(thesis_collection_read_int(deque, 1, 0, nullptr, -1) == 2);
  Owner linked(thesis_collection_new(5, 0, 0));
  for (int i = 0; i < 3; ++i) thesis_collection_write(linked, 0, i, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(linked, 0, 1, nullptr, -1) == 1);
  assert(thesis_collection_read_int(linked, 1, 0, nullptr, -1) == 2);
  assert(thesis_collection_read_int(linked, 2, 0, nullptr, -1) == 0);
  assert(thesis_collection_read_int(linked, 0, -1, nullptr, -9) == -9);
  Owner tree(thesis_collection_new(6, 0, 0));
  for (int i : {3, 1, 3}) thesis_collection_write(tree, 0, i, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(tree, 0, 0, nullptr, -1) == 1);
  assert(thesis_collection_size(tree) == 2);
  assert(thesis_collection_query(tree, 0, 1, nullptr, 0, nullptr));
  assert(thesis_collection_read_int(tree, 0, 100, nullptr, -9) == -9);
  Owner graph(thesis_collection_new(7, 0, 0));
  thesis_collection_write(graph, 0, 1, nullptr, 0, nullptr);
  thesis_collection_write(graph, 0, 2, nullptr, 0, nullptr);
  thesis_collection_write(graph, 3, 1, nullptr, 2, nullptr);
  assert(thesis_collection_query(graph, 1, 1, nullptr, 2, nullptr) == 1);
  assert(thesis_collection_query(graph, 2, 1, nullptr, 0, nullptr) == 1);
  thesis_collection_write(graph, 2, 2, nullptr, 0, nullptr);
  assert(!thesis_collection_query(graph, 0, 2, nullptr, 0, nullptr));
  assert(thesis_collection_query(graph, 1, 1, nullptr, 2, nullptr) == 0);
  char key[] = "copy", text[] = "saved";
  thesis_collection_write(map, 0, 0, Text(key), 0, Text(text));
  key[0] = text[0] = 'X';
  assert(std::strcmp(Text(thesis_collection_read_text(map, 0, 0, Text("copy"), Text("missing"))).data(), "saved") == 0);
  thesis_collection_write(map, 2, 0, Text("copy"), 0, nullptr);
  assert(!thesis_collection_query(map, 0, 0, Text("copy"), 0, nullptr));
  Owner bools(thesis_collection_new(2, 1, 1));
  thesis_collection_write(bools, 0, 1, nullptr, 0, nullptr);
  assert(thesis_collection_read_int(bools, 1, 0, nullptr, 0) == 1);
  assert(thesis_collection_read_int(bools, 1, 0, nullptr, 0) == 0);
  thesis_collection_write(queue, 0, 0, Text("stable"), 0, nullptr);
  Text popped(thesis_collection_read_text(queue, 2, 0, nullptr, Text("missing")));
  for (int i = 0; i < 1000; ++i) {
    thesis_collection_write(queue, 0, 0, Text("other"), 0, nullptr);
    Text discarded(thesis_collection_read_text(queue, 2, 0, nullptr, Text("missing")));
  }
  assert(std::strcmp(popped.data(), "stable") == 0);
}

void textOperations() {
  Text joined(thesis_concat(Text("ab"), Text("cd")));
  assert(std::strcmp(joined.data(), "abcd") == 0 && thesis_text_byte_length(joined) == 4);
  assert(header(joined).type_index == THESIS_HEAP_TEXT && header(joined).refs == 1);
  assert(thesis_retain(joined) == joined.get() && header(joined).refs == 2);
  thesis_release(joined);
  assert(header(joined).refs == 1);
  Text path(thesis_path_join(Text("a"), Text("b")));
  assert(std::strcmp(path.data(), "a/b") == 0);
  Text name(thesis_path_name(path));
  assert(std::strcmp(name.data(), "b") == 0);
  assert(thesis_text_len(Text("")) == 0 && thesis_text_len(Text("hello")) == 5);
  assert(thesis_text_len(Text("你好")) == 2 && thesis_text_len(Text("héllo")) == 5);
  assert(thesis_text_len(Text("😀")) == 1);
  Text cjk("你好世");
  assert(std::strcmp(Text(thesis_text_slice(cjk, 0, 2)).data(), "你好") == 0);
  assert(std::strcmp(Text(thesis_text_slice(cjk, 1, 3)).data(), "好世") == 0);
  for (const auto &range : {std::pair<int64_t, int64_t>{4, 2}, {2, 2}})
    assert(std::strcmp(Text(thesis_text_slice(Text("abcd"), range.first, range.second)).data(), "") == 0);
  assert(std::strcmp(Text(thesis_text_slice(Text("abcd"), -5, 100)).data(), "abcd") == 0);
  assert(std::strcmp(Text(thesis_text_slice(Text(""), 0, 10)).data(), "") == 0);
  assert(thesis_text_contains(Text("hello world"), Text("world")));
  assert(!thesis_text_contains(Text("hello"), Text("xyz")));
  assert(thesis_text_contains(Text("hello"), Text("")));
  assert(thesis_text_contains(Text("你好世界"), Text("好")));
  assert(!thesis_text_contains(Text("你好"), Text("世")));
  for (int64_t value : {-9223372036854775807LL, 0LL, 42LL})
    assert(thesis_text_int(Text(thesis_text_from_int(value)), -9) == value);
  for (const char *valid : {"42", "-7", "+7", "0"})
    assert(thesis_text_int(Text(valid), -999) != -999);
  for (const char *invalid : {"12 ", " 12", "0x10", "", "+", "-", "9223372036854775808"})
    assert(thesis_text_int(Text(invalid), -1) == -1);
  Text binary(std::string("a\0b", 3));
  assert(thesis_text_byte_length(binary) == 3 && thesis_text_len(binary) == 1);
  assert(thesis_text_equal(binary, Text("a")));
}
}

int main(int argc, char **argv) {
  if (argc > 1) {
    if (runtime_test::memoryDeathMode(argv[1])) return 0;
    if (std::strcmp(argv[1], "double-release") == 0) {
      void *handle = thesis_collection_new(0, 2, 2);
      thesis_collection_release(handle);
      thesis_collection_release(handle);
      return 0;  // An invalid implementation returning normally must fail the death assertion.
    }
    return 2;
  }
  test_value_collections_runtime();
  test_float_runtime();
  runtime_test::testMemoryRuntime(argv[0]);
  legacyCollections();
  textOperations();
  std::string command = std::string("\"") + argv[0] + "\" double-release";
#ifdef _WIN32
  command += " >nul 2>nul";
#else
  command += " >/dev/null 2>/dev/null";
#endif
  assert(std::system(command.c_str()) != 0);
  thesis_drain();
  assert(thesis_collection_live() == 0 && thesis_live_objects() == 0 && thesis_live_bytes() == 0);
  return 0;
}
