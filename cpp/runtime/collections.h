#pragma once

#include "value_type.h"

extern "C" {
void *thesis_collection_new(int64_t kind, int64_t key_type, int64_t value_type) noexcept;
int64_t thesis_collection_size(void *handle) noexcept;
void thesis_collection_write(void *handle, int64_t op, int64_t a, const void *a_text,
                             int64_t b, const void *b_text) noexcept;
int64_t thesis_collection_read_int(void *handle, int64_t op, int64_t a,
                                 const void *a_text, int64_t fallback) noexcept;
void *thesis_collection_read_text(void *handle, int64_t op, int64_t a,
                                 const void *a_text, const void *fallback) noexcept;
int64_t thesis_collection_query(void *handle, int64_t op, int64_t a, const void *a_text,
                               int64_t b, const void *b_text) noexcept;

// Transitional aliases validate legacy collection membership, then forward to
// the single reference-count implementation. No counters live in Collection.
void *thesis_collection_retain(void *handle) noexcept;
void thesis_collection_release(void *handle) noexcept;
int64_t thesis_collection_live() noexcept;
}
