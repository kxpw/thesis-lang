#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "value_type.h"
#include "test_report.h"

namespace {
using Value = std::variant<int64_t, std::string>;
using Map = std::map<Value, Value>;
using Set = std::set<Value>;
using Graph = std::map<Value, Set>;
using Storage = std::variant<Map, Set, std::vector<Value>, std::deque<Value>, std::list<Value>, Graph>;

// Each box owns a copy, never an address into the caller's stack. The descriptor
// visits only the active fields, so padding and inactive enum lanes are opaque.
struct OwnedValue {
  const ThesisValueType *type = nullptr;
  void *bytes = nullptr;
  OwnedValue() = default;
  OwnedValue(const ThesisValueType *t, const void *source) : type(t) {
    if (!t || t->size < 0 || !source) std::abort();
    bytes = std::malloc(t->size == 0 ? 1 : static_cast<size_t>(t->size));
    if (!bytes) std::abort();
    std::memcpy(bytes, source, static_cast<size_t>(t->size));
    if (type->retain) type->retain(bytes);
  }
  OwnedValue(const OwnedValue &) = delete;
  OwnedValue &operator=(const OwnedValue &) = delete;
  OwnedValue(OwnedValue &&other) noexcept : type(other.type), bytes(other.bytes) {
    other.bytes = nullptr;
  }
  OwnedValue &operator=(OwnedValue &&other) noexcept {
    if (this != &other) {
      reset();
      type = other.type;
      bytes = other.bytes;
      other.bytes = nullptr;
    }
    return *this;
  }
  ~OwnedValue() { reset(); }
  void reset() noexcept {
    if (!bytes) return;
    if (type->release) type->release(bytes);
    freeBytesOnly();
  }
  void freeBytesOnly() noexcept {
    std::free(bytes);
    bytes = nullptr;
  }
  void visit(ThesisVisitFn visitor, void *context) const {
    if (bytes && type->visit) type->visit(bytes, visitor, context);
  }
};
struct ValueEntry {
  OwnedValue key;
  OwnedValue value;
};
struct ValueCollection {
  const ThesisValueType *keyType;
  const ThesisValueType *valueType;  // null for Set
  std::vector<ValueEntry> entries;
  size_t find(const void *key) const {
    for (size_t i = 0; i < entries.size(); ++i)
      if (keyType->equal(entries[i].key.bytes, key)) return i;
    return entries.size();
  }
};

struct Collection {
  int64_t kind, keyType, valueType;
  Storage data;
  std::unique_ptr<ValueCollection> values;
};
// Transitional, non-owning membership diagnostics only; removal is scheduled for 1.8.
// Allocation, reference counts and free belong exclusively to memory.cpp.
std::map<void *, Collection *> registry;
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
Collection &get(void *handle) {
  auto it = registry.find(handle);
  if (it == registry.end()) fail("invalid collection handle");
  return *it->second;
}
Value value(int64_t tag, int64_t number, const void *text) {
  if (tag == 2) {
    if (!text) fail("null text value");
    return std::string(thesis_text_data(text));
  }
  if (tag == 1 && number != 0 && number != 1) fail("invalid Bool value");
  return number;
}
size_t size(const Collection &c) {
  if (c.values) return c.values->entries.size();
  return std::visit([](const auto &data) { return data.size(); }, c.data);
}
template<class Sequence> bool readSequence(Sequence &xs, int64_t op, int64_t index, Value &out) {
  if (xs.empty()) return false;
  if (op == 0) {
    if (index < 0 || static_cast<uint64_t>(index) >= xs.size()) return false;
    out = *std::next(xs.begin(), index);
  } else if (op == 1) { out = xs.back(); xs.pop_back(); }
  else { out = xs.front(); xs.erase(xs.begin()); }
  return true;
}
bool read(Collection &c, int64_t op, int64_t a, const void *at, Value &out) {
  if (op < 0 || op > 2) fail("invalid read operation");
  if (c.kind == 0 && op == 0) {
    auto &xs = std::get<Map>(c.data);
    auto it = xs.find(value(c.keyType, a, at));
    if (it == xs.end()) return false;
    out = it->second;
    return true;
  }
  if ((c.kind == 1 || c.kind == 6) && op == 0) {
    auto &xs = std::get<Set>(c.data);
    if (a < 0 || static_cast<uint64_t>(a) >= xs.size()) return false;
    out = *std::next(xs.begin(), a);
    return true;
  }
  if (c.kind == 2 && op != 2) return readSequence(std::get<std::vector<Value>>(c.data), op, a, out);
  if (c.kind == 3 && op != 1) return readSequence(std::get<std::deque<Value>>(c.data), op, a, out);
  if (c.kind == 4) return readSequence(std::get<std::deque<Value>>(c.data), op, a, out);
  if (c.kind == 5) return readSequence(std::get<std::list<Value>>(c.data), op, a, out);
  fail("unsupported read operation");
}
void visitCollection(const void *payload, ThesisVisitFn visitor, void *context) {
  const auto &collection = *static_cast<const Collection *>(payload);
  if (!collection.values) return;
  for (const auto &entry : collection.values->entries) {
    entry.key.visit(visitor, context);
    entry.value.visit(visitor, context);
  }
}
void dropCollection(void *payload) {
  auto *collection = static_cast<Collection *>(payload);
  registry.erase(payload);
  // The core already visited all RC edges. Disarm boxes before native destructors.
  if (collection->values) for (auto &entry : collection->values->entries) {
    entry.key.freeBytesOnly();
    entry.value.freeBytesOnly();
  }
  collection->~Collection();
}
static_assert(alignof(Collection) <= 8, "Collection payload alignment exceeds the ABI");
}

