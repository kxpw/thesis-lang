#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>

#include "../runtime/collections.h"
#include "../runtime/test_report.h"
#include "runtime_test_types.h"

namespace {
using namespace runtime_test;
int64_t intEqual(const void *a, const void *b) { return *static_cast<const int64_t *>(a) == *static_cast<const int64_t *>(b); }
int64_t textEqual(const void *a, const void *b) {
  return thesis_text_equal(*static_cast<void *const *>(a), *static_cast<void *const *>(b));
}
int64_t listEqual(const void *a, const void *b) {
  const void *left = *static_cast<void *const *>(a), *right = *static_cast<void *const *>(b);
  const auto count = static_cast<const ThesisListPayload *>(left)->count;
  if (count != static_cast<const ThesisListPayload *>(right)->count) return 0;
  for (int64_t i = 0; i < count; ++i) if (data<int64_t>(left)[i] != data<int64_t>(right)[i]) return 0;
  return 1;
}
void intPrint(const void *slot, void *sink) { thesis_format_int(sink, *static_cast<const int64_t *>(slot)); }
void textPrint(const void *slot, void *sink) { thesis_format_text(sink, *static_cast<void *const *>(slot)); }
void listPrint(const void *slot, void *sink) {
  const void *list = *static_cast<void *const *>(slot);
  thesis_format_raw(sink, "[");
  for (int64_t i = 0; i < static_cast<const ThesisListPayload *>(list)->count; ++i) {
    if (i) thesis_format_raw(sink, ", ");
    thesis_format_int(sink, data<int64_t>(list)[i]);
  }
  thesis_format_raw(sink, "]");
}
const ThesisValueType integers{sizeof(int64_t), intEqual, nullptr, nullptr, intPrint, nullptr};
const ThesisValueType texts{sizeof(void *), textEqual, pointerRetain, pointerRelease, textPrint, pointerVisit};
const ThesisValueType lists{sizeof(void *), listEqual, pointerRetain, pointerRelease, listPrint, pointerVisit};
const ThesisValueType options{sizeof(OptionText), nullptr, optionRetain, optionRelease, nullptr, optionVisit};
const ThesisValueType closures{sizeof(Closure), nullptr, closureRetain, closureRelease, nullptr, closureVisit};
void *makeList(int64_t a, int64_t b) {
  void *list = thesis_list_alloc(LIST_INT, 2, sizeof(int64_t));
  data<int64_t>(list)[0] = a; data<int64_t>(list)[1] = b;
  static_cast<ThesisListPayload *>(list)->count = 2;
  return list;
}
struct Tagged { int64_t tag; void *text; void *collection; };
void taggedVisit(const void *slot, ThesisVisitFn visitor, void *context) {
  const auto &value = *static_cast<const Tagged *>(slot);
  if (value.tag == 0) visitor(value.text, context);
  else if (value.tag == 1) visitor(value.collection, context);
}
void taggedRetain(void *slot) { taggedVisit(slot, retainEdge, nullptr); }
void taggedRelease(void *slot) { taggedVisit(slot, releaseEdge, nullptr); }
const ThesisValueType tagged{sizeof(Tagged), nullptr, taggedRetain, taggedRelease, nullptr, taggedVisit};

/// A Map/Set whose writes are the real COW update: a shared value detaches once
/// and the caller's slot adopts the detached copy.
struct ValueBox {
  Owner owner;
  explicit ValueBox(int64_t kind, const ThesisValueType *key, const ThesisValueType *value)
      : owner(thesis_value_collection_new(kind, key, value)) {}
  void *get() const { return owner.get(); }
  operator void *() const { return owner.get(); }
  void write(int64_t op, const void *key, const void *value) {
    owner = Owner(thesis_value_collection_write(owner.take(), op, key, value));
  }
  // Drop this name's reference (writes already replaced the owner).
  void reset() { owner = Owner(); }
};
}

