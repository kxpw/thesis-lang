# 工作包 6.3 的 B 期运行时（M:N + Fiber 栈 + park/wake）

状态：**运行时核心已实现（2026-11-19）**；**编译器安全点发射与 I/O 轮询未实现**，
所以 B 期的四条验收（10 万连接、p99、换调度器前后 6.1 测试不变、1–16 线程线性）
仍不是完整的语言运行时实测。分批释放见 [PHASE-6.3-release.md](PHASE-6.3-release.md)。

## 1. 落地的东西

| 层 | 内容 |
|---|---|
| `cpp/runtime/sched.h/.cpp` | 固定 P 个工作线程（默认 `min(16, hardware_concurrency)`，`THESIS_WORKERS` 覆盖）；每线程本地双端队列（压尾/取尾、窃取队头一半）；全局 MPSC 注入队列；任务控制块；惰性启动（无 `spawn` 零线程）；统计（workers / steals / yields / parks / wakes / stack 预算） |
| `cpp/runtime/task.cpp` | `task.h` 的 ABI 不变：默认入口走 `thesis::sched::createTask/submit/join/destroy`；`THESIS_SCHED=thread` 保留 A 期 `std::thread` 一对一实现做 A/B 与逃生 |
| 栈 | Windows Fiber 后端（`CreateFiberEx`：8 KiB 初始提交 / 256 KiB 预留，系统管保护页与 TEB），`THESIS_VIRTUAL_STACK=0` 退回系统默认栈；栈预算经 `thesis_stack_bind` 线程局部绑定 |
| 原语 | `thesis_sched_park/wake/yield/in_task/stats`、`thesis_safepoint`（运行时侧；**编译器还没发射**） |
| 测试 | `cpp/tests/scheduler.cpp` 两个 ctest：`scheduler_runtime`（1 worker）与 `scheduler_stress`（4 workers） |

## 2. 实测（2026-11-19，Windows 11 / 16 逻辑核 / MSVC Release）

```text
ctest --test-dir build                 51/51 通过（379.89 s）
thesis test examples                   1720 条通过（THESIS_SCHED=mn 默认）
thesis test examples（THESIS_SCHED=thread）1704 条通过，条数与 M:N 相同
scheduler_runtime / scheduler_stress   通过（1 / 4 workers）
```

测试钉住的性质：

- 20 000 个任务**恰好各执行一次**（全局投递 + 本地扇出），结果和与参数一一对应；
- 嵌套 `spawn` / `join`：父任务 1 000 个子任务；任务内 `join` 产生 `park`，
  单 worker 在父任务挂起期间仍能跑独立任务；
- 1 000 个 token 的 `park` / `wake` 往返，一个唤醒都不丢；
- `live_tasks` 归零、活对象/字节回基线；`THESIS_WORKERS=1` 与 `=4` 的结果一致。

## 3. 没做 / 不能声称

- **安全点还没由编译器发射**：`thesis_safepoint()` 只是运行期原语，函数入口 +
  循环回边的那两个发射点没接；因此「长循环可被取消」「公平性上界」没有实测。
- **没有 I/O 轮询**（IOCP / epoll / kqueue）与定时器；`net_accept` / `net_recv`
  仍是阻塞调用，任务里调用会占住 worker，不是 park。
- **10 万空闲连接、1 万并发 p99**：没有压测环境，也没接 poller；只有设计预算。
- **栈后端是 Fiber，不是设计稿首选的手写上下文切换**：TEB 由系统维护，
  切换成本高于 < 50 ns 的目标；`CreateFiberEx` 的 100 万级任务规模未验证。
- **取消 / 超时 / 通道**仍只有设计（6.1 的剩余项）；`Cancelled` 变体仍是占位。
- **换调度器前后 6.1 全部测试不变**：本轮用 `thesis test examples` 的
  1704 条做了 A/B（两边条数相同），但没有逐字节比较输出。