// 手写纤程切换（POSIX）。
//
// 为什么不用 ucontext：macOS arm64 上 `getcontext` / `makecontext` 已废弃且
// **不可用**（调用即崩），Apple 明确不打算修。Windows 有系统 Fiber，POSIX
// 没有对应的东西，所以只能自己保存/恢复「被调用者保存寄存器 + 栈指针」。
//
// 这个接口只有两个函数，语义和 `swapcontext` 一样：
//
//   void thesis_fiber_switch(void **save_sp, void *restore_sp);
//
// 把当前上下文存进 `*save_sp`，再恢复到 `restore_sp` 指向的上下文继续跑。
// `restore_sp` 由 `thesis_fiber_prepare` 造出来。
//
// 切换点的约定：被调用者保存寄存器、MXCSR / x87 控制字（x86-64）或 d8–d15
// （aarch64）都在切换帧里。调用者保存的那部分由 C++ 编译器在调用点负责，
// 这里不用管 —— 和 `swapcontext` 的契约一致。
#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {

/// 保存当前上下文到 `*save_sp`，切到 `restore_sp`。永不返回。
void thesis_fiber_switch(void **save_sp, void *restore_sp) noexcept;

/// 新纤程的入口跳板：从 `%r13` / `x19` 取上下文指针交给 `thesis_fiber_main`。
/// 由 `thesis_fiber_prepare` 写进初始帧。
void thesis_fiber_entry() noexcept;

/// C++ 侧的纤程主循环。`context` 就是 `thesis_fiber_prepare` 收到的那个指针。
void thesis_fiber_main(void *context) noexcept;

}  // extern "C"

namespace thesis {

namespace sched_detail {

/// 在 `[stackMemory, stackMemory + stackSize)` 顶端造一张初始切换帧，
/// 返回可以直接交给 `thesis_fiber_switch` 的栈指针。第一次切进去时会落到
/// `thesis_fiber_main(context)`。
void *thesis_fiber_prepare(void *stackMemory, size_t stackSize, void *context) noexcept;

}  // namespace sched_detail

}  // namespace thesis
