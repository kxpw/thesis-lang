#include "collections.h"
#include "trap.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <variant>
#include <vector>

#include "memory.h"
#include "test_report.h"

namespace {
[[noreturn]] void fail(const char *message) {
  (void)message;
  thesis_trap("运行时内部错误", nullptr, 0, nullptr);
}
template<class F> auto boundary(F f) noexcept -> decltype(f()) {
  try { return f(); }
  catch (const std::exception &e) { fail(e.what()); }
  catch (...) { fail("unknown runtime failure"); }
}

// Each box owns a copy, never an address into the caller's stack. The descriptor
// visits only the active fields, so padding and inactive enum lanes are opaque.
struct OwnedValue {
  const ThesisValueType *type = nullptr;
  void *bytes = nullptr;
  OwnedValue() = default;
  OwnedValue(const ThesisValueType *t, const void *source) : type(t) {
    if (!t || t->size < 0 || !source) thesis_trap("运行时内部错误", nullptr, 0, nullptr);
    bytes = std::malloc(t->size == 0 ? 1 : static_cast<size_t>(t->size));
    if (!bytes) thesis_trap("内存耗尽", nullptr, 0, nullptr);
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
    std::free(bytes);
    bytes = nullptr;
  }
  void freeBytesOnly() noexcept {
    std::free(bytes);
    bytes = nullptr;
  }
  void visit(ThesisVisitFn visitor, void *context) const {
    if (bytes && type->visit) type->visit(bytes, visitor, context);
  }
};

struct ValueCollection {
  const ThesisValueType *keyType;
  const ThesisValueType *valueType;  // null for Set
  std::vector<OwnedValue> keys;
  std::vector<OwnedValue> values;  // empty for Set
  size_t find(const void *key) const {
    for (size_t i = 0; i < keys.size(); ++i)
      if (keyType->equal(keys[i].bytes, key)) return i;
    return keys.size();
  }
  ValueCollection(const ThesisValueType *k, const ThesisValueType *v) : keyType(k), valueType(v) {}
};

struct Collection {
  int64_t kind;  // 0 = Map, 1 = Set
  std::unique_ptr<ValueCollection> values;
};

// Semantic COW counters live in TLS; they are test instrumentation, never a
// production registry of live objects.
struct CopyStats {
  int64_t copies = 0;
  int64_t bytes = 0;
};
thread_local CopyStats copyStats;

void countCopy() noexcept {
  ++copyStats.copies;
  copyStats.bytes += static_cast<int64_t>(sizeof(Collection));
}

Collection &collection(void *handle) {
  if (!handle) fail("null collection");
  return *static_cast<Collection *>(handle);
}

int64_t kindOf(const Collection &c) { return c.kind; }

void visitCollection(const void *payload, ThesisVisitFn visitor, void *context) {
  const auto &c = *static_cast<const Collection *>(payload);
  if (!c.values) return;
  for (const auto &key : c.values->keys) key.visit(visitor, context);
  for (const auto &value : c.values->values) value.visit(visitor, context);
}

void dropCollection(void *payload) {
  auto *c = static_cast<Collection *>(payload);
  // The core already visited RC edges. Disarm boxes before native destructors.
  if (c->values) {
    for (auto &key : c->values->keys) key.freeBytesOnly();
    for (auto &value : c->values->values) value.freeBytesOnly();
  }
  c->~Collection();
}

void releaseCollectionValue(void *payload, void *) { thesis_release(payload); }

}  // namespace

extern const ThesisHeapTypeInfo thesis_collection_heap_type{
    sizeof(Collection), nullptr, visitCollection, dropCollection};

/* ---------- Typed Map/Set ---------- */

