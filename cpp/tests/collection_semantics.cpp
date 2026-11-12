// 1.8 collection value semantics at the runtime ABI level: consume/return
// updates, write-on-copy, insertion order and copy accounting.
#include <cstdio>
#include <cstdint>
#include <cstdlib>

#include "../runtime/collections.h"
#include "../runtime/memory.h"

namespace {

void expect(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL %s\n", what);
    std::exit(1);
  }
}

int64_t intEqual(const void *a, const void *b) {
  return *static_cast<const int64_t *>(a) == *static_cast<const int64_t *>(b);
}
const ThesisValueType integers{sizeof(int64_t), intEqual, nullptr, nullptr, nullptr, nullptr};

ThesisCollectionDesc mapDescription() {
  return ThesisCollectionDesc{THESIS_HEAP_COLLECTION, &integers, &integers, 0};
}

}  // namespace

void test_collection_cow_contract() {
  const auto baseline = thesis_live_objects();
  const auto baselineBytes = thesis_live_bytes();
  {
    // Unique growth mutates in place: no semantic copies.
    thesis_collection_reset_copy_stats();
    ThesisCollectionDesc desc = mapDescription();
    void *map = thesis_collection_new_typed(&desc);
    for (int64_t i = 0; i < 100; ++i) {
      int64_t key = i, value = i * 2;
      map = thesis_collection_update_take(map, 0, &key, &value);
    }
    expect(thesis_collection_size(map) == 100, "unique map grows to 100 entries");
    expect(thesis_collection_copy_count() == 0, "unique writes never copy");
    expect(thesis_is_unique(map), "unique owner stays unique");
    int64_t key = 0, value = -1;
    map = thesis_collection_update_take(map, 0, &key, &value);
    int64_t firstKey = -1;
    thesis_collection_at_copy(map, 0, &firstKey, nullptr);
    expect(firstKey == 0, "replacement preserves insertion position");
    map = thesis_collection_update_take(map, 2, &key, nullptr);
    map = thesis_collection_update_take(map, 0, &key, &value);
    int64_t lastKey = -1;
    thesis_collection_at_copy(map, thesis_collection_size(map) - 1, &lastKey, nullptr);
    expect(lastKey == 0, "re-inserted key is last");
    thesis_release(map);
    expect(thesis_live_objects() == baseline, "unique map releases fully");
  }
  {
    // Aliasing detaches exactly once; both names then own separate payloads.
    thesis_collection_reset_copy_stats();
    ThesisCollectionDesc desc = mapDescription();
    void *map = thesis_collection_new_typed(&desc);
    int64_t key = 1, value = 1;
    map = thesis_collection_update_take(map, 0, &key, &value);
    void *alias = thesis_retain(map);
    expect(!thesis_is_unique(map), "alias makes the map shared");
    map = thesis_collection_update_take(map, 0, &key, &value);
    expect(thesis_collection_copy_count() == 1, "first shared write copies once");
    expect(thesis_is_unique(map), "detached copy is unique");
    int64_t extra = 2;
    map = thesis_collection_update_take(map, 0, &extra, &value);
    expect(thesis_collection_copy_count() == 1, "later unique writes stay copy-free");
    expect(thesis_collection_size(alias) == 1 && thesis_collection_size(map) == 2,
        "alias keeps its own contents");
    expect(thesis_collection_copy_bytes() > 0, "copy statistics count bytes");
    thesis_release(alias);
    thesis_release(map);
    expect(thesis_live_objects() == baseline, "detached copies release fully");
  }
  {
    ThesisCollectionDesc desc = mapDescription();
    void *map = thesis_collection_new_typed(&desc);
    int64_t missing = 7;
    void *after = thesis_collection_update_take(map, 2, &missing, nullptr);
    expect(after == map && thesis_collection_size(after) == 0, "missing removal is a no-op");
    thesis_release(after);
  }
  thesis_drain();
  expect(thesis_live_objects() == baseline && thesis_live_bytes() == baselineBytes,
      "collection semantics leave no residue");
}

void test_list_append_contract() {
  const auto baseline = thesis_live_objects();
  thesis_collection_reset_copy_stats();
  void *items = thesis_empty_list();
  for (int64_t i = 0; i < 100; ++i) {
    items = thesis_list_append_take(items, 256, sizeof(int64_t), &i);
  }
  const auto *payload = static_cast<const ThesisListPayload *>(items);
  expect(payload->count == 100, "append grows the count");
  expect(payload->capacity >= 100, "append grows capacity geometrically");
  expect(thesis_collection_copy_count() == 0, "unique append never copies");
  void *alias = thesis_retain(items);
  int64_t extra = 999;
  items = thesis_list_append_take(items, 256, sizeof(int64_t), &extra);
  expect(thesis_collection_copy_count() == 1, "shared append copies once");
  expect(static_cast<const ThesisListPayload *>(items)->count == 101, "copy keeps new element");
  expect(static_cast<const ThesisListPayload *>(alias)->count == 100, "alias keeps old length");
  void *same = thesis_list_set_take(items, 1000, 256, sizeof(int64_t), &extra);
  expect(same == items, "out-of-range set is a no-op");
  thesis_release(alias);
  thesis_release(same);
  thesis_drain();
  expect(thesis_live_objects() == baseline, "list growth releases fully");
}
