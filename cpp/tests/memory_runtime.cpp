#ifdef NDEBUG
#undef NDEBUG
#endif
#include "runtime_test_types.h"

#include <cassert>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

namespace runtime_test {

bool memoryDeathMode(const char *mode) {
  if (std::strcmp(mode, "profile-only") == 0) {
    for (int i = 0; i < 10000; ++i) thesis_release(thesis_text_from_utf8("x", 1));
    assert(thesis_live_objects() == 0 && thesis_live_bytes() == 0);
    return true;
  }
  struct Literal { ThesisHeader head; int64_t length; char data[1]; } literal{{-1, THESIS_HEAP_TEXT}, 0, {'\0'}};
  void *payload = &literal.length;
  if (std::strcmp(mode, "negative-retain") == 0) { thesis_retain(payload); return true; }
  if (std::strcmp(mode, "negative-release") == 0) { thesis_release(payload); return true; }
  if (std::strcmp(mode, "negative-unique") == 0) { thesis_is_unique(payload); return true; }
  if (std::strcmp(mode, "invalid-heap") == 0) { thesis_alloc(0, 8); return true; }
  if (std::strcmp(mode, "invalid-size") == 0) { thesis_alloc(NODE, sizeof(Node) + 1); return true; }
  return false;
}

void testMemoryRuntime(const char *executable) {
  const auto baseline = thesis_live_objects();
  const auto bytes = thesis_live_bytes();
  assert(!thesis_retain(nullptr));
  thesis_release(nullptr);
  assert(!thesis_is_unique(nullptr));
  {
    struct Literal { ThesisHeader head; int64_t length; char data[3]; } literal{{0, THESIS_HEAP_TEXT}, 2, {'h', 'i', '\0'}};
    static_assert(offsetof(Literal, length) == 8, "canonical Text payload offset");
    void *p = &literal.length;
    assert(sizeof(ThesisHeader) == 8 && header(p).type_index == THESIS_HEAP_TEXT);
    assert(thesis_text_data(p) == literal.data && thesis_text_byte_length(p) == 2);
    assert(thesis_retain(p) == p && !thesis_is_unique(p));
    thesis_release(p); thesis_release(p);
    assert(literal.head.refs == 0);
    literal.head.refs = std::numeric_limits<int32_t>::max();  // test fixture initialization
    assert(thesis_retain(p) == p && literal.head.refs == 0);
    thesis_release(p);
    assert(literal.head.refs == 0);
  }
  {
    Owner text(thesis_text_from_utf8("abcd", 4));
    assert(thesis_live_objects() == baseline + 1 && thesis_live_bytes() == bytes + 8 + 4 + 9);
    assert(header(text).refs == 1 && thesis_is_unique(text));
    thesis_retain(text);
    assert(header(text).refs == 2 && !thesis_is_unique(text));
    thesis_release(text);
    assert(header(text).refs == 1);
  }
  {
    void *empty = thesis_list_alloc(LIST_INT, 0, sizeof(int64_t));
    assert(empty && empty == thesis_empty_list());
    assert(header(empty).refs == 0 && header(empty).type_index == THESIS_HEAP_EMPTY_LIST);
    assert(static_cast<ThesisListPayload *>(empty)->count == 0);
    thesis_retain(empty); thesis_release(empty);
    assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
  }
  {
    Owner list(thesis_list_alloc(LIST_POINTER, 3, sizeof(void *)));
    auto *prefix = static_cast<ThesisListPayload *>(list.get());
    assert(prefix->count == 0 && prefix->capacity == 3);
    assert(thesis_live_bytes() == bytes + 8 + 16 + 3 * sizeof(void *));
    data<void *>(list)[0] = thesis_text_from_utf8("first", 5);
    prefix->count = 1;
    data<void *>(list)[1] = reinterpret_cast<void *>(uintptr_t{1});
    data<void *>(list)[2] = reinterpret_cast<void *>(uintptr_t{2});
    // Only initialized_count, not capacity, may be traversed.
  }
  assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
  {
    Owner list(thesis_list_alloc(LIST_OPTION_TEXT, 2, sizeof(OptionText)));
    data<OptionText>(list)[0] = {1, thesis_text_from_utf8("active", 6)};
    data<OptionText>(list)[1] = {0, reinterpret_cast<void *>(uintptr_t{1})};
    static_cast<ThesisListPayload *>(list.get())->count = 2;
  }
  {
    void *child = thesis_text_from_utf8("shared", 6);
    thesis_retain(child);  // second owned edge in Pair
    thesis_retain(child);  // an independent external owner survives Pair destruction
    Owner pair(thesis_alloc(PAIR, sizeof(Pair)));
    *static_cast<Pair *>(pair.get()) = {child, child};
    assert(header(child).refs == 3);
    thesis_release(pair.take());
    assert(header(child).refs == 1);
    thesis_release(child);
  }
  {
    void *list = thesis_list_alloc(LIST_INT, 2, sizeof(int64_t));
    data<int64_t>(list)[0] = 1; data<int64_t>(list)[1] = 2;
    static_cast<ThesisListPayload *>(list)->count = 2;
    void *state = thesis_alloc(THESIS_HEAP_ITERATOR, sizeof(ThesisIteratorPayload));
    *static_cast<ThesisIteratorPayload *>(state) = {list, 0};
    void *alias = thesis_retain(state);
    static_cast<ThesisIteratorPayload *>(state)->cursor = 1;
    thesis_release(state);
    assert(static_cast<ThesisIteratorPayload *>(alias)->cursor == 1 && header(alias).refs == 1);
    thesis_release(alias);  // releases the snapshot too
  }
  {
    auto *p = static_cast<Variable *>(thesis_alloc(VARIABLE, 40));
    p->bytes = 40;
    assert(thesis_live_bytes() == bytes + 48);
    thesis_release(p);  // drop changes p->bytes; accounting must have saved the original size
    assert(thesis_live_bytes() == bytes);
  }
  resetNodeVisits();
  void *head = nullptr;
  for (int i = 0; i < 100000; ++i) {
    auto *node = static_cast<Node *>(thesis_alloc(NODE, sizeof(Node)));
    node->next = head;  // move the previous owned root into the new node
    head = node;
  }
  assert(thesis_live_objects() == baseline + 100000);
  thesis_release(head);
  thesis_drain();
  assert(nodeVisits() == 100000 && nodeMaxDepth() == 1);
  assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
  for (const char *mode : {"negative-retain", "negative-release", "negative-unique", "invalid-heap", "invalid-size"}) {
    std::string command = std::string("\"") + executable + "\" " + mode;
#ifdef _WIN32
    command += " >nul 2>nul";
#else
    command += " >/dev/null 2>/dev/null";
#endif
    assert(std::system(command.c_str()) != 0);
  }
}

}  // namespace runtime_test