extern const ThesisHeapTypeInfo thesis_collection_heap_type{
    sizeof(Collection), nullptr, visitCollection, dropCollection};

extern "C" void *thesis_collection_new(int64_t kind, int64_t keyType, int64_t valueType) noexcept {
  return boundary([&]() -> void * {
    if (kind < 0 || kind > 7) fail("invalid collection kind");
    checkTag(keyType); checkTag(valueType);
    auto *c = new (thesis_alloc(THESIS_HEAP_COLLECTION, sizeof(Collection))) Collection();
    c->kind = kind; c->keyType = keyType; c->valueType = valueType;
    if (kind == 0) c->data = Map{};
    else if (kind == 1 || kind == 6) c->data = Set{};
    else if (kind == 2) c->data = std::vector<Value>{};
    else if (kind == 3 || kind == 4) c->data = std::deque<Value>{};
    else if (kind == 5) c->data = std::list<Value>{};
    else c->data = Graph{};
    auto *handle = c;
    registry.emplace(handle, c);
    return handle;
  });
}
// Composite Map/Set values use type-directed ownership instead of scalar tags.
// These handles share the existing retain/release/size/live contract. Linear
// lookup deliberately needs only equality, never invented ordering for records.
extern "C" void *thesis_value_collection_new(int64_t kind, const ThesisValueType *key,
                                             const ThesisValueType *val) noexcept {
  return boundary([&]() -> void * {
    if ((kind != 0 && kind != 1) || !key || key->size < 0 || !key->equal ||
        (kind == 0 && (!val || val->size < 0))) fail("invalid value collection type");
    auto *c = new (thesis_alloc(THESIS_HEAP_COLLECTION, sizeof(Collection))) Collection();
    c->kind = kind;
    c->keyType = c->valueType = -1;
    c->values = std::make_unique<ValueCollection>();
    c->values->keyType = key;
    c->values->valueType = kind == 0 ? val : nullptr;
    auto *handle = c;
    registry.emplace(handle, c);
    return handle;
  });
}
extern "C" void thesis_value_collection_write(void *handle, int64_t op,
                                               const void *key, const void *val) noexcept {
  boundary([&] {
    auto &c = get(handle);
    if (!c.values || !key || (op != 0 && op != 2)) fail("invalid value collection write");
    auto &xs = *c.values;
    const size_t found = xs.find(key);
    if (op == 2) {
      if (found != xs.entries.size()) xs.entries.erase(xs.entries.begin() + found);
      return;
    }
    // Acquire all new references before releasing an existing entry: a source
    // value can alias a borrowed result from this very collection.
    ValueEntry entry;
    entry.key = OwnedValue(xs.keyType, key);
    if (c.kind == 0) {
      if (!val) fail("null map value");
      entry.value = OwnedValue(xs.valueType, val);
    }
    if (found == xs.entries.size()) xs.entries.push_back(std::move(entry));
    else if (c.kind == 0) xs.entries[found] = std::move(entry);
  });
}
extern "C" int64_t thesis_value_collection_read(void *handle, const void *key,
                                                void *out) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = get(handle);
    if (!c.values || c.kind != 0 || !key || !out) fail("invalid value collection read");
    auto &xs = *c.values;
    const size_t found = xs.find(key);
    if (found == xs.entries.size()) return 0;
    std::memcpy(out, xs.entries[found].value.bytes, static_cast<size_t>(xs.valueType->size));
    return 1;
  });
}
extern "C" int64_t thesis_value_collection_contains(void *handle, const void *key) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = get(handle);
    if (!c.values || !key) fail("invalid value collection query");
    return c.values->find(key) != c.values->entries.size();
  });
}
extern "C" void thesis_value_collection_at(void *handle, int64_t index,
                                            void *outKey, void *outValue) noexcept {
  boundary([&] {
    auto &c = get(handle);
    if (!c.values || index < 0 || static_cast<uint64_t>(index) >= c.values->entries.size())
      fail("value collection index out of bounds");
    const auto &entry = c.values->entries[static_cast<size_t>(index)];
    if (outKey) std::memcpy(outKey, entry.key.bytes, static_cast<size_t>(c.values->keyType->size));
    if (outValue) {
      if (c.kind != 0) fail("Set has no mapped value");
      std::memcpy(outValue, entry.value.bytes, static_cast<size_t>(c.values->valueType->size));
    }
  });
}
extern "C" int64_t thesis_collection_equal(void *left, void *right) noexcept {
  return boundary([&]() -> int64_t {
    const auto &a = get(left);
    const auto &b = get(right);
    if ((a.kind != 0 && a.kind != 1) || (b.kind != 0 && b.kind != 1))
      fail("collection type does not support equality");
    if (a.kind != b.kind || a.keyType != b.keyType || a.valueType != b.valueType) return 0;
    if (static_cast<bool>(a.values) != static_cast<bool>(b.values)) return 0;
    if (!a.values) return a.data == b.data;
    const auto &av = *a.values;
    const auto &bv = *b.values;
    if (av.keyType != bv.keyType || av.valueType != bv.valueType ||
        av.entries.size() != bv.entries.size()) return 0;
    if (a.kind == 0 && !av.valueType->equal) fail("map value does not support equality");
    for (const auto &entry : av.entries) {
      const size_t index = bv.find(entry.key.bytes);
      if (index == bv.entries.size()) return 0;
      if (a.kind == 0 && !av.valueType->equal(entry.value.bytes, bv.entries[index].value.bytes))
        return 0;
    }
    return 1;
  });
}

