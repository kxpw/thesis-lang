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

// The hash the compiler emits for Int is the integer itself.
uint64_t intHash(const void *a) { return static_cast<uint64_t>(*static_cast<const int64_t *>(a)); }
// Legal but useless: every key lands in one probe chain.
uint64_t sameHash(const void *) { return 7; }
const ThesisValueType hashed{sizeof(int64_t), intEqual, nullptr, nullptr, nullptr, nullptr, intHash};
const ThesisValueType colliding{sizeof(int64_t), intEqual, nullptr, nullptr, nullptr, nullptr, sameHash};

// Text keys: a managed pointer with content equality and a content hash.
void textVisit(const void *slot, ThesisVisitFn visitor, void *context) {
  visitor(*static_cast<void *const *>(slot), context);
}
void retainEdge(void *child, void *) { thesis_retain(child); }
void releaseEdge(void *child, void *) { thesis_release(child); }
void textRetain(void *slot) { textVisit(slot, retainEdge, nullptr); }
void textRelease(void *slot) { textVisit(slot, releaseEdge, nullptr); }
int64_t textEqual(const void *a, const void *b) {
  return thesis_text_equal(*static_cast<void *const *>(a), *static_cast<void *const *>(b));
}
uint64_t textHash(const void *a) { return thesis_text_hash(*static_cast<void *const *>(a)); }
const ThesisValueType texts{sizeof(void *), textEqual, textRetain, textRelease, nullptr, textVisit, textHash};

void *newMap(const ThesisValueType *key, const ThesisValueType *value,
             int64_t keyKind = THESIS_KEY_GENERIC) {
  ThesisCollectionDesc desc{THESIS_HEAP_COLLECTION, key, value, 0, keyKind};
  return thesis_collection_new_typed(&desc);
}
void *newSet(const ThesisValueType *key) {
  ThesisCollectionDesc desc{THESIS_HEAP_COLLECTION, key, nullptr, 1, THESIS_KEY_GENERIC};
  return thesis_collection_new_typed(&desc);
}
void *put(void *map, int64_t key, int64_t value) {
  return thesis_collection_update_take(map, 0, &key, &value);
}
void *removeKey(void *map, int64_t key) {
  return thesis_collection_update_take(map, 2, &key, nullptr);
}
bool reads(void *map, int64_t key, int64_t expected) {
  int64_t out = -1;
  return thesis_collection_read_copy(map, &key, &out) == 1 && out == expected;
}
bool missing(void *map, int64_t key) {
  int64_t out = -1;
  return thesis_collection_read_copy(map, &key, &out) == 0 && out == -1 &&
         thesis_collection_has(map, &key) == 0;
}
// The keys in iteration order, read the way a `for` loop reads them.
bool keysAre(void *map, const int64_t *expected, int64_t count) {
  if (thesis_collection_size(map) != count) return false;
  int64_t cursor = 0;
  for (int64_t i = 0; i < count; ++i) {
    int64_t byCursor = -1, byIndex = -1;
    thesis_collection_next_copy(map, &cursor, &byCursor, nullptr);
    thesis_collection_at_copy(map, i, &byIndex, nullptr);
    if (byCursor != expected[i] || byIndex != expected[i]) return false;
  }
  return true;
}

// The same sequence of operations against every kind of key descriptor: with a
// hash (indexed once past a handful of entries), without one, with one that
// collides on every key, and with the runtime's own word-key path. The
// observable behaviour must be identical.
void exerciseDescriptor(const ThesisValueType *type, int64_t n, const char *label,
                        int64_t keyKind = THESIS_KEY_GENERIC) {
  const auto baseline = thesis_live_objects();
  thesis_collection_reset_copy_stats();
  void *map = newMap(type, type, keyKind);
  for (int64_t i = 0; i < n; ++i) map = put(map, i * 3, i);
  expect(thesis_collection_size(map) == n, label);
  bool ok = true;
  for (int64_t i = 0; i < n; ++i) ok = ok && reads(map, i * 3, i) && missing(map, i * 3 + 1);
  expect(ok, label);
  // Replacing never moves or duplicates an entry.
  for (int64_t i = 0; i < n; ++i) map = put(map, i * 3, -i);
  expect(thesis_collection_size(map) == n && reads(map, 0, 0) && reads(map, (n - 1) * 3, -(n - 1)), label);
  // Remove every other key, then check order and membership of the rest.
  for (int64_t i = 0; i < n; i += 2) map = removeKey(map, i * 3);
  expect(thesis_collection_size(map) == n / 2, label);
  ok = true;
  int64_t cursor = 0;
  for (int64_t i = 1; i < n; i += 2) {
    int64_t key = -1, value = 0;
    thesis_collection_next_copy(map, &cursor, &key, &value);
    ok = ok && key == i * 3 && value == -i && missing(map, (i - 1) * 3);
  }
  expect(ok, label);
  // Re-inserted keys go to the end, after everything that survived.
  map = put(map, 0, 99);
  int64_t last = -1;
  thesis_collection_at_copy(map, thesis_collection_size(map) - 1, &last, nullptr);
  expect(last == 0 && reads(map, 0, 99), label);
  // Drain completely and reuse.
  for (int64_t i = 0; i < n; ++i) map = removeKey(map, i * 3);
  expect(thesis_collection_size(map) == 0 && missing(map, 3), label);
  map = put(map, 5, 6);
  expect(thesis_collection_size(map) == 1 && reads(map, 5, 6), label);
  expect(thesis_collection_copy_count() == 0, label);
  thesis_release(map);
  thesis_drain();
  expect(thesis_live_objects() == baseline, label);
}

