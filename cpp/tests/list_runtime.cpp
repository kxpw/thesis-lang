// ROADMAP 2.5 的列表与映射运行期契约测试。
//
// 对应 ROADMAP-DETAIL §2.5 的测试标准：
//   ① 每个函数的边界（空、单元素、越界）另由 examples/list_ops.ths 覆盖；
//   ② `list_sort` 对 10 万个随机数的结果与参考实现一致，稳定排序另有专门用例；
//   ③ `xs = list_append(xs, v)` 的摊销已在 1.8 的 `test_list_append_contract` 里钉住；
//   ④ 100 万个键的 `Map` 每次操作的耗时 —— 那是 2.9 的性能预算该管的事，
//      这里只钉住「插入与查找在大规模下给出正确结果」，不做计时（CI 上计时不可信）。
//
// `List<T>` 的堆类型用测试解析器的表项：0 = `List<Int>`、1 = `List<Text>`。

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "../runtime/collections.h"
#include "../runtime/list_ops.h"
#include "runtime_test_types.h"
#include "../runtime/memory.h"

namespace {

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}

const uint32_t kIntListHeap = THESIS_FIRST_DYNAMIC_HEAP + 0;
const uint32_t kTextListHeap = THESIS_FIRST_DYNAMIC_HEAP + 1;

void *intList(const std::vector<int64_t> &values) {
  void *list = thesis_list_alloc(kIntListHeap, static_cast<int64_t>(values.size()), 8);
  if (values.empty()) return list;
  std::memcpy(reinterpret_cast<char *>(list) + sizeof(ThesisListPayload), values.data(),
              values.size() * sizeof(int64_t));
  static_cast<ThesisListPayload *>(list)->count = static_cast<int64_t>(values.size());
  return list;
}

std::vector<int64_t> intListOf(const void *list) {
  const auto *payload = static_cast<const ThesisListPayload *>(list);
  const auto *data = reinterpret_cast<const int64_t *>(
      static_cast<const char *>(list) + sizeof(ThesisListPayload));
  return std::vector<int64_t>(data, data + payload->count);
}

void *textList(const std::vector<std::string> &values) {
  void *list = thesis_list_alloc(kTextListHeap, static_cast<int64_t>(values.size()), 8);
  if (values.empty()) return list;
  auto **slots = reinterpret_cast<void **>(static_cast<char *>(list) + sizeof(ThesisListPayload));
  for (size_t i = 0; i < values.size(); ++i) {
    slots[i] = thesis_text_from_utf8(values[i].data(), static_cast<int64_t>(values[i].size()));
    static_cast<ThesisListPayload *>(list)->count = static_cast<int64_t>(i + 1);
  }
  return list;
}

std::vector<std::string> textListOf(const void *list) {
  const auto *payload = static_cast<const ThesisListPayload *>(list);
  const auto *slots = reinterpret_cast<void *const *>(
      static_cast<const char *>(list) + sizeof(ThesisListPayload));
  std::vector<std::string> out;
  for (int64_t i = 0; i < payload->count; ++i)
    out.emplace_back(thesis_text_data(slots[i]),
                     static_cast<size_t>(thesis_text_byte_length(slots[i])));
  return out;
}

struct Owner {
  void *payload;
  explicit Owner(void *p) : payload(p) {}
  ~Owner() { thesis_release(payload); }
  Owner(const Owner &) = delete;
  Owner &operator=(const Owner &) = delete;
};

/// `list_has` 要的相等函数：`int64_t (const void*, const void*)`，两个参数是元素地址。
int64_t intEqual(const void *a, const void *b) {
  int64_t x = 0, y = 0;
  std::memcpy(&x, a, sizeof x);
  std::memcpy(&y, b, sizeof y);
  return x == y ? 1 : 0;
}

/// `list_sort_by` 要的比较函数：按 `key % 3` 排。
int32_t modThreeCompare(const void *a, const void *b, void *) {
  int64_t x = 0, y = 0;
  std::memcpy(&x, a, sizeof x);
  std::memcpy(&y, b, sizeof y);
  const int64_t kx = ((x % 3) + 3) % 3, ky = ((y % 3) + 3) % 3;
  return kx < ky ? -1 : kx > ky ? 1 : 0;
}

