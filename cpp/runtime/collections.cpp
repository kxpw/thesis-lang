#include "collections.h"
#include "trap.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <new>

#include "hash.h"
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

// One Map/Set is an insertion-ordered array of entries plus, once it is big
// enough to pay for itself, an open-addressing index over that array.
//
//   entry:  [u64 tag][key bytes][value bytes]      (each part padded to 8 bytes)
//   index:  u64 slots, 0 = empty, else (hash fragment << 32) | (entry position + 1)
//
// Keys and values are stored inline, so an update allocates nothing unless the
// array grows. Iteration order is entry order, which is insertion order: a
// replaced key keeps its entry, a removed key leaves a dead entry behind (tag 0)
// and a re-inserted key is appended. Dead entries are squeezed out by the writer
// once they outnumber the live ones, so every operation is amortised O(1).
// Readers never modify a collection: it may be shared between tasks.
constexpr uint64_t kLive = 0x8000000000000000ull;  // set in every live tag; 0 marks a dead entry
constexpr uint64_t kLinearLimit = 8;               // up to this many entries a scan beats an index
constexpr uint64_t kNone = std::numeric_limits<uint64_t>::max();
// Entry positions are stored in 32 bits (plus one, so 0 can mean "empty").
constexpr uint64_t kMaxEntries = 0xfffffffeull;
// A new collection carries room for its first few entries in its own
// allocation, so a small Map (a record-like object, a JSON object) costs one
// allocation instead of two. The room is capped so wide entries do not make
// every empty collection large.
constexpr uint64_t kInlineEntries = 4;
constexpr uint64_t kInlineBytes = 256;
using Collection = thesis_runtime::CollectionPayload;
uint32_t padded(int64_t size) {
  if (size < 0 || size > 0x3ffffff0) fail("collection element is too large");
  return static_cast<uint32_t>((size + 7) & ~int64_t{7});
}

uint64_t &tagAt(const Collection &c, uint64_t position) {
  return *reinterpret_cast<uint64_t *>(c.entries + position * c.stride);
}
char *keyAt(const Collection &c, uint64_t position) {
  return c.entries + position * c.stride + sizeof(uint64_t);
}
char *valueAt(const Collection &c, uint64_t position) {
  return c.entries + position * c.stride + c.valueOffset;
}

// Most keys and values are one machine word (Int, Text and every other managed
// pointer); copying that inline avoids a call for eight bytes.
void copyValue(void *to, const void *from, int64_t size) {
  if (size == 8) {
    uint64_t word;
    std::memcpy(&word, from, sizeof word);
    std::memcpy(to, &word, sizeof word);
  } else if (size > 0) {
    std::memmove(to, from, static_cast<size_t>(size));
  }
}

bool hashable(const Collection &c) {
  return c.keyKind != THESIS_KEY_GENERIC || c.keyType->hash != nullptr;
}

// The two key kinds nearly every Map uses are hashed and compared right here.
// They compute exactly what the descriptor's callbacks would (the descriptor
// stays authoritative for every other kind), minus two indirect calls per
// operation.
uint64_t tagOf(const Collection &c, const void *key) {
  using namespace thesis_runtime::hash;
  switch (c.keyKind) {
    case THESIS_KEY_WORD:
      return word(load64(static_cast<const unsigned char *>(key))) | kLive;
    case THESIS_KEY_TEXT: {
      // What thesis_text_hash computes, without leaving this translation unit.
      const void *text = *static_cast<void *const *>(key);
      return bytes(thesis_text_start(text), static_cast<size_t>(*static_cast<const int64_t *>(text))) | kLive;
    }
    default:
      // The descriptor's hash only has to agree with its equality. Mixing it
      // here means `return the field` is a good enough hash for a compiler to emit.
      return c.keyType->hash ? word(c.keyType->hash(key)) | kLive : kLive;
  }
}

