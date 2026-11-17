// 健全性探针：只跳过 retain、不把调用方绑定标记为 moved-out 会怎样。
// 用 ASan 直接验证「提前释放」与「双重释放」两个分支。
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

// 分支 1：容量富余 -> unique 快路，不 release，返回同一块缓冲 (out == caller)。
// 调用方绑定与返回值共用一个 refs==1 的对象 —— 一份引用，两个逻辑所有者。
static void aliasBranch() {
  void *caller = thesis_list_alloc(256, 8, sizeof(int64_t));  // count=0 capacity=8 refs=1
  int64_t v = 42;
  void *out = thesis_list_append_take(caller, 256, sizeof(int64_t), &v);
  std::printf("[分支1] 追加前 refs=1 -> 追加后 refs=%d，out %s caller\n", refsOf(caller),
              out == caller ? "==" : "!=");
  std::printf("[分支1] 调用方绑定与返回值是同一对象，refs 只有 1 —— 两个逻辑所有者共享一份引用。\n");

  // 模拟「调用方作用域退出」：放掉它以为拥有的那一份。
  thesis_release(caller);
  std::printf("[分支1] 调用方 release 后 live_objects=%lld（0 表示对象已释放）\n",
              (long long)thesis_live_objects());
  // 此刻 out 已悬空。读它 -> ASan 报 use-after-free。
  std::printf("[分支1] 接下来读 out->count，out 应已悬空：\n");
  std::fflush(stdout);
  std::printf("[分支1] out->count = %lld  <= 若这里被 ASan 拦住即为提前释放\n",
              (long long)static_cast<ThesisListPayload *>(out)->count);
  thesis_drain();
}

// 分支 2：容量不足 -> 增长路径，growList 内部 thesis_release(owned)。
// refs 1->0，调用方对象在 append 内部就被释放，调用方绑定悬空。
// 注意：新旧对象个数相同（新的 +1，旧的 -1），所以只能用读内存来证明。
static void growBranch() {
  void *caller = thesis_empty_list();
  int64_t v = 1;
  caller = thesis_list_append_take(caller, 256, sizeof(int64_t), &v);  // count=1 cap=1 refs=1
  void *out = thesis_list_append_take(caller, 256, sizeof(int64_t), &v);  // count=2 > cap=1
  std::printf("[分支2] 追加后 out %s caller\n", out == caller ? "==" : "!=");
  std::printf("[分支2] growList 内 thesis_release(owned) 把 caller 那唯一一份放掉了。\n");
  std::printf("[分支2] 接下来读 caller->count，caller 应已悬空：\n");
  std::fflush(stdout);
  std::printf("[分支2] caller->count = %lld  <= 若这里被 ASan 拦住即为提前释放\n",
              (long long)static_cast<ThesisListPayload *>(caller)->count);
  thesis_release(out);
  thesis_drain();
}

int main() {
  std::printf("=== 只跳过 retain、但不标记 moved-out 的两个危险分支 ===\n\n");
  growBranch();
  std::printf("\n--- 分支2 结束 ---\n");
  return 0;
}
