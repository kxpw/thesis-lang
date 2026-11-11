#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <cstring>

#include <string>
#include "../runtime/test_report.h"

extern "C" {
void *thesis_collection_new(int64_t, int64_t, int64_t);
void thesis_collection_write(void *, int64_t, int64_t, const char *, int64_t, const char *);
void thesis_collection_release(void *);
int64_t thesis_collection_size(void *);
int64_t thesis_collection_live();
void *thesis_list_new(int64_t, int64_t, int64_t);
void *thesis_list_retain(void *);
void thesis_list_release(void *);
const char *thesis_concat(const char *, const char *);
const char *thesis_retain(const char *);
void thesis_release(const char *);
}

namespace {
struct ListValue { int64_t length; void *data; };
int64_t intEqual(const void *a, const void *b) {
  return *static_cast<const int64_t *>(a) == *static_cast<const int64_t *>(b);
}
int64_t textEqual(const void *a, const void *b) {
  return std::strcmp(*static_cast<const char *const *>(a),
                     *static_cast<const char *const *>(b)) == 0;
}
void textRetain(void *p) { thesis_retain(*static_cast<const char **>(p)); }
void textRelease(void *p) { thesis_release(*static_cast<const char **>(p)); }
int64_t listEqual(const void *a, const void *b) {
  const auto &left = *static_cast<const ListValue *>(a);
  const auto &right = *static_cast<const ListValue *>(b);
  if (left.length != right.length) return 0;
  const auto *x = static_cast<const int64_t *>(left.data);
  const auto *y = static_cast<const int64_t *>(right.data);
  for (int64_t i = 0; i < left.length; ++i) if (x[i] != y[i]) return 0;
  return 1;
}
void listRetain(void *p) { thesis_list_retain(static_cast<ListValue *>(p)->data); }
void listRelease(void *p) { thesis_list_release(static_cast<ListValue *>(p)->data); }
void intPrint(const void *p, void *sink) { thesis_format_int(sink, *static_cast<const int64_t *>(p)); }
void textPrint(const void *p, void *sink) { thesis_format_text(sink, *static_cast<const char *const *>(p)); }
void listPrint(const void *p, void *sink) {
  const auto &list = *static_cast<const ListValue *>(p);
  thesis_format_raw(sink, "[");
  for (int64_t i = 0; i < list.length; ++i) {
    if (i) thesis_format_raw(sink, ", ");
    thesis_format_int(sink, static_cast<const int64_t *>(list.data)[i]);
  }
  thesis_format_raw(sink, "]");
}
const ThesisValueType integers = {sizeof(int64_t), intEqual, nullptr, nullptr, intPrint};
const ThesisValueType texts = {sizeof(const char *), textEqual, textRetain, textRelease, textPrint};
const ThesisValueType lists = {sizeof(ListValue), listEqual, listRetain, listRelease, listPrint};
ListValue makeList(int64_t a, int64_t b) {
  auto *data = static_cast<int64_t *>(thesis_list_new(2, sizeof(int64_t), 0));
  data[0] = a; data[1] = b;
  return {2, data};
}
int64_t refs(const ListValue &value) {
  return (static_cast<const int64_t *>(value.data) - 3)[0];
}
}