bool sameKey(const Collection &c, const char *stored, const void *key) {
  using namespace thesis_runtime::hash;
  switch (c.keyKind) {
    case THESIS_KEY_WORD:
      return load64(reinterpret_cast<const unsigned char *>(stored)) ==
             load64(static_cast<const unsigned char *>(key));
    case THESIS_KEY_TEXT: {
      // thesis_text_equal: same length and same bytes. Looking a key up with
      // the very object that was inserted is common, and needs neither.
      const void *a = *reinterpret_cast<void *const *>(stored);
      const void *b = *static_cast<void *const *>(key);
      if (a == b) return true;
      const int64_t length = *static_cast<const int64_t *>(a);
      return length == *static_cast<const int64_t *>(b) &&
             std::memcmp(thesis_text_start(a), thesis_text_start(b), static_cast<size_t>(length)) == 0;
    }
    default:
      return c.keyType->equal(stored, key) != 0;
  }
}

uint64_t indexSlot(uint64_t tag, uint64_t position) {
  return (tag & 0xffffffff00000000ull) | (position + 1);
}

void placeInIndex(Collection &c, uint64_t tag, uint64_t position) {
  uint64_t at = tag & c.indexMask;
  while (c.index[at] != 0) at = (at + 1) & c.indexMask;
  c.index[at] = indexSlot(tag, position);
}

void dropIndex(Collection &c) {
  std::free(c.index);
  c.index = nullptr;
  c.indexMask = 0;
}

// Size the index for the entries written so far (at most a quarter full, so it
// absorbs a doubling before it has to be rebuilt) and fill it from the stored
// tags. No key is hashed or compared again.
void rebuildIndex(Collection &c) {
  dropIndex(c);
  if (!hashable(c) || c.used <= kLinearLimit) return;
  uint64_t slots = 32;
  while (slots < c.used * 4) slots *= 2;
  c.index = static_cast<uint64_t *>(std::calloc(static_cast<size_t>(slots), sizeof(uint64_t)));
  if (!c.index) thesis_trap("内存耗尽", nullptr, 0, nullptr);
  c.indexMask = slots - 1;
  for (uint64_t position = 0; position < c.used; ++position) {
    const uint64_t tag = tagAt(c, position);
    if (tag != 0) placeInIndex(c, tag, position);
  }
}

// Squeeze out dead entries, keeping the live ones in order.
void compact(Collection &c) {
  if (c.used == c.count) return;
  uint64_t to = 0;
  for (uint64_t from = 0; from < c.used; ++from) {
    if (tagAt(c, from) == 0) continue;
    if (to != from)
      std::memcpy(c.entries + to * c.stride, c.entries + from * c.stride, c.stride);
    ++to;
  }
  c.used = to;
  rebuildIndex(c);
}

// Return whether compaction invalidated a previously probed index slot.
bool reserveEntry(Collection &c) {
  if (c.used < c.capacity) return false;
  // A quarter of the array being dead is room enough: reuse it instead of growing.
  if ((c.used - c.count) * 4 >= c.used && c.used != 0) {
    compact(c);
    return true;
  }
  if (c.capacity >= kMaxEntries) fail("collection is too large");
  uint64_t grown = c.capacity == 0 ? 4 : c.capacity * 2;
  if (grown > kMaxEntries) grown = kMaxEntries;
  if (grown > std::numeric_limits<size_t>::max() / c.stride) fail("collection is too large");
  const size_t bytes = static_cast<size_t>(grown) * c.stride;
  char *entries;
  if (c.usesInline()) {
    // The inline room is part of the collection's own allocation: move out of it.
    entries = static_cast<char *>(std::malloc(bytes));
    if (entries) std::memcpy(entries, c.entries, static_cast<size_t>(c.used) * c.stride);
  } else {
    entries = static_cast<char *>(std::realloc(c.entries, bytes));
  }
  if (!entries) thesis_trap("内存耗尽", nullptr, 0, nullptr);
  c.entries = entries;
  c.capacity = grown;
  return false;
}

// Insertions remember the terminating empty index slot on a miss. Lookups
// and removals use the same probe without the extra output.
template<bool reportEmpty = false>
uint64_t find(const Collection &c, const void *key, uint64_t tag,
              uint64_t *emptySlot = nullptr) {
  if (!c.index) {
    for (uint64_t position = 0; position < c.used; ++position)
      if (tagAt(c, position) == tag && sameKey(c, keyAt(c, position), key)) return position;
    return kNone;
  }
  const uint64_t fragment = tag & 0xffffffff00000000ull;
  for (uint64_t at = tag & c.indexMask;; at = (at + 1) & c.indexMask) {
    const uint64_t slot = c.index[at];
    if (slot == 0) {
      if constexpr (reportEmpty) *emptySlot = at;
      return kNone;
    }
    if ((slot & 0xffffffff00000000ull) != fragment) continue;
    const uint64_t position = (slot & 0xffffffffull) - 1;
    // A dead entry has tag 0, so it never matches and the probe walks past it.
    if (tagAt(c, position) == tag && sameKey(c, keyAt(c, position), key)) return position;
  }
}

