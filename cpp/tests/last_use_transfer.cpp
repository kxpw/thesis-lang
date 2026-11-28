// 2.10「最后使用转移」的**端到端**验收：语义拷贝次数 + 安全性。
//
// 判据本身由 `tests/last_use.cpp` 单测；这里只回答「装上之后到底少拷了几次、
// 会不会双重释放」。分三块：
//
//   ① 运行期认领模拟：复现 `specs/last-use-design.md` §8.2 的 A/B/C/D 四行。
//      `claims` = 进入 append 时除绑定自己之外的额外引用数：
//        A 现状             claims=2 → refs 3 → 每次整表拷贝
//        B 只改 take()      claims=1 → refs 2 → 仍然每次整表拷贝（零收益）
//        C 只改 emitArgument claims=1 → refs 2 → 同上（零收益）
//        D 两处都转移        claims=0 → refs 1 → 0 次拷贝
//      这一块**直接量运行期**，不需要发射器：它钉死的是「少一个认领点就等于没做」
//      这条反证。半实现（B/C）的 1.00 次/追加必须由这里断言，因为真发射器里
//      没有「只装一半」的配置可切。
//
//   ② 发射器端到端（真 JIT）：同一段递归累加，只差一处读：
//        D 形状：`acc` 在 `list_append` 处是最后一次读 → 0 次拷贝；
//        A 形状：追加之后再读一次 `acc`（`len(acc)`）→ n-1 次，均摊 1.00。
//      两次运行都由程序自己用 `Result` 检查长度，长度不对就返回 1。
//
//   ③ 安全性（§8.3 的三个场景）：unique-fit（容量够、`out == 调用方`）、
//      unique-grow（`growList` 内部消费并释放旧缓冲）、assign-after-move
//      （槽已移出后 `emitAssign` 的 `dropValue(old)`）。三处一旦多释放一次，
//      `RuntimeTypeDomain` 析构时的 live 计数会不等并直接 abort；测试自己也
//      在每次运行后把 live 计数对回基线。
//
// 为什么用 `thesis_collection_copy_count()` 而不是秒表（§8.1）：bug 的定义是
// 「每次追加都拷整表」，不是「慢」。计数与机器无关、噪声为零；秒数验收依赖
// 2.8 的 `thesis build`，不在本包。
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

#include "thesis/emit.h"
#include "thesis/error.h"
#include "thesis/jit.h"
#include "thesis/run.h"
#include "thesis/runtime_types_host.h"
#include "thesis/types.h"

#include "../runtime/collections.h"
#include "../runtime/memory.h"

