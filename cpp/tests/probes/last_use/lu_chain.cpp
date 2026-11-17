// 探针 5：精确复刻 json.ths 的三帧链，量化「只改一处」是否够。
//   array_separator: let kept = list_append(acc, value)      ← take(acc) 认领点
//   array_items(..., kept) 递归                              ← emitArgument(kept) 认领点
//   array_items 把 acc 无 retain 地透传给 array_separator     ← IR 3393 实证无 retain
// 记账：进入 append 时 refs = 1(绑定) + nClaims。
//       拷贝路径下 append 消费一份，之后释放 nClaims 次让旧对象归零，绑定改指新对象。
#include "memory.h"
#include "collections.h"

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <initializer_list>

namespace {
uint64_t intListSize(const void *payload) {
  const auto *list = static_cast<const ThesisListPayload *>(payload);
  if (list->count < 0 || list->capacity < list->count) std::abort();
  return 16 + static_cast<uint64_t>(list->capacity) * sizeof(int64_t);
}
const ThesisHeapTypeInfo kIntList{0, &intListSize, nullptr, nullptr};
int32_t refsOf(const void *payload) {
  auto *h = reinterpret_cast<const ThesisHeader *>(
      static_cast<const char *>(payload) - sizeof(ThesisHeader));
  return h->refs;
}
}  // namespace

extern "C" const ThesisHeapTypeInfo *thesis_type_info(uint32_t id) noexcept {
  if (id == 256) return &kIntList;
  return nullptr;
}

static void run(const char *label, int claims, long long n) {
  thesis_collection_reset_copy_stats();
  const int64_t base = thesis_live_objects();
  void *binding = thesis_empty_list();  // 外层绑定：唯一所有者
  int32_t peak = 0;

  for (long long i = 0; i < n; ++i) {
    for (int c = 0; c < claims; ++c) thesis_retain(binding);
    const int32_t at = refsOf(binding);
    if (at > peak) peak = at;

    void *out = thesis_list_append_take(binding, 256, sizeof(int64_t), &i);

    for (int c = 0; c < claims; ++c) thesis_release(binding);  // 拷贝路径：旧对象归零
    binding = out;
  }
  const long long copies = (long long)thesis_collection_copy_count();
  std::printf("%-30s n=%-5lld 追加时refs=%d 语义拷贝=%-6lld 均摊=%.2f live=%lld\n",
              label, n, peak, copies, n ? double(copies)/double(n) : 0.0,
              (long long)(thesis_live_objects() - base));
  thesis_release(binding);
  thesis_drain();
}

int main() {
  for (long long n : {100LL, 400LL, 1600LL, 6400LL}) {
    run("A 现状：take认领+emitArg认领(2)", 2, n);
    run("B 只改 take()：省1处(1)",          1, n);
    run("C 只改 emitArgument：省1处(1)",    1, n);
    run("D 两处都转移(0)",                  0, n);
    std::printf("\n");
  }
  return 0;
}
