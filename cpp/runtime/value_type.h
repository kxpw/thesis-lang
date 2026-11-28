#pragma once

#include <cstdint>
#include "memory.h"

// Compiler-generated, immutable descriptor for a concrete value type. All values
// crossing this C ABI are passed by address; aggregate return ABIs vary by target.
// equal borrows both arguments. retain/release add/drop the children in one copy
// of the value; they never allocate/free the value's enclosing storage itself.
struct ThesisValueType {
  int64_t size;
  int64_t (*equal)(const void *, const void *);
  void (*retain)(void *);
  void (*release)(void *);
  void (*print)(const void *value, void *sink);  // borrows value; null if not printable
  // Borrows one value copy and enumerates each owned RC edge exactly once.
  // retain/release glue derives from this traversal; visit never changes refs.
  void (*visit)(const void *value, ThesisVisitFn visitor, void *context);
  // Borrows value. Values that compare equal must return the same hash; nothing
  // else is required of it, the table mixes the result before using it. The
  // compiler emits it for every Map key and Set element type. Null is accepted
  // (descriptors that predate this field): the table then probes linearly.
  uint64_t (*hash)(const void *value);
};

extern "C" {
void *thesis_value_collection_new(int64_t kind, const ThesisValueType *key,
                                 const ThesisValueType *value) noexcept;
// Consumes the caller's reference and returns the single owning reference to the
// updated value (the same payload when unique, a private copy when shared).
void *thesis_value_collection_write(void *handle, int64_t op, const void *key,
                                    const void *value) noexcept;
// On a hit, copies a borrowed value to out. On a miss, leaves out unchanged.
int64_t thesis_value_collection_read(void *handle, const void *key, void *out) noexcept;
int64_t thesis_value_collection_contains(void *handle, const void *key) noexcept;
// Copies borrowed entries by insertion order. Either output may be null.
void thesis_value_collection_at(void *handle, int64_t index, void *outKey,
                                void *outValue) noexcept;
int64_t thesis_collection_equal(void *left, void *right) noexcept;
}
