#pragma once

#include <cstdint>

#include "value_type.h"

// Collection values share the single canonical RC header from memory.h. A
// map/set/list pointer is immutable from the program's view: every update
// returns a new owning handle that may share the payload with its source.
// In-place mutation happens only when the source is unique (refs == 1) and the
// caller transfers that single ownership in.

// Typed Map/Set constructor. No sample values are needed: the descriptors carry
// the complete element information, including Float and recursive Box layouts.
struct ThesisCollectionDesc {
  uint32_t heap_type;
  const ThesisValueType *key;
  const ThesisValueType *value;  // null for Set
  int64_t kind;                  // 0 = Map, 1 = Set
};

extern "C" {
void *thesis_collection_new_typed(const ThesisCollectionDesc *desc) noexcept;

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
// with one acquired reference that the caller owns and must drop.
void thesis_collection_at_copy(void *handle, int64_t index, void *outKey,
                               void *outValue) noexcept;

int64_t thesis_collection_size(void *handle) noexcept;
int64_t thesis_collection_equal(void *left, void *right) noexcept;

// Semantic write-on-copy statistics (shared detach only; geometric growth and
// first allocation of a permanent empty value are not counted as copies).
void thesis_collection_reset_copy_stats() noexcept;
int64_t thesis_collection_copy_count() noexcept;
int64_t thesis_collection_copy_bytes() noexcept;

// Legacy scalar ABI retained for existing native tests and text helpers.
void *thesis_collection_new(int64_t kind, int64_t key_type, int64_t value_type) noexcept;
void thesis_collection_write(void *handle, int64_t op, int64_t a, const void *a_text,
                             int64_t b, const void *b_text) noexcept;
int64_t thesis_collection_read_int(void *handle, int64_t op, int64_t a,
                                   const void *a_text, int64_t fallback) noexcept;
void *thesis_collection_read_text(void *handle, int64_t op, int64_t a,
                                  const void *a_text, const void *fallback) noexcept;
int64_t thesis_collection_query(void *handle, int64_t op, int64_t a, const void *a_text,
                                int64_t b, const void *b_text) noexcept;
int64_t thesis_value_collection_read_owned(void *handle, const void *key, void *out) noexcept;
// Consumes the caller's reference and returns the single owning reference to
// the updated value (same payload when unique, a private copy when shared).
void *thesis_value_collection_write(void *handle, int64_t op, const void *key,
                                    const void *value) noexcept;
void *thesis_collection_retain(void *handle) noexcept;
void thesis_collection_release(void *handle) noexcept;
int64_t thesis_collection_live() noexcept;

// List updates with write-on-copy growth. Both consume one owner and return
// one. `element_size` is the element stride; `item` is borrowed and arrives
// owning the reference the destination needs. A heap type is required because
// a permanent empty List cannot carry one.
void *thesis_list_append_take(void *owned, uint32_t heap_type, int64_t element_size,
                              const void *item) noexcept;
void *thesis_list_set_take(void *owned, int64_t index, uint32_t heap_type,
                           int64_t element_size, const void *item) noexcept;
}
