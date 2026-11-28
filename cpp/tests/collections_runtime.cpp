#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

#include "../runtime/collections.h"
#include "../runtime/memory.h"
#include "../runtime/test_report.h"
#include "runtime_test_types.h"

// ROADMAP 2.4 的文本算法契约测试（`tests/text_runtime.cpp`）。
int testTextRuntime();
// ROADMAP 2.5 的列表与映射契约测试（`tests/list_runtime.cpp`）。
int testListRuntime();

using runtime_test::Owner;

void test_value_collections_runtime();
void test_collection_cow_contract();
void test_collection_hash_index();
void test_list_append_contract();
void test_float_runtime();

namespace {
using namespace runtime_test;
int64_t intEqual(const void *a, const void *b) {
  return *static_cast<const int64_t *>(a) == *static_cast<const int64_t *>(b);
}
int64_t textEqual(const void *a, const void *b) {
  return thesis_text_equal(*static_cast<void *const *>(a), *static_cast<void *const *>(b));
}
void intPrint(const void *slot, void *sink) { thesis_format_int(sink, *static_cast<const int64_t *>(slot)); }
void textPrint(const void *slot, void *sink) { thesis_format_text(sink, *static_cast<void *const *>(slot)); }
const ThesisValueType integers{sizeof(int64_t), intEqual, nullptr, nullptr, intPrint, nullptr};
const ThesisValueType texts{sizeof(void *), textEqual, pointerRetain, pointerRelease, textPrint, pointerVisit};

ThesisCollectionDesc mapDesc(const ThesisValueType *key, const ThesisValueType *value) {
  return ThesisCollectionDesc{THESIS_HEAP_COLLECTION, key, value, 0};
}
ThesisCollectionDesc setDesc(const ThesisValueType *key) {
  return ThesisCollectionDesc{THESIS_HEAP_COLLECTION, key, nullptr, 1};
}

// 1.8 value semantics: pure updates + write-on-copy. Every logical write is
// expressed as consume-one/return-one so ownership and COW are exercised.
void valueSemantics() {
  {
    thesis_collection_reset_copy_stats();
    auto desc = mapDesc(&texts, &integers);
    Owner map(thesis_collection_new_typed(&desc));
    Text key("key");
    // The Text key arrives as an owned temporary slot; its reference is
    // transferred into the map during the update call.
    void *keySlot = thesis_retain(key.get());
    int64_t number = 0;
    map = Owner(thesis_collection_update_take(map.take(), 0, &keySlot, &number));
    thesis_release(keySlot);
    assert(thesis_collection_size(map) == 1);
    void *probeKey = key.get();
    assert(thesis_collection_has(map, &probeKey));
    std::string display;
    thesis_format_collection(&display, map);
    assert(display == "Map{\"key\": 0}");
    assert(thesis_collection_copy_count() == 0);  // unique writes mutate in place
  }
  {
    // Aliasing detaches exactly once; the old name keeps its own value.
    thesis_collection_reset_copy_stats();
    auto desc = setDesc(&integers);
    Owner a(thesis_collection_new_typed(&desc));
    Owner b(thesis_retain(a.get()));
    int64_t one = 1, two = 2;
    Owner updated(thesis_collection_update_take(a.take(), 0, &one, nullptr));
    assert(thesis_collection_size(updated) == 1);
    assert(thesis_collection_size(b) == 0);
    assert(thesis_collection_copy_count() == 1);
    Owner again(thesis_collection_update_take(updated.take(), 0, &two, nullptr));
    assert(thesis_collection_size(again) == 2 && thesis_collection_size(b) == 0);
    assert(thesis_collection_copy_count() == 1);  // further updates are unique again
  }
  {
    // Insertion order, replacement keeps position, remove-then-reinsert goes last.
    // Text keys arrive as owned slots whose reference transfers into the map.
    auto desc = mapDesc(&texts, &integers);
    Owner map(thesis_collection_new_typed(&desc));
    Text a("a"), b("b");
    int64_t one = 1, two = 2;
    auto put = [&](Text &key, int64_t value) {
      void *keySlot = thesis_retain(key.get());
      map = Owner(thesis_collection_update_take(map.take(), 0, &keySlot, &value));
      thesis_release(keySlot);
    };
    auto remove = [&](Text &key) {
      void *keySlot = thesis_retain(key.get());
      map = Owner(thesis_collection_update_take(map.take(), 2, &keySlot, nullptr));
      thesis_release(keySlot);
    };
    put(a, one);
    put(b, two);
    put(a, two);
    std::string display;
    thesis_format_collection(&display, map);
    assert(display == "Map{\"a\": 2, \"b\": 2}");
    remove(a);
    put(a, one);
    display.clear();
    thesis_format_collection(&display, map);
    assert(display == "Map{\"b\": 2, \"a\": 1}");
    // Insertion-order access without copying out: use the owned copy contract.
    // Text is a pointer-sized value, so the slot holding the owned key reference
    // is an outgoing `void *`, not a Text payload buffer.
    int64_t secondValue = 0;
    {
      void *slot = nullptr;
      thesis_collection_at_copy(map, 0, &slot, &secondValue);
      assert(std::strcmp(thesis_text_data(slot), "b") == 0 && secondValue == 2);
      thesis_release(slot);
    }
  }
}

void singletonSetRemovalOwnership() {
  // Removing the only member through one name must leave the other name's
  // key alive. The probe is equal by content, but is a different Text object.
  auto desc = setDesc(&texts);
  desc.key_kind = THESIS_KEY_TEXT;
  Text key("member"), probe("member");
  void *keySlot = key.get(), *probeSlot = probe.get();
  const auto before = thesis_total_allocations();
  Owner set(thesis_collection_singleton_typed(&desc, &keySlot, nullptr));
  assert(thesis_total_allocations() == before + 1 && header(key).refs == 2);
  Owner alias(thesis_retain(set.get()));
  thesis_collection_reset_copy_stats();
  set = Owner(thesis_collection_update_take(set.take(), 2, &probeSlot, nullptr));
  assert(thesis_collection_copy_count() == 1 && thesis_collection_size(set) == 0);
  assert(thesis_collection_size(alias) == 1 && thesis_collection_has(alias, &probeSlot));
  assert(header(key).refs == 2 && header(probe).refs == 1);
  alias = Owner();
  thesis_drain();
  assert(header(key).refs == 1);
}

void reserveCompactionAfterIndexMiss() {
  // Force a single probe chain and fill the entry array. Deleting half
  // leaves tombstones until the next append reserves space; reserve then
  // rebuilds a smaller index (64 -> 32 entries) or drops it (16 -> 8).
  const ThesisValueType colliding{sizeof(int64_t), intEqual, nullptr, nullptr, nullptr, nullptr,
                                 [](const void *) -> uint64_t { return 7; }};
  auto desc = mapDesc(&colliding, &integers);
  for (const int64_t full : {16, 64}) {
    const int64_t dead = full / 2;
    Owner map(thesis_collection_new_typed(&desc));
    auto put = [&](int64_t key, int64_t value) {
      map = Owner(thesis_collection_update_take(map.take(), 0, &key, &value));
    };
    for (int64_t i = 0; i < full; ++i) put(i, i * 2);
    for (int64_t i = 0; i < dead; ++i)
      map = Owner(thesis_collection_update_take(map.take(), 2, &i, nullptr));
    // A replacement must probe past tombstones without moving the live key.
    put(dead, -1);
    put(0, 42);  // Reinsert at the end, using the new index rather than its old slot.
    assert(thesis_collection_size(map) == full + 1 - dead);
    int64_t cursor = 0;
    for (int64_t i = dead; i <= full; ++i) {
      int64_t key = -1, value = -1;
      thesis_collection_next_copy(map, &cursor, &key, &value);
      assert(key == (i == full ? 0 : i));
      assert(value == (i == full ? 42 : (i == dead ? -1 : i * 2)));
      int64_t out = 0;
      assert(thesis_collection_read_copy(map, &key, &out) && out == value);
    }
    for (int64_t i = 1; i < dead; ++i) assert(!thesis_collection_has(map, &i));
  }
}

void textOperations() {
  Text joined(thesis_concat(Text("ab"), Text("cd")));
  assert(std::strcmp(joined.data(), "abcd") == 0 && thesis_text_byte_length(joined) == 4);
  assert(header(joined).type_index == THESIS_HEAP_TEXT && header(joined).refs == 1);
  assert(thesis_retain(joined) == joined.get() && header(joined).refs == 2);
  thesis_release(joined);
  assert(header(joined).refs == 1);
  Text path(thesis_path_join(Text("a"), Text("b")));
  assert(std::strcmp(path.data(), "a/b") == 0);
  Text name(thesis_path_name(path));
  assert(std::strcmp(name.data(), "b") == 0);
  assert(thesis_text_len(Text("")) == 0 && thesis_text_len(Text("hello")) == 5);
  assert(thesis_text_len(Text("你好")) == 2 && thesis_text_len(Text("héllo")) == 5);
  assert(thesis_text_len(Text("😀")) == 1);
  Text cjk("你好世");
  assert(std::strcmp(Text(thesis_text_slice(cjk, 0, 2)).data(), "你好") == 0);
  assert(std::strcmp(Text(thesis_text_slice(cjk, 1, 3)).data(), "好世") == 0);
  for (const auto &range : {std::pair<int64_t, int64_t>{4, 2}, {2, 2}})
    assert(std::strcmp(Text(thesis_text_slice(Text("abcd"), range.first, range.second)).data(), "") == 0);
  assert(std::strcmp(Text(thesis_text_slice(Text("abcd"), -5, 100)).data(), "abcd") == 0);
  assert(thesis_text_contains(Text("hello world"), Text("world")));
  assert(!thesis_text_contains(Text("hello"), Text("xyz")));
  assert(thesis_text_contains(Text("hello"), Text("")));
  for (int64_t value : {-9223372036854775807LL, 0LL, 42LL}) {
    int64_t parsed = 0;
    assert(thesis_text_parse_int(Text(thesis_text_from_int(value)), &parsed) == 1 && parsed == value);
  }
  int64_t parsed = -1;
  for (const char *invalid : {"12 ", " 12", "0x10", "", "+", "-", "9223372036854775808"})
    assert(thesis_text_parse_int(Text(invalid), &parsed) == 0 && parsed == -1);
  assert(thesis_text_parse_int(Text("-9223372036854775808"), &parsed) == 1 && parsed == INT64_MIN);
  assert(thesis_text_parse_int(Text("+7"), &parsed) == 1 && parsed == 7);
  assert(thesis_text_parse_int(Text("1"), nullptr) == 0);
  // env_get: missing is null; present (even empty) is an owned Text.
  assert(thesis_env_get(Text("THESIS_MISSING_STAGE2_VARIABLE")) == nullptr);
#ifdef _WIN32
  SetEnvironmentVariableA("THESIS_ENV_STAGE2_TEST", "value");
  SetEnvironmentVariableA("THESIS_ENV_STAGE2_EMPTY", "");
#else
  setenv("THESIS_ENV_STAGE2_TEST", "value", 1);
  setenv("THESIS_ENV_STAGE2_EMPTY", "", 1);
#endif
  Text env(thesis_env_get(Text("THESIS_ENV_STAGE2_TEST")));
  assert(std::strcmp(env.data(), "value") == 0);
  Text emptyEnv(thesis_env_get(Text("THESIS_ENV_STAGE2_EMPTY")));
  assert(thesis_text_byte_length(emptyEnv) == 0);
  Text binary(std::string("a\0b", 3));
  // ROADMAP §10 第 1 条:`Text` 是**带长度**的合法 UTF-8,可以含 NUL。
  // 所以长度按字节算(3),码点也是 3(NUL 是一个码点),并且 `"a\0b" != "a"`
  // —— 比较不能截断在第一个 NUL 上。旧断言把 `strcmp`/`strlen` 的截断
  // 错当成了契约,和 §10 第 1 条直接矛盾,2.3 标准③修掉。
  assert(thesis_text_byte_length(binary) == 3 && thesis_text_len(binary) == 3);
  assert(!thesis_text_equal(binary, Text("a")));
  // NUL 不参与定序以外的事:`"a\0b"` 和 `"a\0c"` 必须不相等(前缀相同)。
  assert(!thesis_text_equal(binary, Text(std::string("a\0c", 3))));
  assert(thesis_text_compare(binary, Text(std::string("a\0c", 3))) < 0);
}
}