extern "C" void *thesis_collection_new_typed(const ThesisCollectionDesc *desc) noexcept {
  return boundary([&]() -> void * {
    if (!desc) fail("null collection descriptor");
    if ((desc->kind != 0 && desc->kind != 1) || !desc->key || desc->key->size < 0 ||
        !desc->key->equal || (desc->kind == 0 && (!desc->value || desc->value->size < 0)))
      fail("invalid typed collection descriptor");
    auto *c = new (thesis_alloc(THESIS_HEAP_COLLECTION, sizeof(Collection))) Collection();
    c->kind = desc->kind;
    c->values = std::make_unique<ValueCollection>(desc->key, desc->kind == 0 ? desc->value : nullptr);
    return static_cast<void *>(c);
  });
}

// Consumes exactly one owning reference. A unique collection is updated in
// place; a shared one is copied once (semantic COW) before the consumed and the
// remaining references separate. Key/value are borrowed and acquired first.
extern "C" void *thesis_collection_update_take(void *owned, int64_t op, const void *key,
                                               const void *value) noexcept {
  return boundary([&]() -> void * {
    if (!owned) fail("null collection update");
    if (op != 0 && op != 2) fail("invalid collection update");
    const bool shared = !thesis_is_unique(owned);
    Collection *source = static_cast<Collection *>(owned);
    const bool map = source->kind == 0;
    if (!key) fail("null collection key");
    if (op == 0 && map && !value) fail("null collection value");
    Collection *target = source;
    if (shared) {
      // Shallow copy: the caller keeps its own reference, so the new payload must
      // own exactly one reference to every key and value it shares.
      auto *copy = new (thesis_alloc(THESIS_HEAP_COLLECTION, sizeof(Collection))) Collection();
      copy->kind = source->kind;
      copy->values = std::make_unique<ValueCollection>(source->values->keyType, source->values->valueType);
      copy->values->keys.reserve(source->values->keys.size());
      copy->values->values.reserve(source->values->values.size());
      for (auto &k : source->values->keys) copy->values->keys.emplace_back(k.type, k.bytes);
      for (auto &v : source->values->values) copy->values->values.emplace_back(v.type, v.bytes);
      countCopy();
      thesis_release(owned);
      target = copy;
      owned = static_cast<void *>(copy);
    }
    auto &targetValues = *target->values;
    const size_t slot = targetValues.find(key);
    if (op == 2) {
      if (slot != targetValues.keys.size()) {
        targetValues.keys.erase(targetValues.keys.begin() + slot);
        if (map) targetValues.values.erase(targetValues.values.begin() + slot);
      }
      return owned;
    }
    if (map) {
      OwnedValue newKey(targetValues.keyType, key);
      OwnedValue newValue(targetValues.valueType, value);
      if (slot != targetValues.keys.size()) {
        targetValues.values[slot] = std::move(newValue);
      } else {
        targetValues.keys.push_back(std::move(newKey));
        targetValues.values.push_back(std::move(newValue));
      }
    } else if (slot == targetValues.keys.size()) {
      targetValues.keys.emplace_back(targetValues.keyType, key);
    }
    return owned;
  });
}

extern "C" int64_t thesis_collection_has(void *handle, const void *key) noexcept {
  return boundary([&]() -> int64_t {
    const auto &c = collection(handle);
    if (!key) fail("null collection key");
    return c.values->find(key) != c.values->keys.size();
  });
}

// Borrowed memcpy on a hit: the caller keeps its own references out of this.
extern "C" int64_t thesis_collection_read_copy(void *handle, const void *key,
                                                void *out) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = collection(handle);
    if (c.kind != 0 || !key || !out) fail("invalid typed collection read");
    auto &xs = *c.values;
    const size_t found = xs.find(key);
    if (found == xs.keys.size()) return 0;
    std::memcpy(out, xs.values[found].bytes, static_cast<size_t>(xs.valueType->size));
    return 1;
  });
}