namespace {

int failures = 0;
int cases = 0;
std::string label;

void require(bool condition, const std::string &message) {
  if (!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL %s: %s\n", label.c_str(), message.c_str());
  }
}

// 运行期认领模拟用的 Int List 类型表。`visit` 为空：Int 元素不拥有引用。
uint64_t intListSize(const void *payload) {
  const auto *list = static_cast<const ThesisListPayload *>(payload);
  if (list->count < 0 || list->capacity < list->count) std::abort();
  return 16 + static_cast<uint64_t>(list->capacity) * sizeof(int64_t);
}
const ThesisHeapTypeInfo kIntList{0, &intListSize, nullptr, nullptr};
const ThesisHeapTypeInfo *const kClaimEntries[]{&kIntList};
const ThesisModuleTypes kClaimTypes{THESIS_MEMORY_ABI_VERSION, THESIS_FIRST_DYNAMIC_HEAP, 1, 0,
                                    kClaimEntries};

int32_t refsOf(const void *payload) {
  const auto *header = reinterpret_cast<const ThesisHeader *>(
      static_cast<const char *>(payload) - sizeof(ThesisHeader));
  return header->refs;
}

// ---------------------------------------------------------------- ①

struct ClaimRow {
  const char *name;
  int claims;
  int refs;
};

/// 复现 §8.2：进入 append 时的 refs 与 n 次追加的语义拷贝次数。
void claimTable() {
  const ClaimRow rows[] = {
      {"A 现状：take() + emitArgument 都认领", 2, 3},
      {"B 只改 take()：少一处认领", 1, 2},
      {"C 只改 emitArgument：少一处认领", 1, 2},
      {"D 两处都转移 + 槽标记移出", 0, 1},
  };
  std::printf("§8.2 运行期认领模拟（claims = 除绑定自己之外的额外引用）\n");
  for (long long n : {100LL, 400LL, 1600LL, 6400LL}) {
    for (const ClaimRow &row : rows) {
      ++cases;
      label = std::string("认领模拟 ") + row.name;
      const auto objects = thesis_live_objects();
      const auto bytes = thesis_live_bytes();
      thesis_collection_reset_copy_stats();
      void *binding = thesis_empty_list();  // 永久空表：不拥有引用
      int32_t peak = 0;
      for (long long i = 0; i < n; ++i) {
        for (int c = 0; c < row.claims; ++c) thesis_retain(binding);
        peak = std::max(peak, refsOf(binding));
        void *out =
            thesis_list_append_take(binding, THESIS_FIRST_DYNAMIC_HEAP, sizeof(int64_t), &i);
        for (int c = 0; c < row.claims; ++c) thesis_release(binding);
        binding = out;
      }
      const long long copies = thesis_collection_copy_count();
      // 第一次追加来自永久空表，按定义不是「已有值的拷贝」，所以是 n-1。
      const long long expected = row.claims == 0 ? 0 : n - 1;
      std::printf("  %-34s n=%-5lld refs=%d 拷贝=%-6lld 均摊=%.2f\n", row.name, n, peak, copies,
                  n ? double(copies) / double(n) : 0.0);
      require(peak == row.refs, "进入 append 时的引用数与认领数一致");
      require(copies == expected, "语义拷贝次数符合 §8.2");
      require(thesis_is_unique(binding) == 1, "追加结束后仍只有一个所有者");
      thesis_release(binding);
      thesis_drain();
      require(thesis_live_objects() == objects && thesis_live_bytes() == bytes,
              "认领模拟后内存回到基线");
    }
  }
  std::printf("\n");
}

// ---------------------------------------------------------------- ②

struct Unit {
  std::unique_ptr<llvm::LLVMContext> context = std::make_unique<llvm::LLVMContext>();
  std::unique_ptr<llvm::Module> module;
};

Unit compile(const std::string &source) {
  auto front = thesis::compileFrontend(source, "last-use-transfer.ths");
  auto typed = thesis::inferTypes(front.program, /*requireExhaustive=*/true);
  Unit unit;
  unit.module = std::make_unique<llvm::Module>("last-use-transfer", *unit.context);
  thesis::emitProgram(front.program, typed, {}, *unit.module);
  return unit;
}

/// JIT 跑一遍程序；`copies` 收本次运行的语义拷贝次数。
int runProgram(const std::string &source, int64_t *copies) {
  auto unit = compile(source);
  thesis_collection_reset_copy_stats();
  thesis::JitSession session;
  const int code = session.runModule(std::move(unit.context), std::move(unit.module));
  if (copies) *copies = thesis_collection_copy_count();
  return code;
}

// D 形状：`acc` 在 `list_append(acc, i)` 处是这条路径上的最后一次读，
// 于是 `take()` 认领点、`emitArgument` 认领点、槽的移出标记三处同时生效。
// 形状照抄 json.ths 的 `array_items` / `array_separator` 两帧链：追加在
// `*_step` 的 prelude 里，递归在子句里，`acc` 只在 prelude 那一次被读。
const char *kFullTransfer = R"ths(enum GrowError
  WrongLength

fn grow(acc: List<Int>, i: Int, n: Int) -> List<Int>
  intent "到达上限就收尾，否则交给 grow_step。"
  when i >= n → acc
  otherwise → grow_step(acc, i, n)

fn grow_step(acc: List<Int>, i: Int, n: Int) -> List<Int>
  intent "追加一个元素，再把新列表交给下一次递归。"
  let kept: List<Int> = list_append(acc, i)
  otherwise → grow(kept, i + 1, n)

fn main() -> Result<Unit, GrowError>
  intent "D 形状：每次追加都接过唯一所有权，整表拷贝 0 次。"
  let result: List<Int> = grow([], 0, 400)
  otherwise → when len(result) == 400 → Ok(()) otherwise → Err(GrowError.WrongLength)
)ths";

