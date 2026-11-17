// 探针 4：只按设计稿 §5「take() 是转移的唯一出口」改被调方，
// 即被调方不再认领，但调用方保持今天的「认领 + 调用后释放」。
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

int main() {
  const int64_t base = thesis_live_objects();
  void *owner = thesis_list_alloc(256, 8, sizeof(int64_t));  // count=0 cap=8 refs=1
  int64_t v = 7;

  // 调用方（emitArgument）：为传参照 retain 一份认领，并记为「调用后释放」。
  thesis_retain(owner);  // refs = 2
  std::printf("[只改被调方] 调用前 refs=%d（所有者 1 + 调用方认领 1）\n",
              [&] {
                auto *h = reinterpret_cast<const ThesisHeader *>(
                    static_cast<const char *>(owner) - sizeof(ThesisHeader));
                return h->refs;
              }());

  // 被调方（take() 跳过认领）：直接消费传进来的借用。
  void *out = thesis_list_append_take(owner, 256, sizeof(int64_t), &v);
  std::printf("[只改被调方] 追加后 out %s owner\n", out == owner ? "==" : "!=");

  // 调用方履行「调用后释放认领」。
  thesis_release(owner);
  std::printf("[只改被调方] 调用方释放认领后 live_objects=%lld（0 = 对象已释放）\n",
              (long long)thesis_live_objects());

  // 调用方的所有者绑定仍然活着，但它指向的对象已被上面两次消费之一释放。
  std::printf("[只改被调方] 接下来读 owner->count，owner 应已悬空：\n");
  std::fflush(stdout);
  std::printf("[只改被调方] owner->count = %lld  <= ASan 拦住即为提前释放\n",
              (long long)static_cast<ThesisListPayload *>(owner)->count);

  thesis_release(out);
  thesis_drain();
  std::printf("[只改被调方] 收尾 live=%lld 基线=%lld\n", (long long)thesis_live_objects(),
              (long long)base);
  return 0;
}