ThesisCollectionDesc mapDescription() {
  return ThesisCollectionDesc{THESIS_HEAP_COLLECTION, &integers, &integers, 0};
}

}  // namespace

void test_collection_cow_contract() {
  const auto baseline = thesis_live_objects();
  const auto baselineBytes = thesis_live_bytes();
  {
    // Same read-only layout the compiler emits for map_new()/set_new().
    struct Empty {
      ThesisHeader header;
      thesis_runtime::CollectionPayload payload;
    };
    static_assert(offsetof(Empty, payload) == sizeof(ThesisHeader));
    static const Empty emptyMap{{0, THESIS_HEAP_COLLECTION}, {0, &hashed, &hashed}};
    static const Empty emptySet{{0, THESIS_HEAP_COLLECTION}, {1, &hashed, nullptr}};
    for (const Empty *empty : {&emptyMap, &emptySet}) {
      auto *original = const_cast<thesis_runtime::CollectionPayload *>(&empty->payload);
      int64_t key = 3, value = 7;
      thesis_collection_reset_copy_stats();
      void *alias = thesis_retain(original);
      expect(alias == original && !thesis_is_unique(original), "permanent empty accepts retain");
      expect(removeKey(alias, key) == alias, "permanent empty removal is a no-op");
      void *filled = thesis_collection_update_take(alias, 0, &key, &value);
      expect(thesis_collection_size(original) == 0 && thesis_collection_has(filled, &key),
             "first insertion leaves the permanent empty unchanged");
      expect(thesis_is_unique(filled) && thesis_collection_copy_count() == 0 &&
             thesis_collection_copy_bytes() == 0, "first insertion materializes without copying");
      if (!empty->payload.kind) expect(reads(filled, key, value), "materialized map keeps its value");
      thesis_release(original);
      thesis_release(filled);
    }
  }
  {
    ThesisCollectionDesc desc{THESIS_HEAP_COLLECTION, &texts, &texts, 0, THESIS_KEY_TEXT};
    void *text = thesis_text_from_utf8("seed", 4);
    void *map = thesis_collection_singleton_typed(&desc, &text, &text);
    thesis_release(text);
    void *key = nullptr, *value = nullptr;
    thesis_collection_at_copy(map, 0, &key, &value);
    expect(key == text && value == text && thesis_collection_has(map, &key),
           "singleton owns both borrowed fields and is indexed in insertion order");
    thesis_release(map);
    thesis_release(key);
    thesis_release(value);
  }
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

void test_collection_hash_index() {
  const auto baseline = thesis_live_objects();
  const auto baselineBytes = thesis_live_bytes();
  exerciseDescriptor(&hashed, 6, "hashed keys, below the index threshold");
  exerciseDescriptor(&hashed, 20000, "hashed keys, indexed");
  exerciseDescriptor(&integers, 300, "keys without a hash");
  exerciseDescriptor(&colliding, 300, "keys whose hashes all collide");
  // Sizes around the inline room (4 entries), the linear-scan limit (8) and beyond.
  for (int64_t n : {1, 3, 4, 5, 8, 9, 33})
    exerciseDescriptor(&hashed, n, "hashed keys at a storage boundary");
  exerciseDescriptor(&hashed, 20000, "word keys hashed by the runtime", THESIS_KEY_WORD);
  exerciseDescriptor(&integers, 300, "word keys need no descriptor hash", THESIS_KEY_WORD);
  {
    // The two ways of hashing the same keys agree on equality.
    void *generic = newMap(&hashed, &hashed), *word = newMap(&hashed, &hashed, THESIS_KEY_WORD);
    for (int64_t i = 0; i < 100; ++i) { generic = put(generic, i, i); word = put(word, 99 - i, 99 - i); }
    expect(thesis_collection_equal(generic, word) && thesis_collection_equal(word, generic),
        "equality across key kinds");
    thesis_release(generic);
    thesis_release(word);
  }
  {
    // Removal leaves insertion order of the survivors alone, whatever the
    // interleaving, and a cursor walks them without counting from the start.
    void *map = newMap(&hashed, &hashed);
    for (int64_t i = 0; i < 40; ++i) map = put(map, i, i);
    for (int64_t i = 0; i < 40; ++i)
      if (i % 5 != 2) map = removeKey(map, i);
    const int64_t survivors[] = {2, 7, 12, 17, 22, 27, 32, 37};
    expect(keysAre(map, survivors, 8), "survivors keep their order");
    map = put(map, 100, 1);
    map = put(map, 7, 70);
    const int64_t after[] = {2, 7, 12, 17, 22, 27, 32, 37, 100};
    expect(keysAre(map, after, 9) && reads(map, 7, 70), "append after removals; replace in place");
    thesis_release(map);
  }
  {
    // A shared collection is copied once, the copy is fully independent, and
    // both stay searchable (the copy carries its own index).
    thesis_collection_reset_copy_stats();
    void *map = newMap(&hashed, &hashed);
    for (int64_t i = 0; i < 1000; ++i) map = put(map, i, i);
    map = removeKey(map, 10);
    void *alias = thesis_retain(map);
    map = put(map, 5000, 1);
    map = removeKey(map, 20);
    expect(thesis_collection_copy_count() == 1, "one copy for a shared indexed map");
    expect(thesis_collection_size(alias) == 999 && thesis_collection_size(map) == 999, "sizes after detach");
    bool ok = reads(alias, 20, 20) && missing(alias, 5000) && missing(alias, 10) &&
              missing(map, 20) && reads(map, 5000, 1) && missing(map, 10);
    for (int64_t i = 21; i < 1000; ++i) ok = ok && reads(alias, i, i) && reads(map, i, i);
    expect(ok, "alias and copy hold their own contents");
    thesis_release(alias);
    thesis_release(map);
  }
  {
    // Equality and hashing ignore insertion order and removal history.
    void *a = newMap(&hashed, &hashed), *b = newMap(&hashed, &hashed);
    for (int64_t i = 0; i < 500; ++i) a = put(a, i, i * 2);
    for (int64_t i = 499; i >= 0; --i) b = put(b, i, i * 2);
    b = put(b, 9999, 1);
    b = removeKey(b, 9999);
    expect(thesis_collection_equal(a, b) && thesis_collection_equal(b, a), "equal maps in any order");
    expect(thesis_collection_hash(a) == thesis_collection_hash(b), "equal maps hash equal");
    b = put(b, 3, 7);
    expect(!thesis_collection_equal(a, b), "a different value breaks equality");
    expect(thesis_collection_hash(a) != thesis_collection_hash(b), "and, here, the hash");
    b = put(b, 3, 6);
    b = removeKey(b, 4);
    expect(!thesis_collection_equal(a, b) && !thesis_collection_equal(b, a), "a missing key breaks equality");
    thesis_release(a);
    thesis_release(b);
    void *s = newSet(&hashed), *t = newSet(&hashed);
    for (int64_t i = 0; i < 50; ++i) s = thesis_collection_update_take(s, 0, &i, nullptr);
    for (int64_t i = 49; i >= 0; --i) t = thesis_collection_update_take(t, 0, &i, nullptr);
    expect(thesis_collection_equal(s, t) && thesis_collection_hash(s) == thesis_collection_hash(t),
        "equal sets in any order");
    thesis_release(s);
    thesis_release(t);
  }
  {
    // Managed keys and values: one reference per stored entry, dropped exactly
    // once on replace, remove, copy-release and final release.
    auto text = [](int64_t i) {
      char raw[32];
      const int length = std::snprintf(raw, sizeof raw, "key-%lld", static_cast<long long>(i));
      return thesis_text_from_utf8(raw, length);
    };
    auto refs = [](void *payload) {
      return (reinterpret_cast<const ThesisHeader *>(payload) - 1)->refs;
    };
    void *map = newMap(&texts, &texts, THESIS_KEY_TEXT);
    void *first = text(0);
    for (int64_t i = 0; i < 200; ++i) {
      void *key = i == 0 ? thesis_retain(first) : text(i);
      map = thesis_collection_update_take(map, 0, &key, &key);
      thesis_release(key);
    }
    expect(refs(first) == 3, "an entry owns its key and its value");
    void *probe = text(150), *out = nullptr;
    expect(thesis_collection_read_copy(map, &probe, &out) == 1 && thesis_text_equal(out, probe),
        "content lookup finds an equal key that is a different object");
    expect(refs(probe) == 1, "lookup borrows");
    void *zero = text(0);
    map = thesis_collection_update_take(map, 0, &zero, &probe);
    expect(refs(first) == 2 && refs(zero) == 1 && refs(probe) == 2,
        "replace keeps the stored key and swaps the value");
    void *alias = thesis_retain(map);
    map = thesis_collection_update_take(map, 2, &zero, nullptr);
    expect(refs(first) == 2 && refs(probe) == 2, "the copy holds its own references, minus the removed entry");
    thesis_release(alias);
    expect(refs(first) == 1 && refs(probe) == 1, "releasing the original drops its references");
    for (int64_t i = 1; i < 200; ++i) {
      void *key = text(i);
      map = thesis_collection_update_take(map, 2, &key, nullptr);
      thesis_release(key);
    }
    expect(thesis_collection_size(map) == 0 && refs(probe) == 1, "removal drops key and value");
    thesis_release(map);
    thesis_release(first);
    thesis_release(probe);
    thesis_release(zero);
  }
  thesis_drain();
  expect(thesis_live_objects() == baseline && thesis_live_bytes() == baselineBytes,
      "indexed collections leave no residue");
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