// Key/value are borrowed; the new entry acquires its own references.
void initEntry(Collection &c, uint64_t position, uint64_t tag, const void *key, const void *value) {
  tagAt(c, position) = tag;
  copyValue(keyAt(c, position), key, c.keyType->size);
  if (c.keyType->retain) c.keyType->retain(keyAt(c, position));
  if (c.valueType) {
    copyValue(valueAt(c, position), value, c.valueType->size);
    if (c.valueType->retain) c.valueType->retain(valueAt(c, position));
  }
}

void append(Collection &c, uint64_t tag, const void *key, const void *value, uint64_t emptySlot) {
  if (reserveEntry(c)) emptySlot = kNone;
  const uint64_t position = c.used;
  initEntry(c, position, tag, key, value);
  ++c.used;
  ++c.count;
  if (c.index) {
    if (c.used * 2 > c.indexMask + 1) rebuildIndex(c);
    else if (emptySlot != kNone) c.index[emptySlot] = indexSlot(tag, position);
    else placeInIndex(c, tag, position);
  } else if (c.used > kLinearLimit && hashable(c)) {
    rebuildIndex(c);
  }
}

void removeAt(Collection &c, uint64_t position) {
  if (c.keyType->release) c.keyType->release(keyAt(c, position));
  if (c.valueType && c.valueType->release) c.valueType->release(valueAt(c, position));
  tagAt(c, position) = 0;
  --c.count;
  const uint64_t dead = c.used - c.count;
  if (c.count == 0) {
    c.used = 0;
    dropIndex(c);
  } else if (dead >= 8 && dead > c.count) {
    compact(c);
  }
}

Collection *create(int64_t kind, const ThesisValueType *key, const ThesisValueType *value,
                   int64_t keyKind, bool seeded = false) {
  const uint32_t keyBytes = padded(key->size);
  const uint32_t valueBytes = value ? padded(value->size) : 0;
  const uint32_t stride = static_cast<uint32_t>(sizeof(uint64_t)) + keyBytes + valueBytes;
  uint64_t room = kInlineBytes / stride;
  if (room > kInlineEntries) room = kInlineEntries;
  if (seeded && room == 0) room = 1;
  const uint32_t inlineBytes = static_cast<uint32_t>(room * stride);
  auto *c = new (thesis_alloc(THESIS_HEAP_COLLECTION, sizeof(Collection) + inlineBytes)) Collection();
  c->kind = kind;
  c->keyType = key;
  c->valueType = value;
  c->keyBytes = keyBytes;
  c->valueBytes = valueBytes;
  c->valueOffset = static_cast<uint32_t>(sizeof(uint64_t)) + keyBytes;
  c->stride = stride;
  c->keyKind = static_cast<uint32_t>(keyKind);
  c->inlineBytes = inlineBytes;
  c->entries = c->inlineEntries();
  c->capacity = room;
  return c;
}

Collection *createSingleton(int64_t kind, const ThesisValueType *keyType,
                            const ThesisValueType *valueType, int64_t keyKind,
                            const void *key, const void *value) {
  auto *c = create(kind, keyType, valueType, keyKind, true);
  initEntry(*c, 0, tagOf(*c, key), key, value);
  c->used = c->count = 1;
  return c;
}