void test_value_collections_runtime() {
  const auto baseline = thesis_collection_live();
  {
    // Legacy Map/Set equality also ignores insertion order, not just addresses.
    void *a = thesis_collection_new(0, 2, 0);
    void *b = thesis_collection_new(0, 2, 0);
    thesis_collection_write(a, 0, 0, "a", 1, nullptr);
    thesis_collection_write(a, 0, 0, "b", 2, nullptr);
    thesis_collection_write(b, 0, 0, "b", 2, nullptr);
    thesis_collection_write(b, 0, 0, "a", 1, nullptr);
    assert(thesis_collection_equal(a, b) && thesis_collection_equal(b, a));
    std::string display;
    thesis_format_collection(&display, a);
    assert(display == "Map{\"a\": 1, \"b\": 2}");  // native strings have no Thesis Text header
    thesis_collection_write(b, 0, 0, "a", 9, nullptr);
    assert(!thesis_collection_equal(a, b));
    thesis_collection_release(a); thesis_collection_release(b);
    a = thesis_collection_new(1, 0, 0);
    b = thesis_collection_new(1, 0, 0);
    thesis_collection_write(a, 0, 1, nullptr, 0, nullptr);
    thesis_collection_write(a, 0, 2, nullptr, 0, nullptr);
    thesis_collection_write(b, 0, 2, nullptr, 0, nullptr);
    thesis_collection_write(b, 0, 1, nullptr, 0, nullptr);
    assert(thesis_collection_equal(a, b));
    thesis_collection_write(b, 2, 1, nullptr, 0, nullptr);
    assert(!thesis_collection_equal(a, b));
    thesis_collection_release(a); thesis_collection_release(b);
  }
  {
    // Map<Int,List<Int>> owns buffers independently of the caller's lifetime.
    void *a = thesis_value_collection_new(0, &integers, &lists);
    void *b = thesis_value_collection_new(0, &integers, &lists);
    int64_t one = 1, two = 2, missing = 99;
    ListValue x = makeList(3, 4), y = makeList(5, 6);
    ListValue xCopy = makeList(3, 4), yCopy = makeList(5, 6);
    thesis_value_collection_write(a, 0, &one, &x);
    thesis_value_collection_write(a, 0, &two, &y);
    thesis_value_collection_write(b, 0, &two, &yCopy);
    thesis_value_collection_write(b, 0, &one, &xCopy);
    assert(refs(x) == 2 && refs(y) == 2);
    std::string display;
    thesis_format_collection(&display, a);
    assert(display == "Map{1: [3, 4], 2: [5, 6]}");
    assert(thesis_collection_equal(a, b) && thesis_collection_equal(b, a));
    assert(thesis_collection_equal(a, a));
    thesis_list_release(xCopy.data); thesis_list_release(yCopy.data);
    ListValue found{};
    assert(thesis_value_collection_read(b, &one, &found));
    assert(listEqual(&found, &x));
    assert(refs(found) == 1);  // read borrows, not an unbalanced extra reference
    ListValue untouched{123, nullptr};
    assert(!thesis_value_collection_read(a, &missing, &untouched));
    assert(untouched.length == 123 && untouched.data == nullptr);
    assert(thesis_value_collection_contains(a, &one));
    assert(!thesis_value_collection_contains(a, &missing));
    // Replacement acquires its new children before dropping the old ones.
    thesis_value_collection_write(a, 0, &one, &x);
    assert(refs(x) == 2 && thesis_collection_size(a) == 2);
    thesis_value_collection_write(a, 0, &one, &y);
    assert(refs(x) == 1 && refs(y) == 3 && !thesis_collection_equal(a, b));
    thesis_value_collection_write(a, 2, &one, nullptr);
    assert(refs(y) == 2 && thesis_collection_size(a) == 1);
    thesis_value_collection_write(a, 2, &missing, nullptr);
    assert(thesis_collection_size(a) == 1);
    thesis_collection_release(a); thesis_collection_release(b);
    assert(refs(x) == 1 && refs(y) == 1);
    thesis_list_release(x.data); thesis_list_release(y.data);
  }
  {
    // Composite keys are compared structurally, including duplicate Set inserts.
    void *a = thesis_value_collection_new(1, &lists, nullptr);
    void *b = thesis_value_collection_new(1, &lists, nullptr);
    ListValue x = makeList(1, 2), equalX = makeList(1, 2), y = makeList(3, 4);
    thesis_value_collection_write(a, 0, &x, nullptr);
    thesis_value_collection_write(a, 0, &y, nullptr);
    thesis_value_collection_write(a, 0, &equalX, nullptr);
    assert(thesis_collection_size(a) == 2 && refs(equalX) == 1);
    thesis_value_collection_write(b, 0, &y, nullptr);
    thesis_value_collection_write(b, 0, &equalX, nullptr);
    assert(thesis_collection_equal(a, b));
    assert(thesis_value_collection_contains(a, &equalX));
    ListValue borrowed{};
    thesis_value_collection_at(a, 0, &borrowed, nullptr);
    assert(listEqual(&borrowed, &x));
    thesis_value_collection_write(a, 2, &equalX, nullptr);
    assert(!thesis_value_collection_contains(a, &x));
    assert(!thesis_collection_equal(a, b));
    thesis_collection_release(a); thesis_collection_release(b);
    assert(refs(x) == 1 && refs(equalX) == 1 && refs(y) == 1);
    thesis_list_release(x.data); thesis_list_release(equalX.data); thesis_list_release(y.data);
  }
  {
    void *map = thesis_value_collection_new(0, &lists, &texts);
    ListValue key = makeList(1, 2), equalKey = makeList(1, 2);
    const char *value = thesis_concat("owned", " text");
    thesis_value_collection_write(map, 0, &key, &value);
    thesis_release(value);  // the box keeps its own reference
    const char *out = nullptr;
    assert(thesis_value_collection_read(map, &equalKey, &out));
    assert(std::strcmp(out, "owned text") == 0);
    thesis_collection_release(map);
    thesis_list_release(key.data); thesis_list_release(equalKey.data);
  }
  // Repeated create/replace/remove/drop must not retain collection handles.
  for (int i = 0; i < 2000; ++i) {
    void *map = thesis_value_collection_new(0, &integers, &lists);
    ListValue value = makeList(i, i + 1);
    int64_t key = i;
    thesis_value_collection_write(map, 0, &key, &value);
    thesis_value_collection_write(map, 0, &key, &value);
    thesis_value_collection_write(map, 2, &key, nullptr);
    assert(refs(value) == 1);
    thesis_list_release(value.data);
    thesis_collection_release(map);
  }
  assert(thesis_collection_live() == baseline);
}
