// 手写纤程切换（POSIX / macOS）。契约见 fiber_switch.h。
//
// 只在本机架构上汇编：x86-64 SysV 与 AArch64（Apple 的 AAPCS64 同构）。
// 其它架构编译期直接报错，而不是悄悄用回 ucontext —— 那在 macOS arm64 上
// 是「调用即崩」。

#if defined(__APPLE__)
#define THESIS_SYM(name) _##name
#else
#define THESIS_SYM(name) name
#endif

#if defined(__x86_64__)

    .text
    .globl THESIS_SYM(thesis_fiber_switch)
    .p2align 4
THESIS_SYM(thesis_fiber_switch):
    // rdi = save_sp, rsi = restore_sp
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq  $8, %rsp
    stmxcsr (%rsp)
    fnstcw  4(%rsp)
    movq  %rsp, (%rdi)
    movq  %rsi, %rsp
    ldmxcsr (%rsp)
    fldcw   4(%rsp)
    addq  $8, %rsp
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %rbx
    popq  %rbp
    ret
    .size THESIS_SYM(thesis_fiber_switch), .-THESIS_SYM(thesis_fiber_switch)

    .globl THESIS_SYM(thesis_fiber_entry)
    .p2align 4
THESIS_SYM(thesis_fiber_entry):
    // 初始帧把 FiberCtx* 放在 r13；切进来时 rsp 已回到调用者视角。
    movq  %r13, %rdi
    call  THESIS_SYM(thesis_fiber_main)
    // thesis_fiber_main 永不返回；真回来就快速失败。
    ud2

#elif defined(__aarch64__)

    .text
    .globl THESIS_SYM(thesis_fiber_switch)
    .p2align 4
THESIS_SYM(thesis_fiber_switch):
    // x0 = save_sp, x1 = restore_sp
    sub  sp, sp, #160
    stp  d8,  d9,  [sp, #0]
    stp  d10, d11, [sp, #16]
    stp  d12, d13, [sp, #32]
    stp  d14, d15, [sp, #48]
    stp  x19, x20, [sp, #64]
    stp  x21, x22, [sp, #80]
    stp  x23, x24, [sp, #96]
    stp  x25, x26, [sp, #112]
    stp  x27, x28, [sp, #128]
    stp  x29, x30, [sp, #144]
    mov  x2, sp
    str  x2, [x0]
    mov  sp, x1
    ldp  d8,  d9,  [sp, #0]
    ldp  d10, d11, [sp, #16]
    ldp  d12, d13, [sp, #32]
    ldp  d14, d15, [sp, #48]
    ldp  x19, x20, [sp, #64]
    ldp  x21, x22, [sp, #80]
    ldp  x23, x24, [sp, #96]
    ldp  x25, x26, [sp, #112]
    ldp  x27, x28, [sp, #128]
    ldp  x29, x30, [sp, #144]
    add  sp, sp, #160
    ret
    .size THESIS_SYM(thesis_fiber_switch), .-THESIS_SYM(thesis_fiber_switch)

    .globl THESIS_SYM(thesis_fiber_entry)
    .p2align 4
THESIS_SYM(thesis_fiber_entry):
    // 初始帧把 FiberCtx* 放在 x19。
    mov  x0, x19
    bl   THESIS_SYM(thesis_fiber_main)
    brk  #0

#else
#error "thesis fiber backend supports x86-64 and AArch64 only"
#endif

#if defined(__APPLE__)
    .section __TEXT,__text,regular,pure_instructions
#endif
