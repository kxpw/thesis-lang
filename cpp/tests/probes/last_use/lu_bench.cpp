// 用真实 runtime 重放 IR 的引用链，度量「追加 n 次产生多少次语义拷贝」。
//
// A = 现状：调用方 emitArgument 为传参照 retain，被调方 take(acc) 再 retain。
//     追加发生时 refs = 3（外层唯一所有者 + 两份认领），永远走 copy 分支。
// C = 完整 last-use 转移：两处都不 retain，调用方交出所有权，追加时 refs = 1。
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

static void bench(const char *label, bool lastUse, int64_t n) {
  thesis_collection_reset_copy_stats();
  const int64_t base = thesis_live_objects();

  void *owner = thesis_empty_list();  // 唯一所有者（对应外层绑定那一份引用）
  int32_t peak = 0;
  for (int64_t i = 0; i < n; ++i) {
    if (!lastUse) {
      thesis_retain(owner);  // 调用方 emitArgument 的认领（IR: copy.value4）
      thesis_retain(owner);  // 被调方 take(acc) 的认领（IR: copy.value）
    }
    const int32_t at = refsOf(owner);
    if (at > peak) peak = at;

    void *out = thesis_list_append_take(owner, 256, sizeof(int64_t), &i);

    if (!lastUse) {
      // 进入时 refs = 1(owner) + 2(认领)。append 消费掉一份认领 -> refs = 2。
      thesis_release(owner);  // 另一份认领（copy.value4 的临时）退出
      thesis_release(owner);  // 旧对象的所有者那一帧退出（copy 路径下旧对象不再需要）
    }
    // last-use：所有权随返回值直接转移，无需任何 release。
    owner = out;
  }
  const int64_t copies = static_cast<int64_t>(thesis_collection_copy_count());
  std::printf("%-12s n=%-6lld 追加时峰值refs=%d  语义拷贝=%-6lld 每追加均摊=%.2f  count=%lld\n",
              label, (long long)n, peak, (long long)copies,
              static_cast<double>(copies) / static_cast<double>(n),
              (long long)static_cast<ThesisListPayload *>(owner)->count);

  thesis_release(owner);
  thesis_drain();
  if (thesis_live_objects() != base)
    std::printf("  !! 残留 live_objects=%lld\n", (long long)thesis_live_objects());
}

int main() {
  const int64_t ns[] = {100, 400, 1600, 6400};
  for (int64_t n : ns) bench("A 现状", false, n);
  std::printf("\n");
  for (int64_t n : ns) bench("C last-use", true, n);
  return 0;
}
