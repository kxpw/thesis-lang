// 探针 6：两处认领都省掉（配置 D）之后，调用方的「可写 let 槽」还会不会在作用域退出时释放？
//   json.ths: let kept = list_append(acc, value)  ← 槽拥有所有权
//              then  array_items(..., kept)       ← 把所有权交给递归帧
//   若槽在帧退出时照常 release，而对象已被下帧消费/增长替换 -> 提前释放。
//   对比：movedOut=true 时槽被标记已移出，不释放。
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
int32_t refsOf(const void *p) {
  auto *h = reinterpret_cast<const ThesisHeader *>(
      static_cast<const char *>(p) - sizeof(ThesisHeader));
  return h->refs;
}
}  // namespace

extern "C" const ThesisHeapTypeInfo *thesis_type_info(uint32_t id) noexcept {
  if (id == 256) return &kIntList;
  return nullptr;
}

// 模拟「形参槽 + 可写 let 槽」的帧生命周期。capacity=1 强制走增长路径。
static void scene(const char *label, bool movedOut, long long n) {
  thesis_collection_reset_copy_stats();
  void *slot = thesis_list_alloc(256, 1, sizeof(int64_t));  // let kept = 小容量列表
  int64_t v0 = 0;
  slot = thesis_list_append_take(slot, 256, sizeof(int64_t), &v0);
  void *before = slot;
  std::printf("%-34s 转移前 slot refs=%d\n", label, refsOf(slot));

  for (long long i = 1; i < n; ++i) {
    // 递归帧：无 retain 地接收（配置 D），take() 也不 retain
    void *acc = slot;
    void *out = thesis_list_append_take(acc, 256, sizeof(int64_t), &i);
    if (out != before) {
      std::printf("%-34s 第%lld次增长：out != slot（旧缓冲已释放）\n", label, i);
      // 模拟发现所有权已移走：此后不能再碰旧 slot
      slot = out;
      if (!movedOut) {
        std::printf("%-34s   槽仍指向旧对象，帧退出时释放旧对象：\n", label);
        std::fflush(stdout);
        std::printf("%-34s   读旧 slot->count = %lld  <= ASan 拦住即提前释放\n",
                    label, (long long)static_cast<ThesisListPayload *>(before)->count);
      }
      break;
    }
    slot = out;
  }
  if (movedOut) {
    thesis_release(slot);
    thesis_drain();
    std::printf("%-34s 标记已移出：正常收尾 live=%lld\n", label, (long long)thesis_live_objects());
  }
}

int main() {
  scene("场景 1 movedOut=true（正确）", true, 4);
  scene("场景 2 movedOut=false（漏标记）", false, 4);
  return 0;
}