// Compatibility entrypoints retain their membership diagnostics but never own counts.
extern "C" void *thesis_collection_retain(void *handle) noexcept {
  if (!handle) return nullptr;
  get(handle);
  return thesis_retain(handle);
}
extern "C" void thesis_collection_release(void *handle) noexcept {
  if (!handle) return;
  get(handle);
  thesis_release(handle);
}
// 活着的句柄数。存在的唯一理由是**测试**:引用计数漏掉一对 retain/release
// 在功能上完全看不出来,只表现为内存只涨不停。有这个计数就能力断言
// 「跑完这段循环,registry 回到 0」。生产路径不读它。
extern "C" int64_t thesis_collection_live() noexcept {
  return static_cast<int64_t>(registry.size());
}
extern "C" int64_t thesis_collection_size(void *handle) noexcept {
  return boundary([&]() { return static_cast<int64_t>(size(get(handle))); });
}
extern "C" void thesis_collection_write(void *handle, int64_t op, int64_t a, const void *at, int64_t b, const void *bt) noexcept {
  boundary([&]() {
    auto &c = get(handle);
    if (op < 0 || op > 4) fail("invalid write operation");
    // Sequence values use a/at, exactly like Set and Tree elements.
    Value key = value(c.kind == 0 || c.kind == 7 ? c.keyType : c.valueType, a, at);
    if (c.kind == 0) {
      auto &xs = std::get<Map>(c.data);
      if (op == 0) xs.insert_or_assign(key, value(c.valueType, b, bt));
      else if (op == 2) xs.erase(key);
      else fail("unsupported map operation");
    } else if (c.kind == 1 || c.kind == 6) {
      auto &xs = std::get<Set>(c.data);
      if (op == 0) xs.insert(key);
      else if (op == 2) xs.erase(key);
      else fail("unsupported set/tree operation");
    } else if (c.kind == 7) {
      auto &xs = std::get<Graph>(c.data);
      if (op == 0) xs.emplace(key, Set{});
      else if (op == 2) { xs.erase(key); for (auto &vertex : xs) vertex.second.erase(key); }
      else if (op == 3 || op == 4) {
        Value to = value(c.keyType, b, bt);
        auto from = xs.find(key);
        if (from != xs.end()) {
          if (op == 3 && xs.count(to)) from->second.insert(to);
          if (op == 4) from->second.erase(to);
        }
      } else fail("unsupported graph operation");
    } else if (c.kind == 2 && op == 0) std::get<std::vector<Value>>(c.data).push_back(key);
    else if ((c.kind == 3 || c.kind == 4) && op == 0) std::get<std::deque<Value>>(c.data).push_back(key);
    else if (c.kind == 4 && op == 1) std::get<std::deque<Value>>(c.data).push_front(key);
    else if (c.kind == 5 && op == 0) std::get<std::list<Value>>(c.data).push_back(key);
    else if (c.kind == 5 && op == 1) std::get<std::list<Value>>(c.data).push_front(key);
    else fail("unsupported sequence operation");
  });
}
extern "C" int64_t thesis_collection_read_int(void *handle, int64_t op, int64_t a, const void *at, int64_t fallback) noexcept {
  return boundary([&]() {
    auto &c = get(handle);
    if (c.valueType == 2) fail("expected numeric collection");
    Value out;
    return read(c, op, a, at, out) ? std::get<int64_t>(out) : fallback;
  });
}
extern "C" void *thesis_collection_read_text(void *handle, int64_t op, int64_t a, const void *at, const void *fallback) noexcept {
  return boundary([&]() -> void * {
    auto &c = get(handle);
    if (c.valueType != 2 || !fallback) fail("expected text collection and fallback");
    Value out;
    // Always a fresh reference, even on a miss: callers may own and release it.
    const std::string text = read(c, op, a, at, out) ?
        std::get<std::string>(out) : std::string(thesis_text_data(fallback));
    return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
  });
}
extern "C" int64_t thesis_collection_query(void *handle, int64_t op, int64_t a, const void *at, int64_t b, const void *bt) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = get(handle);
    Value key = value(c.kind == 0 || c.kind == 7 ? c.keyType : c.valueType, a, at);
    if (op == 0) {
      if (c.kind == 0) return std::get<Map>(c.data).count(key);
      if (c.kind == 1 || c.kind == 6) return std::get<Set>(c.data).count(key);
      if (c.kind == 7) return std::get<Graph>(c.data).count(key);
      if (c.kind == 2) { auto &xs = std::get<std::vector<Value>>(c.data); return std::find(xs.begin(), xs.end(), key) != xs.end(); }
      if (c.kind == 3 || c.kind == 4) { auto &xs = std::get<std::deque<Value>>(c.data); return std::find(xs.begin(), xs.end(), key) != xs.end(); }
      auto &xs = std::get<std::list<Value>>(c.data); return std::find(xs.begin(), xs.end(), key) != xs.end();
    }
    if (c.kind != 7 || (op != 1 && op != 2)) fail("unsupported query operation");
    auto &xs = std::get<Graph>(c.data);
    auto from = xs.find(key);
    if (from == xs.end()) return 0;
    if (op == 2) return static_cast<int64_t>(from->second.size());
    return from->second.count(value(c.keyType, b, bt));
  });
}

