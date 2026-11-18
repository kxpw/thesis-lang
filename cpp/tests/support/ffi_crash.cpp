// 4.1 验收③：一个**故意崩**的外部函数。
//
// 测试用它验证「外部函数里崩溃时，报告里写明是哪个外部函数」。它必须真的
// 触发一次访问违例（而不是调用 `thesis_trap`）——验收③说的是 C 侧崩溃，
// 不是 thesis 自己的陷阱。
extern "C" long long thesis_ffi_crash(long long x) {
  volatile int *p = nullptr;
  *p = static_cast<int>(x);
  return 0;
}