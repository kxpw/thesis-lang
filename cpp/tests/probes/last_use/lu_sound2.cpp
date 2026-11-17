// 健全性探针：只跳过 retain、但不把调用方绑定标记为 moved-out 会怎样。
// 两个分支各测一次，用 live_objects 判断「调用方对象是否已被释放」。
// 不读已释放内存，所以能在非 ASan 下跑出可复现的结论。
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

// 分支 1：容量富余 -> unique 快路，不 release，返回同一块缓冲。
// 后果：调用方绑定与返回值共用一个 refs==1 的对象（两个逻辑所有者，一份引用）。
static void aliasBranch() {
  const int64_t base = thesis_live_objects();
  void *caller = thesis_list_alloc(256, 8, sizeof(int64_t));  // count=0 capacity=8 refs=1
  int64_t v = 42;
  const int32_t before = refsOf(caller);
  void *out = thesis_list_append_take(caller, 256, sizeof(int64_t), &v);
  std::printf("[分支1 容量富余] 追加前 refs=%d -> 追加后 refs=%d，out %s caller\n", before,
              refsOf(caller), out == caller ? "==" : "!=");
  std::printf("[分支1] live_objects %lld（基线 %lld）=> %s\n",
              (long long)thesis_live_objects(), (long long)base,
              thesis_live_objects() == base ? "对象仍在，未被提前释放" : "对象已被释放");
  std::printf("[分支1] 但 refs==1 却有两个逻辑所有者（调用方绑定 + 返回值）：\n");
  std::printf("[分支1] 任一方的 release 都会把对象释放掉，另一方随即悬空。\n");

  // 只放一份：模拟「两方各自 release」的第一次。
  thesis_release(caller);
  std::printf("[分支1] 第一次 release 后 live_objects=%lld => %s\n",
              (long long)thesis_live_objects(),
              thesis_live_objects() < base ? "对象已消失：第二次 release 即双重释放" : "仍在");
  thesis_drain();
}

// 分支 2：容量不足 -> 增长路径，growList 内 thesis_release(owned)。
// 后果：refs 1->0，调用方对象在 append 内部就被释放。
static void growBranch() {
  const int64_t base = thesis_live_objects();
  void *caller = thesis_empty_list();
  int64_t v = 1;
  caller = thesis_list_append_take(caller, 256, sizeof(int64_t), &v);  // count=1 cap=1 refs=1
  const int64_t withCaller = thesis_live_objects();
  const int32_t before = refsOf(caller);

  void *out = thesis_list_append_take(caller, 256, sizeof(int64_t), &v);  // count=2 > cap=1
  std::printf("[分支2 容量不足] 追加前 refs=%d，out %s caller\n", before,
              out == caller ? "==" : "!=");
  std::printf("[分支2] 追加后 live_objects %lld（追加前 %lld）=> 调用方对象%s\n",
              (long long)thesis_live_objects(), (long long)withCaller,
              thesis_live_objects() < withCaller ? "已被 growList 释放（提前释放）" : "仍在");
  std::printf("[分支2] 调用方绑定因此悬空。\n");
  thesis_release(out);
  thesis_drain();
  std::printf("[分支2] 收尾 live_objects=%lld（基线 %lld）\n",
              (long long)thesis_live_objects(), (long long)base);
}

int main() {
  std::printf("=== 只跳过 retain、不标记 moved-out 的两个危险分支 ===\n\n");
  aliasBranch();
  std::printf("\n");
  growBranch();
  return 0;
}