// A private copy for a writer that shares its source. The copy owns one
// reference to every key and value; the source keeps its own.
Collection *clone(const Collection &source) {
  Collection *copy = create(source.kind, source.keyType, source.valueType, source.keyKind);
  if (source.count == 0) return copy;
  if (source.count >= copy->capacity) {
    // Past the inline room. Leave space for the write that triggered the copy
    // and a few more.
    const uint64_t capacity = source.count + source.count / 2 + 4;
    if (capacity > kMaxEntries || capacity > std::numeric_limits<size_t>::max() / copy->stride)
      fail("collection is too large");
    copy->entries = static_cast<char *>(std::malloc(static_cast<size_t>(capacity) * copy->stride));
    if (!copy->entries) thesis_trap("内存耗尽", nullptr, 0, nullptr);
    copy->capacity = capacity;
  }
  const bool dense = source.used == source.count;
  if (dense) {
    std::memcpy(copy->entries, source.entries, static_cast<size_t>(source.used) * source.stride);
  } else {
    uint64_t to = 0;
    for (uint64_t from = 0; from < source.used; ++from) {
      if (tagAt(source, from) == 0) continue;
      std::memcpy(copy->entries + to * copy->stride, source.entries + from * source.stride, source.stride);
      ++to;
    }
  }
  copy->used = copy->count = source.count;
  const bool keys = copy->keyType->retain != nullptr;
  const bool values = copy->valueType && copy->valueType->retain;
  if (keys || values) {
    for (uint64_t position = 0; position < copy->used; ++position) {
      if (keys) copy->keyType->retain(keyAt(*copy, position));
      if (values) copy->valueType->retain(valueAt(*copy, position));
    }
  }
  if (dense && source.index) {
    // Same entry positions, so the source's index is already the right one.
    const size_t bytes = static_cast<size_t>(source.indexMask + 1) * sizeof(uint64_t);
    copy->index = static_cast<uint64_t *>(std::malloc(bytes));
    if (!copy->index) thesis_trap("内存耗尽", nullptr, 0, nullptr);
    std::memcpy(copy->index, source.index, bytes);
    copy->indexMask = source.indexMask;
  } else {
    rebuildIndex(*copy);
  }
  return copy;
}

// Semantic COW counters live in TLS; they are test instrumentation, never a
// production registry of live objects.
struct CopyStats {
  int64_t copies = 0;
  int64_t bytes = 0;
};
thread_local CopyStats copyStats;

void countCopy() noexcept {
  ++copyStats.copies;
  copyStats.bytes += static_cast<int64_t>(sizeof(Collection));  // the struct; entry storage is not counted
}

Collection &collection(void *handle) {
  if (!handle) fail("null collection");
  return *static_cast<Collection *>(handle);
}

// Owned copy of one entry: each non-null output is a complete value holding
// its own references.
void copyOut(const Collection &c, uint64_t position, void *outKey, void *outValue) {
  if (outKey) {
    copyValue(outKey, keyAt(c, position), c.keyType->size);
    if (c.keyType->retain) c.keyType->retain(outKey);
  }
  if (outValue) {
    if (c.kind != 0) fail("Set has no mapped value");
    copyValue(outValue, valueAt(c, position), c.valueType->size);
    if (c.valueType->retain) c.valueType->retain(outValue);
  }
}

void visitCollection(const void *payload, ThesisVisitFn visitor, void *context) {
  const auto &c = *static_cast<const Collection *>(payload);
  const bool keys = c.keyType && c.keyType->visit;
  const bool values = c.valueType && c.valueType->visit;
  if (!keys && !values) return;
  // A Text key is one managed pointer: report it directly, as its descriptor's
  // visit would. Releasing a Map<Text, _> is one such report per entry.
  const bool textKeys = c.keyKind == THESIS_KEY_TEXT;
  for (uint64_t position = 0; position < c.used; ++position) {
    if (tagAt(c, position) == 0) continue;
    if (textKeys) visitor(*reinterpret_cast<void *const *>(keyAt(c, position)), context);
    else if (keys) c.keyType->visit(keyAt(c, position), visitor, context);
    if (values) c.valueType->visit(valueAt(c, position), visitor, context);
  }
}

void dropCollection(void *payload) {
  auto *c = static_cast<Collection *>(payload);
  // The core already visited the RC edges; only the native storage is left.
  // Entries still in the inline room belong to the allocation the core frees.
  if (!c->usesInline()) std::free(c->entries);
  std::free(c->index);
  c->entries = nullptr;
  c->index = nullptr;
}

// The struct plus its inline room; fixed for the life of the collection.
uint64_t collectionSize(const void *payload) {
  return sizeof(Collection) + static_cast<const Collection *>(payload)->inlineBytes;
}

}  // namespace