void testSliceAndConcat() {
  {
    Owner xs(intList({1, 2, 3, 4}));
    Owner sliced(thesis_list_slice(xs.payload, 1, 3, kIntListHeap, 8));
    check(intListOf(sliced.payload) == std::vector<int64_t>({2, 3}), "slice middle");
    Owner clamped(thesis_list_slice(xs.payload, -5, 100, kIntListHeap, 8));
    check(intListOf(clamped.payload) == std::vector<int64_t>({1, 2, 3, 4}), "slice clamps");
    Owner reversed(thesis_list_slice(xs.payload, 3, 1, kIntListHeap, 8));
    check(intListOf(reversed.payload).empty(), "slice from > to is empty");
    Owner empty(thesis_list_slice(xs.payload, 0, 0, kIntListHeap, 8));
    check(intListOf(empty.payload).empty(), "slice of nothing is the permanent empty list");
    Owner both(intList({3, 4}));
    Owner joined(thesis_list_concat(xs.payload, both.payload, kIntListHeap, 8));
    check(intListOf(joined.payload) == std::vector<int64_t>({1, 2, 3, 4, 3, 4}), "concat");
  }
  {
    Owner texts(textList({"a", "b", "c"}));
    Owner reversed(thesis_list_reverse(texts.payload, kTextListHeap, 8));
    check(textListOf(reversed.payload) == std::vector<std::string>({"c", "b", "a"}), "reverse text");
    Owner again(thesis_list_reverse(reversed.payload, kTextListHeap, 8));
    check(textListOf(again.payload) == std::vector<std::string>({"a", "b", "c"}),
          "reverse twice is the identity");
  }
}

void testHas() {
  Owner xs(intList({1, 2, 3}));
  int64_t two = 2, four = 4;
  check(thesis_list_has(xs.payload, &two, 8, reinterpret_cast<void *>(&intEqual)) == 1,
        "has finds a present value");
  check(thesis_list_has(xs.payload, &four, 8, reinterpret_cast<void *>(&intEqual)) == 0,
        "has rejects a missing value");
  Owner emptyList(intList({}));
  check(thesis_list_has(emptyList.payload, &two, 8, reinterpret_cast<void *>(&intEqual)) == 0,
        "has on an empty list");
}

void testSortMatchesReference() {
  // 标准②：10 万个伪随机数，结果必须和参考实现（std::stable_sort）逐项一致。
  std::mt19937_64 rng(0xC0FFEEULL);
  std::uniform_int_distribution<int64_t> spread(-1000000, 1000000);
  std::vector<int64_t> values(100000);
  for (auto &v : values) v = spread(rng);
  auto reference = values;
  std::stable_sort(reference.begin(), reference.end());
  Owner list(intList(values));
  Owner sorted(thesis_list_sort(list.payload, 0, kIntListHeap, 8));
  check(intListOf(sorted.payload) == reference, "sorting 100k random ints matches stable_sort");
}

void testSortIsStable() {
  // 稳定排序：按 `% 3` 分组后，组内必须保持原来的先后。
  std::vector<int64_t> values;
  for (int64_t i = 0; i < 20000; ++i) values.push_back(i);
  std::vector<int64_t> reference = values;
  std::stable_sort(reference.begin(), reference.end(), [](int64_t a, int64_t b) {
    return ((a % 3) + 3) % 3 < ((b % 3) + 3) % 3;
  });
  Owner list(intList(values));
  Owner sorted(thesis_list_sort_by(list.payload, reinterpret_cast<void *>(&modThreeCompare), nullptr,
                                   kIntListHeap, 8));
  check(intListOf(sorted.payload) == reference, "sort_by is stable on 20k keys");
}

void testSortText() {
  Owner texts(textList({"b", "a", "c"}));
  Owner sorted(thesis_list_sort(texts.payload, 2, kTextListHeap, 8));
  check(textListOf(sorted.payload) == std::vector<std::string>({"a", "b", "c"}), "sort text");
  // 空列表与单元素是边界。
  Owner one(textList({"x"}));
  Owner sortedOne(thesis_list_sort(one.payload, 2, kTextListHeap, 8));
  check(textListOf(sortedOne.payload) == std::vector<std::string>({"x"}), "sort one element");
}