// A 形状：与 D 只差 `len(acc)` —— 它在追加之后又读一次 `acc`，所以
// `list_append` 的源不是最后一次读，两个认领点都保持原样（refs=3）。
const char *kHalfTransfer = R"ths(enum GrowError
  WrongLength

fn grow_a(acc: List<Int>, i: Int, n: Int) -> List<Int>
  intent "到达上限就收尾，否则交给 grow_a_step。"
  when i >= n → acc
  otherwise → grow_a_step(acc, i, n)

fn grow_a_step(acc: List<Int>, i: Int, n: Int) -> List<Int>
  intent "追加 len(acc)；这次读发生在追加之后，打断了最后一次使用。"
  let kept: List<Int> = list_append(acc, len(acc))
  otherwise → grow_a(kept, i + 1, n)

fn main() -> Result<Unit, GrowError>
  intent "A 形状：仍有两个认领点，每次追加都拷整表。"
  let result: List<Int> = grow_a([], 0, 400)
  otherwise → when len(result) == 400 → Ok(()) otherwise → Err(GrowError.WrongLength)
)ths";

// assign-after-move：`acc = list_append(acc, i)` 让右值先交出槽里的那一份，
// `emitAssign` 之后才 load 「旧值」，看到的必须是空槽（dropValue 空操作）。
const char *kAssignAfterMove = R"ths(enum FillError
  WrongLength

fn fill(n: Int) -> List<Int>
  intent "循环里自更新；右值先交出槽里的引用，赋值再看到空槽。"
  let acc: List<Int> = []
  let i: Int = 0
  while i < n
    acc = list_append(acc, i)
    i = i + 1
  otherwise → acc

fn main() -> Result<Unit, FillError>
  intent "环境形状（json.ths 的 while）：唯一所有权自更新，0 次整表拷贝。"
  let result: List<Int> = fill(400)
  otherwise → when len(result) == 400 → Ok(()) otherwise → Err(FillError.WrongLength)
)ths";

// ---------------------------------------------------------------- ③

