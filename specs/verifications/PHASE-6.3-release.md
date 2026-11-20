# 6.3 分批释放（草案，待主代理落账）

状态：**实现 + 实测完成（2026-11-19）**，分支 `feat/6.3-release-batching`
（worktree `.qoder/worktrees/wt-release`），基线 `3ef3fb8`。

范围：只动 `cpp/runtime/memory.cpp`、`cpp/runtime/memory.h`、新增
`cpp/tests/release_latency.cpp` 与 `cpp/CMakeLists.txt`。**没有改编译器、
没有改 `runtime/task.cpp` / 调度器、没有改语言层。**

补的是 [PHASE-6.3.md](PHASE-6.3.md) §3.1 末尾那句「分批释放仍未实现：今天
`thesis_drain` 一次排空」。[mn-scheduler-design.md](../mn-scheduler-design.md)
§3.3 的实现项。

---

## 1. 做了什么

| 接口 | 语义 |
|---|---|
| `bool thesis_drain_step(int64_t max_objects, int64_t max_bytes)` | 按预算处理释放队列，返回「是否还有剩余」。预算 `<= 0` 取默认值：**256 个对象 / 64 KiB 释放字节**，两者先到先停 |
| `void thesis_drain()` | 语义不变：排空（循环调用 `thesis_drain_step` 直到空）。作用域出口、`--leak-check`、泄漏基线都靠它 |
| `bool thesis_drain_pending()` | 队列还有没有待释放对象（调度器/测试查询） |
| `int64_t thesis_release_queue_length()` | 队列里待释放对象的确切个数（诊断/测试） |

两条不能动的规则都保住了：

- **单对象处理顺序**仍是「先算 payload 长度（`fixed_size`/`size`）→ visit 释放
  子边 → `drop` native → `free` → 最后记账」。长度必须在 `drop` 之前取
  （`Variable` 夹具就是靠 drop 改长度来验证这一点的）。共享对象记进程级、
  本地对象记线程，一分不改。
- **嵌套规则**不变：`draining` 置位期间（visit 里）再入的 release 只入队，
  再入的 `thesis_drain`/`thesis_drain_step` 是空操作 —— `runtime_test` 的
  `nodeVisit` 就在 visit 里调 `thesis_drain` 钉住这一条。

一处**行为变化**（设计要求的，且不可观察）：`thesis_release` 归零后不再一次
排空，只做**一批**（默认 256 对象 / 64 KiB），剩下的留在 TLS 队列里等下一轮。
释放时机本来就不是程序可观察的行为（[concurrency-memory-design.md](../../concurrency-memory-design.md)
§5.5），而生成代码的每个作用域出口都会调 `thesis_drain()`，所以程序观测量
（活对象/字节、leak-check、RSS 门）全部不变。

预算按「本批**处理掉**的对象数与释放字节数」计，不限制 visit 里入队的子边数
（见 §4 的宽对象风险）。

---

## 2. 实测：十万节点链的单次最长停顿

`ctest release_latency`（新目标，标签 `memory;release`），原生运行时，不起编译器
子进程，QPC 计时。10 万节点前插链 → 一次 `thesis_release(根)` → 逐个
`thesis_drain_step(0, 0)` 排空。

同一台机器（Win11 / AMD64 / 16 逻辑核 / MSVC Release）连跑 4 次：

| 指标 | 实测（4 次） |
|---|---|
| 单次最长停顿 | **0.040 / 0.078 / 0.107 / 0.114 ms**（设计目标 < 1 ms） |
| 单步平均 | 0.011 – 0.020 ms |
| 分批步数 | 390 步 = `ceil(100000/256) − 1`（其中一批由 `release` 自己完成） |
| 整条链合计 | 4.34 / 5.57 / 6.75 / 7.86 ms |
| 对照：一次排空（旧语义 `thesis_drain`） | 4.26 / 4.35 / 5.06 / 6.81 ms |
| release 根本身（只做一批） | 0.009 – 0.011 ms |

结论：总工作量没变（4.3–7.9 ms），只是被切成 391 批，**单次停顿降到一次排空的
约 1/40 – 1/100**，稳稳落在 1 ms 内。测试硬门写 2 ms（同机常有别的构建任务，
QPC 与调度抖动会让偶发步变大），实测值一律打印；超过 1 ms 会在输出里注明。

分步排空之后 `thesis_live_objects` / `thesis_live_bytes` 回基线，释放仍是
迭代的（`nodeVisits() == 100000`、`nodeMaxDepth() == 1`）。

## 3. 实测：预算语义与 RSS 走平