extern "C" void thesis_format_text(void *sink, const void *text) noexcept {
  if (!text) fail("null text formatting value");
  thesis_format_quoted_bytes(sink, thesis_text_data(text), thesis_text_byte_length(text));
}
extern "C" void thesis_format_collection(void *sink, void *handle) noexcept {
  boundary([&] {
    const auto &c = get(handle);
    if (c.kind != 0 && c.kind != 1) fail("collection has no structural display");
    thesis_format_raw(sink, c.kind == 0 ? "Map{" : "Set{");
    bool first = true;
    auto separator = [&] {
      if (!first) thesis_format_raw(sink, ", ");
      first = false;
    };
    auto scalar = [&](const Value &item, int64_t tag) {
      if (tag == 2) {
        const auto &text = std::get<std::string>(item);
        thesis_format_quoted_bytes(sink, text.data(), static_cast<int64_t>(text.size()));
      } else if (tag == 1) thesis_format_raw(sink, std::get<int64_t>(item) ? "true" : "false");
      else thesis_format_int(sink, std::get<int64_t>(item));
    };
    if (c.values) {
      const auto &values = *c.values;
      if (!values.keyType->print || (c.kind == 0 && !values.valueType->print))
        fail("collection field has no structural display");
      for (const auto &entry : values.entries) {
        separator();
        values.keyType->print(entry.key.bytes, sink);
        if (c.kind == 0) {
          thesis_format_raw(sink, ": ");
          values.valueType->print(entry.value.bytes, sink);
        }
      }
    } else if (c.kind == 0) {
      for (const auto &entry : std::get<Map>(c.data)) {
        separator();
        scalar(entry.first, c.keyType);
        thesis_format_raw(sink, ": ");
        scalar(entry.second, c.valueType);
      }
    } else {
      for (const auto &entry : std::get<Set>(c.data)) {
        separator();
        scalar(entry, c.valueType);
      }
    }
    thesis_format_raw(sink, "}");
  });
}