/// §8.3 三个场景的**安全配置**。
///
/// 反向配置（不标记移出）会多释放一次，ASan 下已经在
/// `tests/probes/last_use/lu_sound3.cpp` 与 `lu_chain2.cpp` 里钉死；这里只跑
/// 正面配置，断言每一步结束时仍然只有一个所有者、live 计数回基线。
void safeTriple() {
  const auto objects = thesis_live_objects();
  const auto bytes = thesis_live_bytes();
  thesis_collection_reset_copy_stats();

  // 场景 1：unique-fit。容量富余 → 返回同一块缓冲，引用数不变。
  {
    label = "安全 1：unique-fit";
    ++cases;
    void *owned = thesis_list_alloc(THESIS_FIRST_DYNAMIC_HEAP, 8, sizeof(int64_t));
    require(refsOf(owned) == 1, "刚分配的列表 refs == 1");
    int64_t value = 7;
    void *out = thesis_list_append_take(owned, THESIS_FIRST_DYNAMIC_HEAP, sizeof(int64_t), &value);
    require(out == owned, "容量够时返回同一块缓冲（调用方指针）");
    require(thesis_is_unique(out) == 1, "unique-fit 之后仍然只有一个所有者");
    // 转移：这一份就是返回值的那一份。再释放旧指针就是双重释放。
    thesis_release(out);
  }
  thesis_drain();
  require(thesis_live_objects() == objects && thesis_live_bytes() == bytes,
          "unique-fit 释放一次后回到基线");

  // 场景 2：unique-grow。增长路径在 growList 内部消费并释放旧缓冲，
  // 调用方不能再碰旧指针；返回值是唯一所有者。
  {
    label = "安全 2：unique-grow";
    ++cases;
    int64_t value = 1;
    void *small = thesis_empty_list();
    small = thesis_list_append_take(small, THESIS_FIRST_DYNAMIC_HEAP, sizeof(int64_t), &value);
    require(thesis_is_unique(small) == 1, "第一次追加后唯一");
    const int64_t capacityBefore = static_cast<const ThesisListPayload *>(small)->capacity;
    void *grown =
        thesis_list_append_take(small, THESIS_FIRST_DYNAMIC_HEAP, sizeof(int64_t), &value);
    // 增长走 `thesis_realloc_uniquely_owned`：glibc 的 realloc 在能就地扩展时
    // **原地返回同一个地址**（Windows 那边会换块），所以「指针变了」不是增长的
    // 定义，也不是任何语义要求。能钉的是：容量不够时容量真的变大、长度对、
    // 依旧唯一；旧缓冲是否被正确消费由后面「回到基线」的那条 live 计数兜底。
    const auto *payload = static_cast<const ThesisListPayload *>(grown);
    require(payload->capacity > capacityBefore, "容量不足时扩了容量");
    require(payload->count == 2, "unique-grow 之后长度是 2");
    require(thesis_is_unique(grown) == 1, "unique-grow 之后只有一个所有者");
    thesis_release(grown);
  }
  thesis_drain();
  require(thesis_live_objects() == objects && thesis_live_bytes() == bytes,
          "unique-grow 释放一次后回到基线");

  // 场景 3：assign-after-move。槽被清空后释放空指针必须是空操作。
  {
    label = "安全 3：assign-after-move";
    ++cases;
    thesis_release(nullptr);
    require(thesis_live_objects() == objects, "释放空槽不改变 live 计数");
  }
}

void floatArraySelfUpdate() {
  label = "FloatArray while 自更新";
  ++cases;
  const char *source = R"ths(enum UpdateError
  WrongValues

fn main() -> Result<Unit, UpdateError>
  intent "独占数组连续原地写；下标和值都能读取赋值前的数组。"
  let xs = floatarray_new(400, 0.0)
  let i = 0
  while i < len(xs)
    xs = floatarray_set(xs, len(xs) - 400 + i, float_from_int(len(xs) - 398))
    i = i + 1
  xs = floatarray_set(xs, len(xs), 99.0)
  otherwise → when floatarray_sum(xs) == 800.0 → Ok(()) otherwise → Err(UpdateError.WrongValues)
)ths";
  const auto objects = thesis_live_objects();
  const auto bytes = thesis_live_bytes();
  auto before = thesis_total_allocations();
  require(runProgram(source, nullptr) == 0, "自更新及越界写结果正确");
  require(thesis_total_allocations() - before == 1, "400 次独占写不分配，只分配初始数组");
  require(thesis_live_objects() == objects && thesis_live_bytes() == bytes, "独占写后回到堆基线");

  label = "FloatArray 共享快照";
  ++cases;
  const char *shared = R"ths(enum UpdateError
  WrongValues

fn main() -> Result<Unit, UpdateError>
  intent "自更新保留共享快照，分离后后续写入不再拷贝。"
  let xs = floatarray_new(2, 1.0)
  let snapshot = xs
  xs = floatarray_set(xs, 0, 4.0)
  xs = floatarray_set(xs, 1, 5.0)
  otherwise → when floatarray_sum(snapshot) == 2.0 and floatarray_sum(xs) == 9.0 → Ok(()) otherwise → Err(UpdateError.WrongValues)
)ths";
  before = thesis_total_allocations();
  require(runProgram(shared, nullptr) == 0, "共享快照保持原值");
  require(thesis_total_allocations() - before == 2, "只分配初始数组和一份写时副本");
  require(thesis_live_objects() == objects && thesis_live_bytes() == bytes, "共享写后回到堆基线");
}