extern const ThesisHeapTypeInfo thesis_collection_heap_type{
    0, collectionSize, visitCollection, dropCollection};

/* ---------- Typed Map/Set ---------- */

// These entry points do not go through `boundary`: nothing below them can throw.
// Storage is malloc/realloc, failures go to thesis_trap, and the descriptor
// callbacks are compiler-emitted C functions. The lookups are a few dozen
// instructions, so an extra call per operation is worth leaving out.

static void validateDescriptor(const ThesisCollectionDesc *desc) {
  if (!desc) fail("null collection descriptor");
  if ((desc->kind != 0 && desc->kind != 1) || !desc->key || desc->key->size < 0 ||
      !desc->key->equal || (desc->kind == 0 && (!desc->value || desc->value->size < 0)))
    fail("invalid typed collection descriptor");
  // A key kind promises a representation; refuse a descriptor that contradicts it.
  if ((desc->key_kind == THESIS_KEY_WORD && desc->key->size != 8) ||
      (desc->key_kind == THESIS_KEY_TEXT && desc->key->size != static_cast<int64_t>(sizeof(void *))) ||
      desc->key_kind < THESIS_KEY_GENERIC || desc->key_kind > THESIS_KEY_TEXT)
    fail("invalid collection key kind");
}

extern "C" void *thesis_collection_new_typed(const ThesisCollectionDesc *desc) noexcept {
  validateDescriptor(desc);
  return static_cast<void *>(create(desc->kind, desc->key, desc->kind == 0 ? desc->value : nullptr,
                                    desc->key_kind));
}

extern "C" void *thesis_collection_singleton_typed(const ThesisCollectionDesc *desc,
                                                   const void *key, const void *value) noexcept {
  validateDescriptor(desc);
  if (!key || (desc->kind == 0 && !value)) fail("invalid singleton entry");
  return createSingleton(desc->kind, desc->key, desc->kind == 0 ? desc->value : nullptr,
                         desc->key_kind, key, value);
}

// Consumes exactly one owning reference. A unique collection is updated in
// place; a shared one is copied once (semantic COW) before the consumed and the
// remaining references separate. Key/value are borrowed and acquired first.
extern "C" void *thesis_collection_update_take(void *owned, int64_t op, const void *key,
                                               const void *value) noexcept {
  if (!owned) fail("null collection update");
  if (op != 0 && op != 2) fail("invalid collection update");
  Collection *target = static_cast<Collection *>(owned);
  const bool map = target->kind == 0;
  if (!key) fail("null collection key");
  if (op == 0 && map && !value) fail("null collection value");
  if (!thesis_unique(owned)) {
    if (!target->entries) {
      // A permanent typed empty has no entries to detach or copy.
      if (op == 2) return owned;
      return createSingleton(target->kind, target->keyType, target->valueType,
                             target->keyKind, key, value);
    }
    Collection *copy = clone(*target);
    countCopy();
    thesis_release(owned);
    target = copy;
    owned = static_cast<void *>(copy);
  }
  Collection &c = *target;
  const uint64_t tag = tagOf(c, key);
  if (op == 2) {
    const uint64_t position = find(c, key, tag);
    if (position != kNone) removeAt(c, position);
    return owned;
  }
  uint64_t emptySlot = kNone;
  const uint64_t position = find<true>(c, key, tag, &emptySlot);
  if (position == kNone) {
    append(c, tag, key, value, emptySlot);
  } else if (map) {
    // Replacement keeps the entry, and with it the key and its position.
    // Acquire the incoming value before dropping the old one: they may be
    // the same object.
    if (c.valueType->retain) c.valueType->retain(const_cast<void *>(value));
    char *slot = valueAt(c, position);
    if (c.valueType->release) c.valueType->release(slot);
    copyValue(slot, value, c.valueType->size);
  }
  return owned;
}

extern "C" int64_t thesis_collection_has(void *handle, const void *key) noexcept {
  const auto &c = collection(handle);
  if (!key) fail("null collection key");
  return find(c, key, tagOf(c, key)) != kNone;
}

