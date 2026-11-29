// 初始纤程帧的构造。契约见 fiber_switch.h。
//
// 这里只做一件事：在栈顶按**切换汇编的布局**摆好初值，让第一次
// `thesis_fiber_switch` 切进来时直接落到 `thesis_fiber_entry`，并且
// `thesis_fiber_entry` 里的 `call` 满足 ABI 的 16 字节栈对齐。
#include "fiber_switch.h"

#if defined(__x86_64__)

namespace thesis {
namespace sched_detail {

namespace {

/// 切换帧里保存的寄存器个数（见 fiber_switch.S）：mxcsr 槽 + 6 个通用寄存器
/// + 返回地址。
constexpr size_t kFrameBytes = 8 + 6 * 8 + 8;

}  // namespace

void *thesis_fiber_prepare(void *stackMemory, size_t stackSize, void *context) noexcept {
  if (stackMemory == nullptr || stackSize < kFrameBytes + 64) return nullptr;
  auto top = reinterpret_cast<uintptr_t>(stackMemory) + stackSize;
  // SysV：`ret` 之后 `%rsp` 指向「调用者压的返回地址」之后，即 16 对齐的
  // 位置再加 8；入口跳板的 `call` 会再压 8 字节，于是 `thesis_fiber_main`
  // 看到标准的 `%rsp % 16 == 8`。所以帧基址必须 16 对齐。
  auto frame = (top & ~static_cast<uintptr_t>(15)) - kFrameBytes;
  auto *slots = reinterpret_cast<uintptr_t *>(frame);
  slots[0] = 0;                                   // mxcsr 槽（默认舍入、无异常屏蔽变化）
  slots[1] = 0;                                   // r15
  slots[2] = 0;                                   // r14
  slots[3] = reinterpret_cast<uintptr_t>(context);  // r13：入口跳板读它
  slots[4] = 0;                                   // r12
  slots[5] = 0;                                   // rbx
  slots[6] = 0;                                   // rbp
  slots[7] = reinterpret_cast<uintptr_t>(&thesis_fiber_entry);  // 返回地址
  return reinterpret_cast<void *>(frame);
}

}  // namespace sched_detail
}  // namespace thesis

#elif defined(__aarch64__)

namespace thesis {
namespace sched_detail {

namespace {

/// 切换帧：x19–x28、x29/x30 与 d8–d15，共 160 字节。
constexpr size_t kFrameBytes = 160;

}  // namespace

void *thesis_fiber_prepare(void *stackMemory, size_t stackSize, void *context) noexcept {
  if (stackMemory == nullptr || stackSize < kFrameBytes + 64) return nullptr;
  auto top = reinterpret_cast<uintptr_t>(stackMemory) + stackSize;
  auto frame = (top & ~static_cast<uintptr_t>(15)) - kFrameBytes;
  auto *slots = reinterpret_cast<uintptr_t *>(frame);
  for (size_t i = 0; i < kFrameBytes / sizeof(uintptr_t); ++i) slots[i] = 0;
  slots[64 / 8] = reinterpret_cast<uintptr_t>(context);              // x19
  slots[144 / 8] = 0;                                                // x29
  slots[152 / 8] = reinterpret_cast<uintptr_t>(&thesis_fiber_entry);  // x30：ret 的目标
  return reinterpret_cast<void *>(frame);
}

}  // namespace sched_detail
}  // namespace thesis

#endif