void listAppendSnapshot() {
  label = "List append with spare capacity and a shared snapshot";
  ++cases;
  const char *source = R"ths(enum UpdateError
  WrongValues

fn main() -> Result<Unit, UpdateError>
  intent "追加从空列表开始，填充后保留共享快照，再经历分离、原地写与扩容。"
  let xs: List<Int> = []
  xs = list_append(xs, 1)
  xs = list_append(xs, 2)
  xs = list_append(xs, 3)
  let snapshot = xs
  xs = list_append(xs, len(xs) + 1)
  xs = list_append(xs, len(xs) + 1)
  xs = list_append(xs, len(xs) + 1)
  otherwise → when snapshot == [1, 2, 3] and xs == [1, 2, 3, 4, 5, 6] → Ok(()) otherwise → Err(UpdateError.WrongValues)
)ths";
  const auto objects = thesis_live_objects();
  const auto bytes = thesis_live_bytes();
  int64_t copies = -1;
  require(runProgram(source, &copies) == 0, "snapshot and appended values are correct");
  require(copies == 1, "only the shared append detaches");
  require(thesis_live_objects() == objects && thesis_live_bytes() == bytes,
          "all list buffers are released");
}

void jitTests() {
  {
    label = "D 形状（最后使用转移）";
    ++cases;
    int64_t copies = -1;
    const int code = runProgram(kFullTransfer, &copies);
    require(code == 0, "程序自检通过（长度 400，退出码 0）");
    std::printf("  D 形状 n=400 拷贝=%lld 均摊=%.2f\n", (long long)copies,
                copies >= 0 ? double(copies) / 400.0 : 0.0);
    require(copies == 0, "形参最后使用 → 0 次整表拷贝（§8.2 D 行）");
  }
  {
    label = "A 形状（半实现等价）";
    ++cases;
    int64_t copies = -1;
    const int code = runProgram(kHalfTransfer, &copies);
    require(code == 0, "程序自检通过（长度 400，退出码 0）");
    std::printf("  A 形状 n=400 拷贝=%lld 均摊=%.2f\n", (long long)copies,
                copies >= 0 ? double(copies) / 400.0 : 0.0);
    require(copies == 399, "多一次读就回到每次整表拷贝（§8.2 A 行）");
  }
  {
    label = "assign-after-move（while 自更新）";
    ++cases;
    int64_t copies = -1;
    const int code = runProgram(kAssignAfterMove, &copies);
    require(code == 0, "程序自检通过（长度 400，退出码 0）");
    std::printf("  while 自更新 n=400 拷贝=%lld 均摊=%.2f\n", (long long)copies,
                copies >= 0 ? double(copies) / 400.0 : 0.0);
    require(copies == 0, "已移出的槽不再被 dropValue，且没有整表拷贝");
  }
}

}  // namespace

int main() {
  const auto objects = thesis_live_objects();
  const auto bytes = thesis_live_bytes();
  const auto *previous = thesis::setRuntimeTypes(&kClaimTypes);
  thesis_collection_reset_copy_stats();

  try {
    claimTable();
    safeTriple();
    jitTests();
    listAppendSnapshot();
    floatArraySelfUpdate();
  } catch (const thesis::ThesisError &error) {
    require(false, "unexpected ThesisError: " + error.message);
  } catch (const std::exception &error) {
    require(false, std::string("unexpected exception: ") + error.what());
  }

  thesis::setRuntimeTypes(&kClaimTypes);
  thesis_drain();
  require(thesis_live_objects() == objects && thesis_live_bytes() == bytes,
          "测试进程把堆基线还回去了");
  thesis::setRuntimeTypes(previous);

  if (failures == 0)
    std::printf("ok  最后使用转移：§8.2 A/B/C/D 拷贝计数、D 形状 0 次/追加、"
                "A 形状与半实现 1.00 次/追加、三个安全场景\n");
  else
    std::printf("最后使用转移：%d 个失败\n", failures);
  return failures == 0 ? 0 : 1;
}