void testMapProjectionOrder() {
  static const ThesisValueType ints{sizeof(int64_t), intEqual, nullptr, nullptr, nullptr, nullptr, nullptr};
  const ThesisCollectionDesc desc{THESIS_HEAP_COLLECTION, &ints, &ints, 0, THESIS_KEY_WORD};
  Owner map(thesis_collection_new_typed(&desc));
  auto keys = [&] { return thesis_map_keys(map.payload, kIntListHeap, sizeof(int64_t)); };
  auto values = [&] { return thesis_map_values(map.payload, kIntListHeap, sizeof(int64_t)); };
  check(keys() == thesis_empty_list() && values() == thesis_empty_list(), "empty Map projects to permanent List");

  const std::vector<int64_t> order{20, -1, 42, 3, 77, 17, 91, 5, 21, 12, 11, 7, 30, 45, 46, 51, 62};
  for (int64_t key : order) {
    int64_t value = key * 2;
    map.payload = thesis_collection_update_take(map.payload, 0, &key, &value);
  }
  {
    Owner projected(keys());
    check(intListOf(projected.payload) == order, "dense Map keys keep insertion order");
    Owner projectedValues(values());
    auto expected = order;
    for (auto &value : expected) value *= 2;
    check(intListOf(projectedValues.payload) == expected, "dense Map values match their keys");
    const auto &header = *static_cast<const ThesisListPayload *>(projected.payload);
    check(header.count == header.capacity, "projection allocates exact List capacity");
  }

  // Leave tombstones at the front, in the middle and at the end of the entry
  // array. Appending reinserts one removed key at the end, not in its old slot.
  for (int64_t key : {20, 77, 45, 62})
    map.payload = thesis_collection_update_take(map.payload, 2, &key, nullptr);
  int64_t key = 3, value = -6;
  map.payload = thesis_collection_update_take(map.payload, 0, &key, &value);
  key = 20; value = 100;
  map.payload = thesis_collection_update_take(map.payload, 0, &key, &value);
  key = 62; value = 124;
  map.payload = thesis_collection_update_take(map.payload, 0, &key, &value);
  map.payload = thesis_collection_update_take(map.payload, 2, &key, nullptr);
  Owner projected(keys()), projectedValues(values());
  check(intListOf(projected.payload) == std::vector<int64_t>({-1, 42, 3, 17, 91, 5, 21, 12, 11, 7, 30, 46, 51, 20}),
        "sparse Map keys skip tombstones; reinsertions append");
  check(intListOf(projectedValues.payload) == std::vector<int64_t>({-2, 84, -6, 34, 182, 10, 42, 24, 22, 14, 60, 92, 102, 100}),
        "sparse Map values follow key order; overwrites keep their position");
}

void testMapProjectionOwnership() {
  using runtime_test::OptionText;
  static const ThesisValueType texts{sizeof(void *), [](const void *a, const void *b) -> int64_t {
      return thesis_text_equal(*static_cast<void *const *>(a), *static_cast<void *const *>(b));
    }, runtime_test::pointerRetain, runtime_test::pointerRelease, nullptr,
    runtime_test::pointerVisit, nullptr};
  static const ThesisValueType options{sizeof(OptionText), nullptr, runtime_test::optionRetain,
    runtime_test::optionRelease, nullptr, runtime_test::optionVisit, nullptr};
  const ThesisCollectionDesc desc{THESIS_HEAP_COLLECTION, &texts, &options, 0, THESIS_KEY_TEXT};
  Owner map(thesis_collection_new_typed(&desc));
  Owner first(thesis_text_from_utf8("first", 5)), removed(thesis_text_from_utf8("removed", 7)),
        last(thesis_text_from_utf8("last", 4)), child(thesis_text_from_utf8("shared child", 12));
  const OptionText some{1, child.payload}, none{0, reinterpret_cast<void *>(uintptr_t{1})};
  map.payload = thesis_collection_update_take(map.payload, 0, &first.payload, &some);
  map.payload = thesis_collection_update_take(map.payload, 0, &removed.payload, &some);
  map.payload = thesis_collection_update_take(map.payload, 0, &last.payload, &none);
  map.payload = thesis_collection_update_take(map.payload, 2, &removed.payload, nullptr);
  thesis_drain();
  {
    Owner keys(thesis_map_keys(map.payload, kTextListHeap, sizeof(void *)));
    Owner values(thesis_map_values(map.payload, runtime_test::LIST_OPTION_TEXT, sizeof(OptionText)));
    check(runtime_test::header(first.payload).refs == 3 && runtime_test::header(last.payload).refs == 3 &&
              runtime_test::header(removed.payload).refs == 1 && runtime_test::header(child.payload).refs == 3,
          "projection retains each live managed edge exactly once, never tombstones");
    thesis_release(map.payload);
    map.payload = nullptr;
    thesis_drain();
    check(textListOf(keys.payload) == std::vector<std::string>({"first", "last"}),
          "projected Text keys survive destruction of their Map");
    const auto *items = runtime_test::data<OptionText>(values.payload);
    check(static_cast<const ThesisListPayload *>(values.payload)->count == 2 &&
              items[0].present == 1 && items[0].text == child.payload && items[1].present == 0,
          "managed aggregate projection preserves bytes and ignores inactive references");
    check(runtime_test::header(child.payload).refs == 2, "projected aggregate owns its active child");
  }
  thesis_drain();
  check(runtime_test::header(child.payload).refs == 1 && runtime_test::header(first.payload).refs == 1 &&
            runtime_test::header(last.payload).refs == 1,
        "destroying projected Lists releases their managed edges exactly once");
}

}  // namespace

int testListRuntime() {
  thesis_drain();
  testSliceAndConcat();
  testHas();
  testSortMatchesReference();
  testSortIsStable();
  testSortText();
  testMapProjectionOrder();
  testMapProjectionOwnership();
  thesis_drain();
  return failures ? 1 : 0;
}
