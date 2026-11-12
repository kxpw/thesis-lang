// Transitional scalar ABI for the native collection tests. Source programs go
// through the typed insertion-ordered API in collections.cpp; this file keeps
// the old Int/Bool/Text Map/Set entrypoints so existing native coverage keeps
// running until the 1.9 API cleanup.

#include "collections.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <string>
#include <variant>

#include "memory.h"

namespace {
using Value = std::variant<int64_t, std::string>;
using Map = std::map<Value, Value>;
using Set = std::set<Value>;

[[noreturn]] void fail(const char *message) {
  std::fprintf(stderr, "thesis collection error: %s\n", message);
  std::abort();
}
template<class F> auto boundary(F f) noexcept -> decltype(f()) {
  try { return f(); }
  catch (const std::exception &e) { fail(e.what()); }
  catch (...) { fail("unknown runtime failure"); }
}

void checkTag(int64_t tag) { if (tag < 0 || tag > 2) fail("invalid type tag"); }
Value value(int64_t tag, int64_t number, const void *text) {
  if (tag == 2) {
    if (!text) fail("null text value");
    return std::string(thesis_text_data(text));
  }
  if (tag == 1 && number != 0 && number != 1) fail("invalid Bool value");
  return number;
}

struct ScalarCollection {
  int64_t kind, keyType, valueType;
  Map map;
  Set set;
};

void visitScalar(const void *payload, ThesisVisitFn, void *) { (void)payload; }

void dropScalar(void *payload) {
  static_cast<ScalarCollection *>(payload)->~ScalarCollection();
}

ScalarCollection &get(void *handle) {
  if (!handle) fail("null collection handle");
  return *static_cast<ScalarCollection *>(handle);
}
}  // namespace

// The scalar ABI predates descriptor-backed collections and has a different
// payload layout, so it owns a private fixed heap type instead of sharing the
// typed Collection descriptor.


extern "C" const ThesisHeapTypeInfo *thesis_scalar_collection_type_info() noexcept {
  static const ThesisHeapTypeInfo info{sizeof(ScalarCollection), nullptr, visitScalar, dropScalar};
  return &info;
}

extern "C" void *thesis_collection_new(int64_t kind, int64_t keyType, int64_t valueType) noexcept {
  return boundary([&]() -> void * {
    if (kind != 0 && kind != 1) fail("only Map and Set remain in the scalar ABI");
    checkTag(keyType);
    checkTag(valueType);
    auto *c = new (thesis_alloc(THESIS_HEAP_SCALAR_COLLECTION, sizeof(ScalarCollection))) ScalarCollection();
    c->kind = kind;
    c->keyType = keyType;
    c->valueType = valueType;
    return static_cast<void *>(c);
  });
}

extern "C" void thesis_collection_write(void *handle, int64_t op, int64_t a, const void *at,
                                         int64_t b, const void *bt) noexcept {
  boundary([&] {
    auto &c = get(handle);
    if (op != 0 && op != 2) fail("invalid scalar write operation");
    Value key = value(c.keyType, a, at);
    if (c.kind == 0) {
      if (op == 0) c.map.insert_or_assign(key, value(c.valueType, b, bt));
      else c.map.erase(key);
    } else {
      if (op == 0) c.set.insert(key);
      else c.set.erase(key);
    }
  });
}

extern "C" int64_t thesis_collection_read_int(void *handle, int64_t op, int64_t a,
                                               const void *at, int64_t fallback) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = get(handle);
    if (op != 0) fail("invalid scalar read operation");
    if (c.valueType == 2) fail("expected numeric collection");
    if (c.kind != 0) fail("Set has no mapped value");
    auto it = c.map.find(value(c.keyType, a, at));
    return it == c.map.end() ? fallback : std::get<int64_t>(it->second);
  });
}

extern "C" void *thesis_collection_read_text(void *handle, int64_t op, int64_t a,
                                              const void *at, const void *fallback) noexcept {
  return boundary([&]() -> void * {
    auto &c = get(handle);
    if (op != 0 || c.valueType != 2 || !fallback) fail("expected text collection and fallback");
    auto it = c.map.find(value(c.keyType, a, at));
    const std::string text = it == c.map.end() ? std::string(thesis_text_data(fallback))
                                               : std::get<std::string>(it->second);
    return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
  });
}

extern "C" int64_t thesis_collection_query(void *handle, int64_t op, int64_t a,
                                            const void *at, int64_t, const void *) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = get(handle);
    if (op != 0) fail("unsupported scalar query operation");
    const Value key = value(c.keyType, a, at);
    return c.kind == 0 ? static_cast<int64_t>(c.map.count(key))
                       : static_cast<int64_t>(c.set.count(key));
  });
}

extern "C" void *thesis_collection_retain(void *handle) noexcept {
  return handle ? thesis_retain(handle) : nullptr;
}
extern "C" void thesis_collection_release(void *handle) noexcept {
  if (handle) thesis_release(handle);
}
extern "C" int64_t thesis_collection_live() noexcept { return 0; }

// The scalar ABI has its own payload, so it also owns size/equality entrypoints.
extern "C" int64_t thesis_scalar_collection_size(void *handle) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = get(handle);
    return c.kind == 0 ? static_cast<int64_t>(c.map.size()) : static_cast<int64_t>(c.set.size());
  });
}
extern "C" int64_t thesis_scalar_collection_equal(void *left, void *right) noexcept {
  return boundary([&]() -> int64_t {
    auto &a = get(left);
    auto &b = get(right);
    if (a.kind != b.kind || a.keyType != b.keyType || a.valueType != b.valueType) return 0;
    return a.kind == 0 ? a.map == b.map : a.set == b.set;
  });
}
