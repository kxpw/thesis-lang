#pragma once

#include <cstdint>

#include "value_type.h"

// Collection values share the single canonical RC header from memory.h. A
// map/set/list pointer is immutable from the program's view: every update
// returns a new owning handle that may share the payload with its source.
// In-place mutation happens only when the source is unique (refs == 1) and the
// caller transfers that single ownership in.

// How the keys of one collection are hashed and compared. GENERIC goes through
// the key descriptor's `equal` / `hash`; the other kinds promise a
// representation the runtime handles itself, with the same results.
constexpr int64_t THESIS_KEY_GENERIC = 0;
constexpr int64_t THESIS_KEY_WORD = 1;  // one 64-bit word compared bit for bit (Int)
constexpr int64_t THESIS_KEY_TEXT = 2;  // a Text payload pointer compared by content (Text, Path)

// Typed Map/Set constructor. No sample values are needed: the descriptors carry
// the complete element information, including Float and recursive Box layouts.
struct ThesisCollectionDesc {
  uint32_t heap_type;
  const ThesisValueType *key;
  const ThesisValueType *value;  // null for Set
  int64_t kind;                  // 0 = Map, 1 = Set
  int64_t key_kind;              // THESIS_KEY_*
};

namespace thesis_runtime {
// The emitter mirrors this layout for permanent typed empty collections. Their
// entries pointer is null; every heap-allocated collection has entry storage.
struct CollectionPayload {
  int64_t kind;  // 0 = Map, 1 = Set
  const ThesisValueType *keyType;
  const ThesisValueType *valueType;  // null for Set
  char *entries;
  uint64_t *index;
  uint64_t count;      // live entries
  uint64_t used;       // entries written, dead ones included
  uint64_t capacity;
  uint64_t indexMask;  // meaningful only while index is set
  uint32_t keyBytes, valueBytes, valueOffset, stride;
  uint32_t keyKind;
  uint32_t inlineBytes;

  char *inlineEntries() { return reinterpret_cast<char *>(this + 1); }
  bool usesInline() const { return entries == reinterpret_cast<const char *>(this + 1); }
};

// Internal bridge for map_keys/map_values. Allocate an owning List and fill it
// directly from the entry array without exposing the collection layout.
void *projectCollectionSide(void *handle, uint32_t list_heap_type,
                            int64_t element_size, bool values) noexcept;
}  // namespace thesis_runtime

extern "C" {
void *thesis_collection_new_typed(const ThesisCollectionDesc *desc) noexcept;
// Allocate and initialize one entry, acquiring ownership from borrowed slots.
void *thesis_collection_singleton_typed(const ThesisCollectionDesc *desc,
                                        const void *key, const void *value) noexcept;

// Consumes exactly one owning reference to the collection and returns exactly
// one. op 0 = put (Map) / add (Set), op 2 = remove. key/value are borrowed; a
// native store acquires its own references first. A unique input may be
// mutated in place; a shared input is copied exactly once and the copy is
// returned (the consumed reference to the original is dropped).
void *thesis_collection_update_take(void *owned, int64_t op, const void *key,
                                    const void *value) noexcept;

int64_t thesis_collection_has(void *handle, const void *key) noexcept;
// Borrowed memcpy into out on a hit (returns 1) or leaves out untouched (0).
int64_t thesis_collection_read_copy(void *handle, const void *key, void *out) noexcept;
// Owned insertion-order copy: each non-null output receives a complete value
// with one acquired reference that the caller owns and must drop. `index`
// counts live entries; after a removal this has to walk past the dead ones.
void thesis_collection_at_copy(void *handle, int64_t index, void *outKey,
                               void *outValue) noexcept;
// The same owned copy for a loop over the whole collection. `*cursor` starts at
// 0 and is advanced past the entry returned; call it exactly
// thesis_collection_size times on a collection nothing else is updating (a
// loop holds its own reference, so an update elsewhere detaches a copy first).
void thesis_collection_next_copy(void *handle, int64_t *cursor, void *outKey,
                                 void *outValue) noexcept;

int64_t thesis_collection_size(void *handle) noexcept;
int64_t thesis_collection_equal(void *left, void *right) noexcept;
// Independent of insertion order, like equality. For Map/Set used as a key.
uint64_t thesis_collection_hash(void *handle) noexcept;

// Semantic write-on-copy statistics (shared detach only; geometric growth and
// first allocation of a permanent empty value are not counted as copies).
void thesis_collection_reset_copy_stats() noexcept;
int64_t thesis_collection_copy_count() noexcept;
int64_t thesis_collection_copy_bytes() noexcept;

// Transitional typed API retained for existing native tests.
int64_t thesis_value_collection_read_owned(void *handle, const void *key, void *out) noexcept;
// Consumes the caller's reference and returns the single owning reference to
// the updated value (same payload when unique, a private copy when shared).
void *thesis_value_collection_write(void *handle, int64_t op, const void *key,
                                    const void *value) noexcept;

// List updates with write-on-copy growth. Both consume one owner and return
// one. `element_size` is the element stride; `item` is borrowed and arrives
// owning the reference the destination needs. A heap type is required because
// a permanent empty List cannot carry one.
void *thesis_list_append_take(void *owned, uint32_t heap_type, int64_t element_size,
                              const void *item) noexcept;
void *thesis_list_set_take(void *owned, int64_t index, uint32_t heap_type,
                           int64_t element_size, const void *item) noexcept;
}