// Owned insertion-order copy: each non-null out is a full independent value
// the caller owns and must drop.
extern "C" void thesis_collection_at_copy(void *handle, int64_t index,
                                           void *outKey, void *outValue) noexcept {
  boundary([&] {
    const auto &c = collection(handle);
    auto &xs = *c.values;
    if (index < 0 || static_cast<uint64_t>(index) >= xs.keys.size())
      fail("collection index out of bounds");
    const size_t at = static_cast<size_t>(index);
    // Each output is an owned semantic value: copy the bytes and acquire the
    // child references the caller now owns (for binders and iter snapshots).
    if (outKey) {
      std::memcpy(outKey, xs.keys[at].bytes, static_cast<size_t>(xs.keyType->size));
      if (xs.keyType->retain) xs.keyType->retain(outKey);
    }
    if (outValue) {
      if (c.kind != 0) fail("Set has no mapped value");
      std::memcpy(outValue, xs.values[at].bytes, static_cast<size_t>(xs.valueType->size));
      if (xs.valueType->retain) xs.valueType->retain(outValue);
    }
  });
}

extern "C" int64_t thesis_collection_size(void *handle) noexcept {
  return boundary([&]() {
    if (!handle) fail("null collection");
    return static_cast<int64_t>(collection(handle).values->keys.size());
  });
}

extern "C" int64_t thesis_collection_equal(void *left, void *right) noexcept {
  return boundary([&]() -> int64_t {
    const auto &a = collection(left);
    const auto &b = collection(right);
    if (a.kind != b.kind) return 0;
    auto &av = *a.values;
    auto &bv = *b.values;
    if (av.keyType != bv.keyType || av.valueType != bv.valueType ||
        av.keys.size() != bv.keys.size()) return 0;
    if (a.kind == 0 && !av.valueType->equal) fail("map value does not support equality");
    for (size_t i = 0; i < av.keys.size(); ++i) {
      const size_t found = bv.find(av.keys[i].bytes);
      if (found == bv.keys.size()) return 0;
      if (a.kind == 0 && !av.valueType->equal(av.values[i].bytes, bv.values[found].bytes)) return 0;
    }
    return 1;
  });
}

/* ---------- Structural display ---------- */

extern "C" void thesis_format_text(void *sink, const void *text) noexcept {
  boundary([&] {
    if (!text) fail("null text formatting value");
    thesis_format_quoted_bytes(sink, thesis_text_data(text), thesis_text_byte_length(text));
  });
}

// Insertion order, exactly the order used by for/iter.
extern "C" void thesis_format_collection(void *sink, void *handle) noexcept {
  boundary([&] {
    const auto &c = collection(handle);
    auto &xs = *c.values;
    thesis_format_raw(sink, c.kind == 0 ? "Map{" : "Set{");
    for (size_t i = 0; i < xs.keys.size(); ++i) {
      if (i) thesis_format_raw(sink, ", ");
      if (!xs.keyType->print) fail("collection key has no structural display");
      xs.keyType->print(xs.keys[i].bytes, sink);
      if (c.kind == 0) {
        thesis_format_raw(sink, ": ");
        if (!xs.valueType->print) fail("collection value has no structural display");
        xs.valueType->print(xs.values[i].bytes, sink);
      }
    }
    thesis_format_raw(sink, "}");
  });
}

/* ---------- Transitional typed API (native tests) ----------
 * These share the single insertion-ordered implementation above. Writes are
 * expressed as consume/return updates so every path exercises real COW. */


extern "C" void *thesis_value_collection_new(int64_t kind, const ThesisValueType *key,
                                             const ThesisValueType *value) noexcept {
  ThesisCollectionDesc desc{THESIS_HEAP_COLLECTION, key, kind == 0 ? value : nullptr, kind};
  return thesis_collection_new_typed(&desc);
}

extern "C" void *thesis_value_collection_write(void *handle, int64_t op,
                                                const void *key, const void *value) noexcept {
  return boundary([&]() -> void * {
    if (!handle) fail("null collection handle");
    // Transitional API with value semantics: the call consumes the caller's
    // reference and returns the single owning reference to the updated value
    // (the same payload when unique, a private copy when shared). Callers must
    // store the returned handle; the argument must not be used afterwards.
    return thesis_collection_update_take(handle, op, key, value);
  });
}