// Borrowed memcpy on a hit: the caller keeps its own references out of this.
extern "C" int64_t thesis_collection_read_copy(void *handle, const void *key,
                                                void *out) noexcept {
  const auto &c = collection(handle);
  if (c.kind != 0 || !key || !out) fail("invalid typed collection read");
  const uint64_t position = find(c, key, tagOf(c, key));
  if (position == kNone) return 0;
  copyValue(out, valueAt(c, position), c.valueType->size);
  return 1;
}

// Owned insertion-order copy: each non-null out is a full independent value
// the caller owns and must drop.
extern "C" void thesis_collection_at_copy(void *handle, int64_t index,
                                           void *outKey, void *outValue) noexcept {
  const auto &c = collection(handle);
  if (index < 0 || static_cast<uint64_t>(index) >= c.count)
    fail("collection index out of bounds");
  uint64_t position = static_cast<uint64_t>(index);
  if (c.used != c.count) {
    // Dead entries in the way: count live ones. Loops use next_copy instead,
    // which carries its position from one call to the next.
    uint64_t live = 0;
    for (position = 0;; ++position) {
      if (tagAt(c, position) == 0) continue;
      if (live++ == static_cast<uint64_t>(index)) break;
    }
  }
  copyOut(c, position, outKey, outValue);
}

extern "C" void thesis_collection_next_copy(void *handle, int64_t *cursor,
                                             void *outKey, void *outValue) noexcept {
  const auto &c = collection(handle);
  if (!cursor || *cursor < 0) fail("invalid collection cursor");
  uint64_t position = static_cast<uint64_t>(*cursor);
  while (position < c.used && tagAt(c, position) == 0) ++position;
  if (position >= c.used) fail("collection cursor past the last entry");
  copyOut(c, position, outKey, outValue);
  *cursor = static_cast<int64_t>(position + 1);
}

namespace {
// Map<word, word> has a fixed, three-word entry stride. Giving the compiler
// that constant lets it unroll a simple strided copy. No tags are needed for
// a dense array, and neither side of a scalar projection needs RC callbacks.
template<uint32_t FixedStride = 0>
void projectWords(char *out, const char *entry, uint64_t count,
                  uint32_t stride, uint32_t offset) {
  for (uint64_t i = 0; i < count; ++i)
    std::memcpy(out + i * sizeof(uint64_t), entry + i * (FixedStride ? FixedStride : stride) + offset,
                sizeof(uint64_t));
}
}  // namespace

void *thesis_runtime::projectCollectionSide(void *handle, uint32_t list_heap_type,
                                           int64_t element_size, bool values) noexcept {
  const auto &c = collection(handle);
  if (element_size <= 0) fail("invalid Map projection element size");
  if (c.count == 0) return thesis_empty_list();

  const auto *type = values ? c.valueType : c.keyType;
  if (!type || type->size > element_size) fail("invalid Map projection type");
  const auto offset = values ? c.valueOffset : static_cast<uint32_t>(sizeof(uint64_t));
  auto *out = static_cast<ThesisListPayload *>(
      thesis_list_alloc(list_heap_type, static_cast<int64_t>(c.count), element_size));
  auto *dst = reinterpret_cast<char *>(out + 1);
  const bool dense = c.used == c.count;
  const auto retain = type->retain;
  if (dense && !retain && element_size == sizeof(uint64_t) && type->size == sizeof(uint64_t)) {
    if (c.stride == 3 * sizeof(uint64_t))
      projectWords<3 * sizeof(uint64_t)>(dst, c.entries, c.count, c.stride, offset);
    else
      projectWords(dst, c.entries, c.count, c.stride, offset);
  } else {
    const char *entry = c.entries;
    for (uint64_t i = 0; i < c.used; ++i, entry += c.stride) {
      if (!dense && *reinterpret_cast<const uint64_t *>(entry) == 0) continue;
      copyValue(dst, entry + offset, type->size);
      if (retain) retain(dst);
      dst += element_size;
    }
  }
  // No throwing work remains: publish all fully initialized, owned elements.
  out->count = static_cast<int64_t>(c.count);
  return out;
}

extern "C" int64_t thesis_collection_size(void *handle) noexcept {
  if (!handle) fail("null collection");
  return static_cast<int64_t>(collection(handle).count);
}