int main(int argc, char **argv) {
  if (argc > 1) {
    if (runtime_test::memoryDeathMode(argv[1])) return 0;
    if (std::strcmp(argv[1], "invalid-allocation") == 0) {
      // The allocation guard must abort: a wrong fixed size for a dynamic type.
      thesis_alloc(NODE, sizeof(Node) + 1);
      return 0;
    }
    return 2;
  }
  test_value_collections_runtime();
  test_collection_cow_contract();
  test_collection_hash_index();
  singletonSetRemovalOwnership();
  reserveCompactionAfterIndexMiss();
  test_list_append_contract();
  test_float_runtime();
  // ROADMAP 2.4：文本算法的运行期契约（含 10 万次追加只常数次分配）。
  if (testTextRuntime() != 0) return 1;
  if (testListRuntime() != 0) return 1;
  runtime_test::testMemoryRuntime(argv[0]);
  valueSemantics();
  textOperations();
  for (const char *mode : {"invalid-allocation"}) {
    std::string command = std::string("\"") + argv[0] + "\" " + mode;
#ifdef _WIN32
    command += " >nul 2>nul";
#else
    command += " >/dev/null 2>/dev/null";
#endif
    assert(std::system(command.c_str()) != 0);
  }
  thesis_drain();
  assert(thesis_live_objects() == 0 && thesis_live_bytes() == 0);
  return 0;
}