| 用例 | 断言 | 实测 |
|---|---|---|
| 对象预算 | `drain_step(2, 0)` 正好前进 2 个 | 通过 |
| 字节预算 | 上限卡在单个 `Text` 对象的字节数上 → 一步只前进 1 个 | 通过 |
| `<= 0` 取默认 | `drain_step(-5, -100)` 前进 256 个 | 通过 |
| 两个预算都给足 | 仍受 256 个对象约束 | 通过 |
| 宽对象（十万元素大列表） | 列表 payload 800 KB 超字节预算 → release 那一批只处理它自己，十万个元素全部挂起；之后 389 步排空，单次最长 0.049 – 0.304 ms | 通过 |
| RSS 走平 | 9 × 10 万节点构造/释放，预热后增长 ≤ max(16 MiB, 10%) | 预热 5.63–5.66 MB，最大 5.80–5.82 MB，门限 16 MiB |

## 4. 剩余风险 / 未完成项

1. **谁在什么时机继续排空**（这是分批之后必须写清的一条）。今天有四个继续点：
   - 生成代码的**作用域出口**：`emit_ownership.cpp` 的 `unwindLifetimes` 在帧里有
     release/root 时发射 `thesis_drain()`（排空），程序语义因此不变；
   - `thesis test --leak-check` 在**每次量活对象之前**显式 `thesis_drain()`
     （`emit_test.cpp`）；
   - **任务线程退出**：`runtime/task.cpp` 的 `taskBody` 末尾 `thesis_drain()`
     （§12 第 8 步的要求，这部分没动）；
   - 将来 M:N 调度器的**下一轮 / 安全点**：读 `thesis_drain_pending()` 决定还要
     不要继续排（本次只提供查询原语，调度器侧未接）。
   没有任何自动兜底：如果某个调用点既不在作用域出口、也不 drain、也不再分配，
   队列会停在那里直到下一次 drain。释放时机不可观察，所以这是正确性允许的，
   但它会抬高瞬时内存。
2. **队列仍是 thread_local，不是「每 worker 一个」**。§3.3 第一条要求任务迁移
   后旧 worker 继续排空自己的队列 —— 那要等 M:N 调度器落地（另一个 agent 正在
   做的 `runtime/task.cpp` / 调度器）。今天任务线程退出时排空，足够。
3. **宽对象不受预算约束**：单个对象如果直接拥有 10 万个子边（大列表），
   `visit` 会在**一次调用里**做完 10 万次入队，这一段没有预算检查 —— 实测
   `thesis_release(大列表)` 本身 2.6 – 5.0 ms。要压下去需要「可暂停的 visit」
   或按段分批入队，属于 B 期后续工作，本次没做。
4. **单次停顿 1 ms 是实测，不是保证**：QPC 分辨率、同机负载、CRT `malloc` 的
   行为都会影响；测试用 2 ms 硬门 + 打印实测值，不用它当性能回归门。
5. 跨线程归零的共享对象仍在归零线程的队列里释放（§3.3 允许），**mimalloc 还没
   引入**，`free` 仍走 CRT `malloc`；这两条沿用 1.4 的现状。
6. `specs/STATUS.md`、`ROADMAP.md`、`PHASE-6.3.md` 均未改动（留给主代理落账）。

---

## 5. 回归

命令（`cpp/`）：

```powershell
$env:LLVM_ROOT='F:\thesis-lang\.llvm\clang+llvm-23.1.5-x86_64-pc-windows-msvc'
$env:CMAKE_BUILD_PARALLEL_LEVEL='2'
cmd /c build.cmd
ctest --test-dir build --output-on-failure
.\build\bin\thesis.exe test --leak-check ..\examples
```

结果：

```text
46/46 CTest 通过，Total Test time (real) = 369.05 sec
其中：collections_runtime 1.58 s、release_latency 0.14 s、release_scale 0.34 s、
      live_baseline 0.38 s、memory（全量 examples 逐例 leak-check）通过
1704 个例子通过；内存检查：1704 个例子，0 个不平衡
```

（同一工作区跑了两次全量，另一次 372.46 s，逐目标耗时与上面一致。）

标签：`memory` 5 个（`collections_runtime`、`memory`、`live_baseline`、
`release_scale`、`release_latency`）、`release` 2 个。

注意：逐例 leak-check 要在 `cpp/` 目录下跑、传 `..\examples`（`live_baseline`
也是这么取路径的）。`examples/record_replay.ths` 里的磁带路径
`fixtures/tapes/*.json` 是相对 cwd 的（磁带夹具在 `cpp/fixtures/tapes/`），
在仓库根跑会报 10 个 T0672「读不了磁带文件」，与本改动无关。
