# 工作包 2.10：最后使用转移

状态：**完成（2026-11-19）**。设计稿 [last-use-design.md](../last-use-design.md) 先行合入；
本次提交 `86b5b0c` 把它接进发射器。**只在 Windows 上实跑**；Linux / macOS 没有验证。

## 范围

[ROADMAP.md](../../ROADMAP.md) 2.10 与 [ROADMAP-DETAIL.md](../../ROADMAP-DETAIL.md) §6 的标准：

> 值的**最后一个使用位置**可以移交所有权，即使它是一个形参、闭包捕获或**可写 `let`**。
> 修 2.6 的 O(n²)：`list_append(acc, …)` 里 `acc` 是形参，现在每次都写时复制。
> 验收是**语义拷贝次数**（`thesis_collection_copy_count()`），不是秒数。

转移是三元组 `(调用方实参, 被调方形参, 出让方槽)`，三处少一个就无效或出悬垂。

## 1. 实现

| 落点 | 内容 |
|---|---|
| `src/thesis/last_use.cpp`（340 行） | `movableReads`：反向线性扫描，判「这个 `Ident` 是不是这条路径上最后一次读」。写入即关掉转移；循环与闭包子树整棵不判；值类型需要引用计数才参与。`ownedParams`：单调不动点，算出哪些 `(函数, 形参)` 被收养（被调方在帧退出时释放自己那一份）。 |
| `src/thesis/emit_ownership.cpp` | `donorRoot` / `movableDonor` / `takeDonor` / `handOverArgument`。`takeDonor` 同时清槽与清 `active`：只做一处就是双重释放或漏释放。 |
| `src/thesis/emit_calls.cpp` | 被收养形参的每个调用点都交出一份真正属于被调方的引用；可转移读直接交出捐赠者那一份，其余显式 retain。默认值路径补 retain。 |
| `src/thesis/emit.cpp` / `emit_functions.cpp` / `emit_closure.cpp` / `emit_collections.cpp` / `emit_internal.h` | 每函数求一次 `movableReads_`；全程序求一次 `adoptedParams_`；形参 root 登记进 `paramRoots_`。 |

**判不准就不转移**：保守的默认值是「不转移」，退回原来的拷贝语义。多判会提前释放，
少判只是少一次优化（设计稿 §5.3）。

## 2. 验收：拷贝次数（设计稿 §8.2 的 A/B/C/D 表）

`ctest -R last_use_transfer`，真实输出（n=6400）：

```text
A 现状：take() + emitArgument 都认领  refs=3 拷贝=6399 均摊=1.00
B 只改 take()：少一处认领            refs=2 拷贝=6399 均摊=1.00
C 只改 emitArgument：少一处认领       refs=2 拷贝=6399 均摊=1.00
D 两处都转移 + 槽标记移出            refs=1 拷贝=0    均摊=0.00

D 形状 n=400 拷贝=0 均摊=0.00
A 形状 n=400 拷贝=399 均摊=1.00
while 自更新 n=400 拷贝=0 均摊=0.00
```

- **D = 0.00 次/追加**：`list_append(acc, …)` 里的形参 `acc` 最后一次读时交出所有权，
  `growList` 看到 `thesis_is_unique`，原地增长。
- **B / C 仍是 1.00**：只改一处的半成品没有收益。这两行留在测试里，防止「实现只做了一半」
  被 D 行的好消息掩盖。
- 每个规模都断言内存回到基线（`thesis_live_objects` / `thesis_live_bytes`），追加结束后
  仍只有一个所有者。
- 三个安全场景（捐赠者再次被读、闭包捕获、链式转移）在 `last_use_transfer` 里编译并运行，
  结果正确且无泄漏。

`ctest -R last_use` 覆盖分析层本身：可转移读的接受/拒绝判定逐条钉住。

## 3. 回归

| 检查 | 结果 |
|---|---|
| 工作树全量 `ctest`（基于旧 main，22 个目标） | **22/22 通过**，246.43 s |
| 合入主线后全量 `ctest`（37 个目标） | **37/37 通过**，208.66 s |
| `thesis test examples` | **1025 条通过** |
| `memory` / `memory_jit` / `typed_examples` | 全过（合入后同一轮 ctest 内） |

## 4. 没有做的

- **没有重测 2.6 标准④的秒数**。验收按设计稿改成拷贝次数；秒数受 2.8 构建产物与机器噪声影响，
  随 5.3 的基准在后续版本重跑时一起看。
- **只在 Windows / MSVC 上验证**。设计稿 §8.3 列的 ASan 场景在本机是手工探针
  （`cpp/tests/probes/last_use/`），没有接进 CTest；gcc ASan 需要另一台机器。
- **闭包捕获没有参与转移**：设计稿本来就把它列为不确定，实现里一律不判。
- `specs/last-use-design.md` 仍按 5.1 I1 的定位**不进规格**：转移只影响分配次数，
  判不准时退回不转移，五个观察量不变。