// Legacy callers that still call the old void signature adopt the copy the
// consume/return update produced. Kept so stale callers fail loudly rather than
// silently losing their write.
extern "C" void *thesis_value_collection_adopt() noexcept { return nullptr; }

extern "C" int64_t thesis_value_collection_read(void *handle, const void *key,
                                                void *out) noexcept {
  return thesis_collection_read_copy(handle, key, out);
}

// Legacy mutating read: the historic contract returned borrowed bytes to a test
// that owned them. Those callers release their own reference, so hand them
// exactly one acquired reference instead of the store's own.
extern "C" int64_t thesis_value_collection_read_owned(void *handle, const void *key,
                                                      void *out) noexcept {
  return boundary([&]() -> int64_t {
    const int64_t hit = thesis_collection_read_copy(handle, key, out);
    if (!hit) return 0;
    const auto &xs = *collection(handle).values;
    if (xs.valueType->retain) xs.valueType->retain(out);
    return 1;
  });
}
extern "C" int64_t thesis_value_collection_contains(void *handle, const void *key) noexcept {
  return thesis_collection_has(handle, key);
}
// Legacy borrowed-`at`: the caller inspects the bytes but does not own them, so
// immediately release the references at_copy acquired for the copy-out.
extern "C" void thesis_value_collection_at(void *handle, int64_t index,
                                            void *outKey, void *outValue) noexcept {
  thesis_collection_at_copy(handle, index, outKey, outValue);
  const auto &c = collection(handle);
  const auto &xs = *c.values;
  if (outKey && xs.keyType->release) xs.keyType->release(outKey);
  if (outValue && c.kind == 0 && xs.valueType->release) xs.valueType->release(outValue);
}

extern "C" void thesis_collection_reset_copy_stats() noexcept {
  copyStats = CopyStats{};
}
extern "C" int64_t thesis_collection_copy_count() noexcept { return copyStats.copies; }
extern "C" int64_t thesis_collection_copy_bytes() noexcept { return copyStats.bytes; }

/* ---------- List write-on-copy growth ---------- */

namespace {
void retainingVisit(void *child, void *) { thesis_retain(child); }
void releasingVisit(void *child, void *) { thesis_release(child); }

// Scalar element Lists legitimately have no child visitor: nothing inside them
// owns a managed reference. Missing heap info is a real error.
const ThesisHeapTypeInfo &listHeapType(uint32_t heap_type) {
  const auto *info = thesis_type_info(heap_type);
  if (!info) fail("missing dynamic List heap type");
  return *info;
}

// A count-one List view whose single element is a scratch copy of the borrowed
// item. The stack payload has no RC identity and is never released; only the
// child visitor walks it, so every element kind (Text, nested List, Box, Float,
// enum, Option/Result) is handled by the type's own glue. The scratch buffer is
// generously sized for inline aggregate elements.
struct ItemView {
  ThesisListPayload header;
  unsigned char element[256];
};
void visitItem(uint32_t heap_type, const void *item, int64_t size, ThesisVisitFn action) {
  const auto &info = listHeapType(heap_type);
  if (!info.visit) return;  // Scalar elements own no references.
  if (size <= 0 || size > static_cast<int64_t>(sizeof(ItemView::element))) fail("invalid List element size");
  ItemView view{{1, 1}, {}};
  std::memcpy(view.element, item, static_cast<size_t>(size));
  info.visit(&view.header, action, nullptr);
}
}