extern "C" int64_t thesis_collection_equal(void *left, void *right) noexcept {
  const auto &a = collection(left);
  const auto &b = collection(right);
  if (a.kind != b.kind) return 0;
  if (a.keyType != b.keyType || a.valueType != b.valueType || a.count != b.count) return 0;
  if (a.kind == 0 && !a.valueType->equal) fail("map value does not support equality");
  if (&a == &b) return 1;
  const bool sameTags = a.keyKind == b.keyKind;
  for (uint64_t position = 0; position < a.used; ++position) {
    const uint64_t tag = tagAt(a, position);
    if (tag == 0) continue;
    // Same key type and kind: the tag stored in `a` is the one `b` would compute.
    const char *key = keyAt(a, position);
    const uint64_t found = find(b, key, sameTags ? tag : tagOf(b, key));
    if (found == kNone) return 0;
    if (a.kind == 0 && !a.valueType->equal(valueAt(a, position), valueAt(b, found))) return 0;
  }
  return 1;
}

// Equal collections hold the same entries in any order, so the entry hashes are
// summed. A value type without a hash contributes nothing, which keeps the
// result consistent with equality (it only makes it weaker).
extern "C" uint64_t thesis_collection_hash(void *handle) noexcept {
  using namespace thesis_runtime::hash;
  const auto &c = collection(handle);
  const bool values = c.kind == 0 && c.valueType->hash;
  uint64_t sum = 0;
  for (uint64_t position = 0; position < c.used; ++position) {
    const uint64_t tag = tagAt(c, position);
    if (tag == 0) continue;
    sum += values ? fold(tag ^ kK2, word(c.valueType->hash(valueAt(c, position))) ^ kK1) : word(tag);
  }
  return word(sum ^ (c.count << 1) ^ static_cast<uint64_t>(c.kind));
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
    thesis_format_raw(sink, c.kind == 0 ? "Map{" : "Set{");
    bool first = true;
    for (uint64_t position = 0; position < c.used; ++position) {
      if (tagAt(c, position) == 0) continue;
      if (!first) thesis_format_raw(sink, ", ");
      first = false;
      if (!c.keyType->print) fail("collection key has no structural display");
      c.keyType->print(keyAt(c, position), sink);
      if (c.kind == 0) {
        thesis_format_raw(sink, ": ");
        if (!c.valueType->print) fail("collection value has no structural display");
        c.valueType->print(valueAt(c, position), sink);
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
  ThesisCollectionDesc desc{THESIS_HEAP_COLLECTION, key, kind == 0 ? value : nullptr, kind, THESIS_KEY_GENERIC};
  return thesis_collection_new_typed(&desc);
}

extern "C" void *thesis_value_collection_write(void *handle, int64_t op,
                                                const void *key, const void *value) noexcept {
  if (!handle) fail("null collection handle");
  // Transitional API with value semantics: the call consumes the caller's
  // reference and returns the single owning reference to the updated value
  // (the same payload when unique, a private copy when shared). Callers must
  // store the returned handle; the argument must not be used afterwards.
  return thesis_collection_update_take(handle, op, key, value);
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
  const int64_t hit = thesis_collection_read_copy(handle, key, out);
  if (!hit) return 0;
  const auto &c = collection(handle);
  if (c.valueType->retain) c.valueType->retain(out);
  return 1;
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
  if (outKey && c.keyType->release) c.keyType->release(outKey);
  if (outValue && c.kind == 0 && c.valueType->release) c.valueType->release(outValue);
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
  const uint64_t payload_bytes =
      sizeof(ThesisListPayload) + static_cast<uint64_t>(grown) * static_cast<uint64_t>(stride);
  // 唯一持有者的增长就是**同一块内存改大**：搬字节、逐个引用计数、释放旧缓冲
  // 全是白做。推积式增长（1,2,4,…）每次都要整份重拷，在 16k 元素上就是
  // 32k 次多余拷贝。共享/永久缓冲不走这条路。
  if (unique && !listHeapType(heap_type).visit) {
    if (void *resized = thesis_realloc_uniquely_owned(owned, payload_bytes)) {
      auto *payload = static_cast<ThesisListPayload *>(resized);
      payload->count = count;
      payload->capacity = grown;
      return payload;
    }
  }
  auto *payload = static_cast<ThesisListPayload *>(thesis_alloc(heap_type, payload_bytes));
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
