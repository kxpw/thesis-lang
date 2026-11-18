#ifdef NDEBUG
#undef NDEBUG
#endif
#include "runtime_test_types.h"
#include "../runtime/collections.h"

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
  // 6.1 起 refs 为负数表示「共享」，不再是致命错误；只有真正非法的入参才该死。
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
  // ---- 6.1 三态计数：共享标记、原子加减、账目迁移、写时复制 ----
  const auto sharedBaseline = thesis_shared_live_objects();
  assert(sharedBaseline == 0 && thesis_shared_live_bytes() == 0);
  thesis_reset_atomic_refcount_ops();
  {
    Owner list(thesis_list_alloc(LIST_INT, 4, sizeof(int64_t)));
    auto *prefix = static_cast<ThesisListPayload *>(list.get());
    data<int64_t>(list)[0] = 7;
    prefix->count = 1;
    assert(thesis_is_unique(list.get()) && header(list).refs == 1);
    thesis_share(list.get());
    thesis_share(list.get());  // 幂等：再标一次什么都不做
    assert(header(list).refs == -1 && !thesis_is_unique(list.get()));
    // 标记用普通写入，不是计数操作：单线程程序零原子计数。
    assert(thesis_atomic_refcount_ops() == 0);
    // 账目从线程本地挪到进程级，总数不变。
    assert(thesis_live_objects() == baseline + 1 && thesis_shared_live_objects() == 1);
    thesis_retain(list.get());
    assert(header(list).refs == -2 && thesis_atomic_refcount_ops() == 1);
    thesis_release(list.get());
    assert(header(list).refs == -1 && thesis_atomic_refcount_ops() == 2);
    // 写时复制：共享的缓冲区上追加必须拷贝，原值不动。
    void *original = list.get();
    int64_t appended = 9;
    void *grown = thesis_list_append_take(thesis_retain(original), LIST_INT, sizeof(int64_t), &appended);
    assert(grown != original);
    assert(header(original).refs == -1);
    assert(static_cast<ThesisListPayload *>(original)->count == 1 &&
           data<int64_t>(original)[0] == 7);
    assert(header(grown).refs == 1 && data<int64_t>(grown)[0] == 7 &&
           data<int64_t>(grown)[1] == 9);
    thesis_release(grown);
    assert(thesis_shared_live_objects() == 1);
  }
  assert(header(thesis_empty_list()).refs == 0);
  thesis_share(thesis_empty_list());  // 永久对象：标记是空操作
  assert(header(thesis_empty_list()).refs == 0);
  assert(thesis_live_objects() == baseline && thesis_shared_live_objects() == 0 &&
         thesis_shared_live_bytes() == 0);
  {
    // 标记沿类型表 visit 走到子对象：列表和它的两个 Text 都变成共享。
    thesis_reset_atomic_refcount_ops();
    Owner list(thesis_list_alloc(LIST_POINTER, 2, sizeof(void *)));
    auto *prefix = static_cast<ThesisListPayload *>(list.get());
    void *first = thesis_text_from_utf8("a", 1);
    void *second = thesis_text_from_utf8("bb", 2);
    data<void *>(list)[0] = first;
    data<void *>(list)[1] = second;
    prefix->count = 2;
    thesis_share(list.get());
    assert(header(list).refs < 0 && header(first).refs < 0 && header(second).refs < 0);
    assert(thesis_shared_live_objects() == 3 && thesis_atomic_refcount_ops() == 0);
    assert(thesis_live_objects() == baseline + 3);
  }
  // 共享对象在别的线程上归零也要把账还回进程级基线（单线程下等价）。
  assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes &&
         thesis_shared_live_objects() == 0 && thesis_shared_live_bytes() == 0);
  for (const char *mode : {"invalid-heap", "invalid-size"}) {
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