// Return a mutable buffer holding the same logical elements.
//   * unique and capacity available: the same buffer, no copy;
//   * unique but too small: geometric growth (not a semantic copy);
//   * shared: copy once (counted as a semantic copy) and drop the consumed
//     reference.
// Managed children of a *new* buffer each acquire one reference; the source
// buffer keeps its own references until its own release path drops them.
void *growList(void *owned, int64_t required, uint32_t heap_type, int64_t stride) {
  auto *source = static_cast<ThesisListPayload *>(owned);
  const int64_t count = source->count;
  const int64_t oldCapacity = source->capacity;
  const bool unique = thesis_is_unique(owned);
  if (unique && required <= oldCapacity) return owned;
  int64_t grown = oldCapacity > 0 ? oldCapacity : 1;
  while (grown < required) {
    if (grown > (std::numeric_limits<int64_t>::max() - 1) / 2) fail("List capacity overflow");
    grown *= 2;
  }
  auto *payload = static_cast<ThesisListPayload *>(
      thesis_alloc(heap_type, sizeof(ThesisListPayload) + static_cast<uint64_t>(grown) * static_cast<uint64_t>(stride)));
  payload->count = count;
  payload->capacity = grown;
  if (count > 0) {
    auto *from = reinterpret_cast<const char *>(source) + sizeof(ThesisListPayload);
    auto *to = reinterpret_cast<char *>(payload) + sizeof(ThesisListPayload);
    std::memcpy(to, from, static_cast<size_t>(count) * static_cast<size_t>(stride));
    const auto &info = listHeapType(heap_type);
    if (info.visit) info.visit(payload, retainingVisit, nullptr);
  }
  // Only a shared owner detaches in the semantic-COW sense. Growth, and the
  // first allocation of the permanent empty List, are not copies of a value
  // that any program-visible name already owns.
  const auto *header = reinterpret_cast<const ThesisHeader *>(
      static_cast<const char *>(owned) - sizeof(ThesisHeader));
  const bool permanent = header->refs == 0;
  if (!unique && !permanent) countCopy();
  thesis_release(owned);
  return payload;
}

// `item` is borrowed: ownership of the value lives in the caller's expression
// temporary and is transferred at call time. Acquiring here (through the List
// heap type's visitor) gives the destination buffer its own reference; the
// caller then drops its temporary as usual.
extern "C" void *thesis_list_append_take(void *owned, uint32_t heap_type,
                                          int64_t element_size, const void *item) noexcept {
  return boundary([&]() -> void * {
    if (!owned || element_size <= 0 || !item) fail("invalid List append");
    auto *source = static_cast<ThesisListPayload *>(owned);
    const int64_t required = source->count + 1;
    auto *result = static_cast<ThesisListPayload *>(growList(owned, required, heap_type, element_size));
    visitItem(heap_type, item, element_size, retainingVisit);
    auto *slot = reinterpret_cast<char *>(result) + sizeof(ThesisListPayload) +
                 static_cast<size_t>(result->count) * static_cast<size_t>(element_size);
    std::memcpy(slot, item, static_cast<size_t>(element_size));
    result->count = required;
    return result;
  });
}

extern "C" void *thesis_list_set_take(void *owned, int64_t index, uint32_t heap_type,
                                       int64_t element_size, const void *item) noexcept {
  return boundary([&]() -> void * {
    if (!owned || element_size <= 0 || !item) fail("invalid List set");
    auto *source = static_cast<ThesisListPayload *>(owned);
    if (index < 0 || index >= source->count) return owned;  // Out of range is a no-op.
    const int64_t count = source->count;
    auto *result = static_cast<ThesisListPayload *>(growList(owned, count, heap_type, element_size));
    auto *slot = reinterpret_cast<char *>(result) + sizeof(ThesisListPayload) +
                 static_cast<size_t>(index) * static_cast<size_t>(element_size);
    // Acquire the incoming child first (the item may alias the replaced one),
    // then drop the outgoing child through the same typed visitor.
    visitItem(heap_type, item, element_size, retainingVisit);
    visitItem(heap_type, slot, element_size, releasingVisit);
    std::memcpy(slot, item, static_cast<size_t>(element_size));
    return result;
  });
}
