// 健全性探针：模拟「只跳过 retain、但不标记调用方 moved-out」。
// 这正是设计稿最初设想的做法。目标是看它是否释放/别名化调用方仍持有的对象。
#include "memory.h"
#include "collections.h"

#include <cstdio>
#include <cstdlib>
#include <cstdint>

namespace {
uint64_t intListSize(const void *payload) {
  const auto *list = static_cast<const ThesisListPayload *>(payload);
  if (list->count < 0 || list->capacity < list->count) std::abort();
  return 16 + static_cast<uint64_t>(list->capacity) * sizeof(int64_t);
}
const ThesisHeapTypeInfo kIntList{0, &intListSize, nullptr, nullptr};
}  // namespace

extern "C" const ThesisHeapTypeInfo *thesis_type_info(uint32_t id) noexcept {
  if (id == 256) return &kIntList;
  return nullptr;
}

static int32_t refsOf(const void *payload) {
  auto *h = reinterpret_cast<const ThesisHeader *>(
      static_cast<const char *>(payload) - sizeof(ThesisHeader));
  return h->refs;
}

// 情形 1：容量够 —— growList 走 unique 快路，不 release，返回同一块。
static void aliasCase() {
  void *caller = thesis_empty_list();
  int64_t v = 0;
  caller = thesis_list_append_take(caller, 256, sizeof(int64_t), &v);  // count=1, capacity=1
  // 让它有富余容量：再追加一次使 capacity=2，count=2 -> 满。用一个 set 之类不行，
  // 所以直接造一个容量大于 count 的：追加 1 次后 capacity=1；追加 2 次 capacity=2,count=2。
  // growList 的策略是 doubling，count==capacity 时必扩容。故用 set 不改变 capacity。
  // 改走「capacity 富余」的构造：先追加到 count=1（cap=1），无法富余。
  // 因此这里再造：append 到 count=3（cap=4），再 release 不了元素，只能看有无富余。
  // 直接构造：分配 capacity=8 的空表。
  void *spare = thesis_list_alloc(256, 8, sizeof(int64_t));
  std::printf("[别名] spare: refs=%d count=%lld capacity=%lld\n", refsOf(spare),
              (long long)static_cast<ThesisListPayload *>(spare)->count,
              (long long)static_cast<ThesisListPayload *>(spare)->capacity);

  const int32_t before = refsOf(spare);
  void *out = thesis_list_append_take(spare, 256, sizeof(int64_t), &v);
  std::printf("[别名] 追加前 refs=%d，追加后 spare refs=%d，out %s spare\n", before,
              refsOf(spare), out == spare ? "==" : "!=");

  if (out == spare) {
    std::printf("[别名] 调用方仍持有 spare，返回值 out 与它同一块，但 refs=%d 只有一份。\n",
                refsOf(spare));
    std::printf("[别名] 逻辑持有者 = 调用方绑定 + 返回值 = 2 个，引用只有 1 份。\n");
    // 调用方作用域退出：
    thesis_release(spare);
    std::printf("[别名] 调用方 release 后 refs=%d（对象已入队释放）\n", refsOf(spare));
    // 此时 out 已悬空，读它就是 use-after-free —— 这里只报告，不真读。
    std::printf("[别名] out 现在指向已释放对象：再用即 use-after-free。\n");
    thesis_drain();
  } else {
    thesis_release(spare);
    thesis_release(out);
  }
  thesis_release(caller);
  thesis_drain();
}

// 情形 2：容量不足 —— growList 分配新块并 thesis_release(owned)，直接释放调用方对象。
static void growCase() {
  void *caller = thesis_empty_list();
  int64_t v = 0;
  caller = thesis_list_append_take(caller, 256, sizeof(int64_t), &v);  // count=1, capacity=1
  std::printf("[扩容] caller: refs=%d count=%lld capacity=%lld\n", refsOf(caller),
              (long long)static_cast<ThesisListPayload *>(caller)->count,
              (long long)static_cast<ThesisListPayload *>(caller)->capacity);

  const int32_t before = refsOf(caller);
  void *out = thesis_list_append_take(caller, 256, sizeof(int64_t), &v);  // count=2 > cap=1
  std::printf("[扩容] 追加前 refs=%d，out %s caller\n", before, out == caller ? "==" : "!=");
  // caller 已在 growList 内被 release（refs 1 -> 0）。不要再碰 caller。
  std::printf("[扩容] growList 内的 thesis_release(owned) 已把调用方对象释放掉。\n");
  std::printf("[扩容] 调用方绑定因此悬空：last-use 若不标记 moved-out，这里就是提前释放。\n");
  thesis_release(out);
  thesis_drain();
}

int main() {
  std::printf("=== 情形 1：容量富余，unique 快路（不 release，但返回同一块）===\n");
  aliasCase();
  std::printf("\n=== 情形 2：容量不足，增长路径（在 growList 内 release 入参）===\n");
  growCase();
  std::printf("\n最终 live_objects=%lld\n", (long long)thesis_live_objects());
  return 0;
}
