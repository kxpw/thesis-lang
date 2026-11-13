# 工作包 1.12：陷阱

状态：**完成（2026-11-13）**。实现基线 `8738801`（1.11 合并后）。

## 规则

陷阱是**程序缺陷**，不是失败：它不进类型、不能被接住，发生时进程带着消息退出。四类，退出码固定 **70**：

| 陷阱 | 何时 | 位置 |
|---|---|---|
| `thesis: 除以零` | Int `/` 与 `%` 的除数为 0 | 除法所在的源码行与函数 |
| `thesis: 内存耗尽` | `thesis_alloc` 失败或超出 `THESIS_MEMORY_LIMIT` | 运行时内部（分配点没有源码位置） |
| `thesis: 栈溢出` | 直接递归的调用点越过栈预算（4 MiB，可执行文件链接 16 MiB 栈） | 那条递归调用 + 函数 |
| `thesis: 运行时内部错误` | 运行时不变量被违反（结果文件打不开/不完整、ABI 校验失败…） | 运行时内部 |

stderr 前两行是契约：

```text
thesis: 除以零
  位置  ledger.ths:42，函数 average
```

「调用」那一行要调试信息，推迟到 4.6。越界与键不存在**不是**陷阱（它们是 `None`）；整数溢出**回绕**，不是陷阱。

## 实现

- `cpp/runtime/trap.{h,cpp}`：`thesis_trap(reason, file, line, fn)` — 刷 stdout/stderr、打印两行、`_Exit(70)`；`thesis_stack_init`/`thesis_stack_check` 做栈预算；`thesis_test_protect`/`thesis_trap_last_message` 提供可恢复的测试模式。编进 `thesis_collections` 静态档案（AOT 自动链接），并登记进 `jit.cpp` 的 `runtimeSymbols`。
- 除法：`emit_expr.cpp` 的 `div.zero` 冷分支不再 `llvm.trap`，改为调用 `thesis_trap("除以零", Program.file, e.line, 当前函数)`；热路径（`sdiv`/`srem`、MIN/-1 保护）逐字节不变。
- 栈：只在**直接递归**的调用点发 `thesis_stack_check`（不改变其它函数的 IR 形状）；`toolchain.cpp` 给可执行文件加 `/STACK:16777216`。
- OOM：`runtime/memory.cpp` 的 `fail` 与分配点改走陷阱；新增 `THESIS_MEMORY_LIMIT`（字节）预算，测试用它确定性地触发。
- 内部错误：`text.cpp`/`collections.cpp`/`float.cpp`/`test_report.cpp` 的 `fail`/`abort` 全部改走 `thesis_trap`。
- example：`runExamples` 正常跑一次；退出码 70 时逐例重跑（`THESIS_EXAMPLE_INDEX` + 驱动器逐例 guard），撞上的那例记为失败并在「实际」里带陷阱消息，其余照常报告。报告在单例模式下 `count=1`、记录索引映射为 0，严格读取器无需改动。

## 验收清单（对应 ROADMAP-DETAIL §1.12 测试标准）

- [x] ① 四种陷阱各一个夹具：`cpp/tests/trap.cpp`（`traps` CTest）分别跑 除以零 / 栈溢出 / 内存耗尽 / 运行时内部错误，断言退出码 70、stderr 首行、以及可用的「位置」行（除法断言 `file:line，函数 average`）。
- [x] ② 陷阱 example 显示为失败并带消息、同文件其余 example 照常报告：`traps` 的 mixed 用例断言 `boom(1)` 失败且带 `thesis: 除以零`，同时 `ok    fine(1) => 2` 出现。
- [x] ③ 递归十万层报栈溢出：fixture 用 `text_len(text_from_int(down(n-1)))`（累加器递归会被 LLVM 折成循环，测不出栈）跑到 100000，报 `thesis: 栈溢出` 并退出 70。

## 实测结果

- **14 项 CTest 全部通过**（MSVC 228.93s；clang++ 23.1.5 223.71s），含新增 `traps`（5 项）。
- `thesis run` 手测：`6 / 0` → `thesis: 除以零` + `位置 ...:3，函数 average`，退出 70；`down(100000)` → `thesis: 栈溢出`，退出 70；`THESIS_MEMORY_LIMIT` 下追加列表 → `thesis: 内存耗尽`，退出 70。
- `thesis test` 手测：一个 example 除零、一个 example 正常 → `FAIL boom(1)` 带陷阱消息，`ok fine(1) => 2` 照常。
- 既有测试的期望更新：`unit` 的 IR 断言改为 `@thesis_trap`；`typed_examples` 的报告失败用例改为「退出码 70 + `thesis: 运行时内部错误`」。

## 未在本包内完成

- 栈溢出与内部错误的「位置」行只有 `运行时内部`（没有调试信息就没有源码位置）。「调用」链与精确位置属于 **4.6 调试**；`T0453`/`T0454` 这类防御性路径 1.11 已删除。
- 常量除以零在 example 常量求值里仍是一条编译期诊断（`T0456`），与运行时陷阱是两件事，保持不变。
- JIT 路径（CLI 已禁用）能解析 `thesis_trap` 符号，但 `_Exit(70)` 会结束宿主；JIT 重新启用时需要可恢复的陷阱边界。