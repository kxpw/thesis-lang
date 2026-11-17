// 重放 emit 出来的 IR 引用链，数出 thesis_list_append_take 那一刻的 refs。
// 只用真实的 runtime，不模拟计数。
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

// callerArg : 调用方 array_items 传 kept 时 emitArgument 的认领 retain（copy.value4）
// calleeAcc : 被调方 array_separator take(acc) 的认领 retain（copy.value）
static void run(const char *label, bool callerArg, bool calleeAcc) {
  thesis_collection_reset_copy_stats();
  const int64_t base = thesis_live_objects();

  void *list = thesis_empty_list();
  int64_t v = 1;
  list = thesis_list_append_take(list, 256, sizeof(int64_t), &v);  // 长度 1 的 List<Int>
  int extra = 0;                                                   // 我额外认领了几份
  if (callerArg) { thesis_retain(list); ++extra; }
  if (calleeAcc) { thesis_retain(list); ++extra; }

  const int32_t atAppend = refsOf(list);
  void *out = thesis_list_append_take(list, 256, sizeof(int64_t), &v);
  const bool inPlace = out == list;
  const int32_t after = refsOf(list);
  std::printf("[%s] 追加前 refs=%d（外层1 + 认领%d）-> 追加后 refs=%d，%s\n", label,
              atAppend, extra, after,
              inPlace ? "原地长大，未 release 任何一份" : "copy 路径，release 掉一份");

  // 记账：append 消费掉恰好一份引用。
  //   copy 路径：refs = extra（= 剩余认领 extra-1 + 外层绑定 1）
  //   in-place ：refs = extra+1（什么都没消费）
  // 逻辑持有者：
  //   copy 路径：剩余认领 + 外层绑定                    = extra        -> 与 refs 相符
  //   in-place ：剩余认领 + 外层绑定 + 返回值（同一块）  = extra+2      -> 比 refs 少一个
  const int holds = inPlace ? extra + 2 : extra;
  if (inPlace) {
    std::printf("[%s] !! 返回对象与入参同一块缓冲，但 refs=%d 只够 %d 个持有者用，"
                "logical holders = %d\n", label, after, after, holds);
    std::printf("[%s] !! 外层绑定与返回值各 release 一次 -> 第 1 次就 refs=0 被释放，"
                "第 2 次是双重释放\n", label);
    int released = 0;
    while (refsOf(list) > 0 && released < 16) { thesis_release(list); ++released; }
    std::printf("[%s] 实际 release %d 次就归零（应有 %d 次）\n", label, released, holds);
  } else {
    thesis_release(list);            // 外层绑定退出作用域
    int released = 1;
    while (refsOf(list) > 0 && released < 16) { thesis_release(list); ++released; }
    thesis_release(out);
    std::printf("[%s] list release %d 次归零（持有者 %d 个），out 另计\n",
                label, released, holds);
  }
  thesis_drain();
  std::printf("[%s] live_objects %lld（基线 %lld）%s\n\n", label,
              (long long)thesis_live_objects(), (long long)base,
              thesis_live_objects() == base ? "OK" : "残留");
}

int main() {
  std::printf("=== A 现状（IR 实证）：两处认领都在 ===\n");
  run("A", true, true);
  std::printf("=== B 只做 acc 的 last-use：跳过 take() 的 retain ===\n");
  run("B", true, false);
  std::printf("=== C 两处都消：完整 last-use 转移 ===\n");
  run("C", false, false);
  return 0;
}
