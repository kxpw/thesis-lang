# 工作包 6.3 的 B 期运行时（M:N + Fiber 栈 + park/wake）

状态：**运行时核心 + 安全点发射已实现（2026-11-19）**；**I/O 轮询未实现**，
所以 B 期的四条验收（10 万连接、p99、换调度器前后 6.1 测试不变、1–16 线程线性）
仍不是完整的语言运行时实测。分批释放见 [PHASE-6.3-release.md](PHASE-6.3-release.md)。

## 1. 落地的东西

| 层 | 内容 |
|---|---|
| `cpp/runtime/sched.h/.cpp` | 固定 P 个工作线程（默认 `min(16, hardware_concurrency)`，`THESIS_WORKERS` 覆盖）；每线程本地双端队列（压尾/取尾、窃取队头一半）；全局 MPSC 注入队列；任务控制块；惰性启动（无 `spawn` 零线程）；统计（workers / steals / yields / parks / wakes / stack 预算） |
| `cpp/runtime/task.cpp` | `task.h` 的 ABI 不变：默认入口走 `thesis::sched::createTask/submit/join/destroy`；`THESIS_SCHED=thread` 保留 A 期 `std::thread` 一对一实现做 A/B 与逃生 |
| 栈 | Windows Fiber 后端（`CreateFiberEx`：8 KiB 初始提交 / 256 KiB 预留，系统管保护页与 TEB），`THESIS_VIRTUAL_STACK=0` 退回系统默认栈；栈预算经 `thesis_stack_bind` 线程局部绑定 |
| 原语 | `thesis_sched_park/wake/yield/in_task/stats`、`thesis_safepoint` |
| 安全点发射 | **编译器已发射**（`emit_functions.cpp`）：函数入口逐次调用；`while` / `for` 的回边**按 256 采样**（`tick & 255 == 0`）。只在该程序出现过 `spawn` 时发射——`ir_scalar.ths` 这类纯单线程程序一条都没有 |
| 测试 | `cpp/tests/scheduler.cpp`（`scheduler_runtime` 1 worker / `scheduler_stress` 4 workers）；`cpp/tests/safepoint_ir.cpp`（`safepoint_ir`：有 `spawn` 才有调用、回边带 256 掩码、无 `spawn` 为 0） |

## 2. 实测（2026-11-19，Windows 11 / 16 逻辑核 / MSVC Release）

```text
ctest --test-dir build                 52/52 通过（336.00 s）
thesis test examples                   1720 条通过（THESIS_SCHED=mn 默认）
thesis test examples（THESIS_SCHED=thread）1720 条通过，条数与 M:N 相同
scheduler_runtime / scheduler_stress / safepoint_ir   通过
```

**安全点的成本**（同机、AOT 产物、5 000 万次 `while` 迭代、7 次取后 5 次均值）：

| 版本 | 次数 | 均值 | 结论 |
|---|---:|---:|---|
| 无 `spawn`（不发安全点） | 5 | 161.8 ms | 基线（同时也说明不发安全点时零成本） |
| 有 `spawn`，回边**逐次**调用 | 5 | 198 ms | **+26%**，越过设计 §4 的 2% 门 → 必须采样 |
| 有 `spawn`，回边按 **256 采样** | 5 | 165.2 ms | **+2.15%**，落在同机跑本身的抖动里（基线自己波动 −3%…+4%） |

`int_loop` 基准（500 万次，`tools/bench/run.py --only int_loop --langs thesis`）：
**24.97 ms**，与 5.3 的基线 24.48 ms 同一水平（该基准没有 `spawn`，按设计不发安全点）。

测试钉住的性质：

- 20 000 个任务**恰好各执行一次**（全局投递 + 本地扇出），结果和与参数一一对应；
- 嵌套 `spawn` / `join`：父任务 1 000 个子任务；任务内 `join` 产生 `park`，
  单 worker 在父任务挂起期间仍能跑独立任务；
- 1 000 个 token 的 `park` / `wake` 往返，一个唤醒都不丢；
- `live_tasks` 归零、活对象/字节回基线；`THESIS_WORKERS=1` 与 `=4` 的结果一致。

## 3. 没做 / 不能声称

- **安全点只是在「有 worker 且被置位让出请求」时让出**：抢占的置位者是
  「窃取失败 + 全局队列为空」与显式 `thesis_sched_yield`。**取消还没有实现**，
  所以「长循环可以被取消」仍然没有实测；能说的是「长循环不会无限霸占
  一个 worker」这条公平性，而它的上界是 256 次回边。
- **采样间隔是常量 256**：没有按 §4 的「N 由基准定」做成可调；换机器或
  换循环形状要重测。
- **没有 I/O 轮询**（IOCP / epoll / kqueue）与定时器；`net_accept` / `net_recv`
  仍是阻塞调用，任务里调用会占住 worker，不是 park。
- **10 万空闲连接、1 万并发 p99**：没有压测环境，也没接 poller；只有设计预算。
- **栈后端是 Fiber，不是设计稿首选的手写上下文切换**：TEB 由系统维护，
  切换成本高于 < 50 ns 的目标；`CreateFiberEx` 的 100 万级任务规模未验证。
- **取消 / 超时 / 通道**仍只有设计（6.1 的剩余项）；`Cancelled` 变体仍是占位。
- **换调度器前后 6.1 全部测试不变**：本轮用 `thesis test examples` 的
  1704 条做了 A/B（两边条数相同），但没有逐字节比较输出。