void test_value_collections_runtime() {
  using namespace runtime_test;
  const auto baseline = thesis_live_objects();
  const auto bytes = thesis_live_bytes();
  {
    ValueBox a(0, &integers, &lists), b(0, &integers, &lists);
    int64_t one = 1, two = 2, missing = 99;
    void *x = makeList(3, 4), *y = makeList(5, 6);
    void *xCopy = makeList(3, 4), *yCopy = makeList(5, 6);
    a.write(0, &one, &x);
    a.write(0, &two, &y);
    b.write(0, &two, &yCopy);
    b.write(0, &one, &xCopy);
    assert(header(x).refs == 2 && header(y).refs == 2);
    std::string display;
    thesis_format_collection(&display, a.get());
    assert(display == "Map{1: [3, 4], 2: [5, 6]}");
    assert(thesis_collection_equal(a.get(), b.get()) && thesis_collection_equal(b.get(), a.get()) &&
           thesis_collection_equal(a.get(), a.get()));
    thesis_release(xCopy); thesis_release(yCopy);
    void *found = nullptr;
    assert(thesis_value_collection_read_owned(b.get(), &one, &found) && listEqual(&found, &x));
    assert(header(found).refs == 2);  // The hit adds a caller-owned reference.
    thesis_release(found);
    void *untouched = reinterpret_cast<void *>(uintptr_t{1});
    assert(!thesis_value_collection_read_owned(a.get(), &missing, &untouched));
    assert(untouched == reinterpret_cast<void *>(uintptr_t{1}));
    assert(thesis_value_collection_contains(a.get(), &one) &&
           !thesis_value_collection_contains(a.get(), &missing));
    // Replacing an existing key keeps its position and leaves the other value alone.
    // The write detaches the map once, so the replaced value's reference moves
    // from the old payload to the new one.
    a.write(0, &one, &x);
    assert(header(x).refs == 2 && thesis_collection_size(a.get()) == 2);
    a.write(0, &one, &y);
    assert(header(x).refs == 1 && header(y).refs == 3 && !thesis_collection_equal(a.get(), b.get()));
    a.write(2, &one, nullptr);
    a.write(2, &missing, nullptr);
    assert(header(y).refs == 2 && thesis_collection_size(a.get()) == 1);
    a.reset(); b.reset();
    assert(header(x).refs == 1 && header(y).refs == 1);
    thesis_release(x); thesis_release(y);
  }
  thesis_drain();
  {
    ValueBox a(1, &lists, nullptr), b(1, &lists, nullptr);
    void *x = makeList(1, 2), *copy = makeList(1, 2), *y = makeList(3, 4);
    a.write(0, &x, nullptr);
    a.write(0, &y, nullptr);
    a.write(0, &copy, nullptr);  // Duplicate element: no new entry, no new reference.
    assert(thesis_collection_size(a.get()) == 2 && header(copy).refs == 1);
    b.write(0, &y, nullptr);
    b.write(0, &copy, nullptr);
    assert(thesis_collection_equal(a.get(), b.get()) && thesis_value_collection_contains(a.get(), &copy));
    void *borrowed = nullptr;
    thesis_value_collection_at(a.get(), 0, &borrowed, nullptr);
    assert(listEqual(&borrowed, &x));
    a.write(2, &copy, nullptr);
    assert(!thesis_value_collection_contains(a.get(), &x) && !thesis_collection_equal(a.get(), b.get()));
    a.reset(); b.reset();
    assert(header(x).refs == 1 && header(copy).refs == 1 && header(y).refs == 1);
    thesis_release(x); thesis_release(copy); thesis_release(y);
  }
  thesis_drain();
  {
    ValueBox map(0, &lists, &texts);
    void *key = makeList(1, 2), *equalKey = makeList(1, 2);
    void *text = thesis_concat(Text("owned"), Text(" text"));
    map.write(0, &key, &text);
    thesis_release(text);
    void *out = nullptr;
    assert(thesis_value_collection_read_owned(map.get(), &equalKey, &out));
    assert(std::strcmp(thesis_text_data(out), "owned text") == 0);
    thesis_release(out);
    map.reset();
    thesis_release(key); thesis_release(equalKey);
  }
  thesis_drain();
  {
    Text child("active");
    ValueBox map(0, &integers, &options);
    int64_t first = 1, second = 2;
    OptionText some{1, child.get()}, none{0, reinterpret_cast<void *>(uintptr_t{1})};
    map.write(0, &first, &some);
    map.write(0, &second, &none);
    assert(header(child).refs == 2);
    map.reset();
    assert(header(child).refs == 1);  // visit + native drop must not double-release.
  }
  thesis_drain();
  {
    Text text("tagged");
    void *child = thesis_text_from_utf8("child", 5);
    ValueBox map(0, &integers, &tagged);
    int64_t key = 1;
    Tagged textValue{0, text.get(), reinterpret_cast<void *>(uintptr_t{1})};
    Tagged taggedValue{1, reinterpret_cast<void *>(uintptr_t{1}), child};
    map.write(0, &key, &textValue);
    assert(header(text).refs == 2);
    map.write(0, &key, &taggedValue);
    assert(header(text).refs == 1);
    map.reset();
    thesis_release(child);
  }
  thesis_drain();
  {
    auto *env = static_cast<Env *>(thesis_alloc(ENV, sizeof(Env)));
    env->text = thesis_text_from_utf8("captured", 8);
    env->list = makeList(1, 2);
    Closure closure{reinterpret_cast<void *>(uintptr_t{1}), env};
    ValueBox map(0, &integers, &closures);
    int64_t key = 1;
    map.write(0, &key, &closure);
    assert(header(env).refs == 2);
    thesis_release(env);
    map.reset();  // Enqueues Env, then both captured objects.
  }
  thesis_drain();
  for (int i = 0; i < 2000; ++i) {
    ValueBox map(0, &integers, &lists);
    int64_t key = i;
    void *value = makeList(i, i + 1);
    map.write(0, &key, &value);
    map.write(0, &key, &value);
    map.write(2, &key, nullptr);
    assert(header(value).refs == 1);
    thesis_release(value);
  }
  thesis_drain();
  assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
}
