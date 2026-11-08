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
void* thesis_list_allocate(int64_t, int64_t);
void thesis_collection_release(void*);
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
  auto *buffer = static_cast<int64_t *>(thesis_list_allocate(2, sizeof(int64_t)));
  buffer[0] = 42; buffer[1] = -1;
  assert(buffer[0] == 42 && buffer[1] == -1);
  assert(thesis_list_allocate(0, sizeof(int64_t)) == nullptr);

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
