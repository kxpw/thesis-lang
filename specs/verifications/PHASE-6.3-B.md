# 工作包 6.3 B 期补充验收（Windows）

**Windows 运行时主路径已实现，但 B 期尚未全部验收。** IOCP、协作调度、每任务释放队列与 JIT 类型域隔离已集成；其他平台的 I/O 后端、语言级取消和完整的服务压测仍待实现或验证。

## 运行时与回归

- [Windows I/O 后端与边界](PHASE-6.3-io.md)：默认 overlapped `AcceptEx` / `ConnectEx` / `WSARecv` / `WSASend`；保留 `THESIS_IO=poll` 与 `THESIS_IO=block`。
- 单 worker 遇外部 `spawn` 或 `wake` 时，在安全点能让出给其它就绪任务。待释放队列和 JIT 类型描述表随 Fiber 切换，任务在原类型域排空队列后才公布完成。JIT 嵌套任务的动态堆对象及结果在 M:N 和一对一后端均有回归覆盖。
- Windows MSVC Release 构建，CTest **61/61** 通过（离线模式，跳过外网 TLS 子用例）。`THESIS_SCHED=thread` 与 `THESIS_SCHED=mn` 分别通过 **1,720 条示例**，stdout 逐行一致。不是所有 CTest 条目在两个后端分别跑了一遍（调度器专项测试本身指定 M:N）。

## 本机规模与性能

| 验收项 | 实测结果 | 结论 |
|---|---|---|
| 10 万空闲 TCP 连接 | 100,000/100,000 建立；进程 commit 增量 101,974,016 B、工作集增量 101,253,120 B，约 1,020 B 和 1,013 B/连接 | 两个端点均在同进程；仅连接、无挂起任务，不包含内核 TCP 内存 |
| 10 万连接各挂起一个接收任务 | 100,000/100,000 实际同时挂起，随后全部收到数据；commit 增量 **20,081 B/连接**（改进前 24,084）、工作集增量 7,228 B/连接 | 工作集低于 16 KiB；**总提交量仍高于 16 KiB，但已证明这是操作系统下限**，见下节。Fiber 请求的初始提交 409,600,000 B、预留 26,214,400,000 B，不等同于进程或系统的实际增量 |
| 1 万并发小请求 p99 | 10,000/10,000 预先挂起，p50 **25 µs**、p99 **52 µs**；另一次 p99 **360 µs** | 端到端口径是本机发送到接收任务取到 4 字节，不含握手、排队发起或业务处理，不是 HTTP 小 JSON 往返。该接收子测项低于 10 ms；已接入可选 CTest 门与手动 Windows CI 入口，未在远端 CI 实跑 |
| 1→16 worker 吞吐 | 256 个 CPU 任务；同一校验和 `3610685890186888096`；1/2/4/8/16 worker 分别 303.153 / 159.135 / 83.677 / 42.908 / 24.904 ms | 8 worker **7.06×**、16 worker **12.17×**，在本机这一样本超过设计建议值，不是跨机器保证 |

最初只用系统动态端口的 100k 压测在约 1.62 万连接处失败（另一次原始 Winsock 驱动得到 `WSAENOBUFS`）。驱动改用不同的 127/8 源地址和显式源端口后完成 100k，未修改系统 TCP 设置。构建回归和大压测分开运行： 耗时与内存受机器负载影响，早先并跑时，单步释放墙钟限制和两档回声超时都曾触发。

复现（在 `cpp/` 下，Windows）：

```powershell
.\build\bin\io_poller_tests.exe --suite idle --count 100000
.\build\bin\io_poller_tests.exe --suite parked --count 100000
.\build\bin\io_poller_tests.exe --suite parked --count 10000 --max-p99-us 10000
1,2,4,8,16 | ForEach-Object { .\build\bin\scheduler_scale_tests.exe $_ }
```

剩余项：Linux epoll / BSD kqueue、语言 `join_until` 和任务取消、永久对象显式冻结、DNS/阻塞 FFI 的执行池、长运行进程的已关闭句柄元数据回收、生产服务的完整 p99 与内存验收。

## 内存门复核（2026-11）：16 KiB 是操作系统下限，不是实现缺陷

### 改了什么

`runtime/sched.cpp` 的 Fiber 初始提交从 8 KiB 降到 **4 KiB**（预留仍 256 KiB，
栈预算仍 192 KiB 校验，栈按需增长）。4 KiB 之后操作系统不再给更小的值，
10 万挂起接收任务的 commit 从 **24,084 B/连接降到 20,081 B/连接**（−16.6%），
工作集 7,228 B/连接，接收 p50 41 µs、p99 155 µs。

### 为什么降不到 16 KiB

用一个独立探针（不进仓库，`cl /O2` 单文件，`GetProcessMemoryInfo` +
`VirtualQuery` 前后对比）量了 Windows 的 Fiber 栈到底占多少提交量：

| 配置 | 实测 commit/栈 |
|---|---:|
| 提交 8 KiB、预留 256 KiB | 22.3–22.6 KiB |
| 提交 4 KiB、预留 256 KiB | 18.4–18.6 KiB |
| 提交 4 KiB、预留 64 KiB | 17.4–18.2 KiB |
| 提交 2 KiB / 1 KiB | 17.8–18.6 KiB（不再变小） |
| 只建 Fiber、不跑代码（n=1） | 24,576 B；n=10,000 时 18,381 B/个 |

`VirtualQuery` 指出多出来的部分是固定的：每建一个 Fiber 栈，除了请求的提交量
之外，Windows **再加一片 12,288 B 的 `PAGE_GUARD` 区**（3 页），并且最小提交
量按 4 KiB 算。也就是说每个 Fiber 栈的 commit 下限是

```
12 KiB 保护页 + 4 KiB 提交 = 16 KiB
```

这已经是整个 16 KiB 预算本身。再叠加 Fiber 内部结构的堆开销（1 万任务时约
2 KiB）与任务/连接对象（约 1.8 KiB），挂起接收任务的实测下限就在 20 KiB 附近：

```
16 KiB（OS 下限）+ ~2 KiB（Fiber 内部堆）+ ~1.8 KiB（任务/连接对象）≈ 20 KiB
```

把预留从 256 KiB 缩到 64 KiB 只能把这堆开销挪 0.6–1 KiB，代价是任务递归深度上限
下降，不值得。**结论：只要还是「一个任务一个 Fiber 栈」，16 KiB 提交量就做不到。**
要真做到得换成自管栈的手写上下文切换（不用 `CreateFiberEx`），那是另一个量级的改动。

### 建议的门槛改法（二选一）

1. **按常驻内存计**：目标「每个挂起任务 ≤ 16 KiB 常驻」今天就是 **7.2 KiB**，已通过；
   提交量是这个数的 2.8 倍，因为保护页与未触碰的栈只记 commit、不进工作集。
2. **按提交量计**：把门槛改成 **≤ 21 KiB/连接**，当前 20.1 KiB 通过，并留出余量。

只建连接、不挂任务时是 **1,091 B/连接**（两个端点同进程），远在 16 KiB 之内——
原设计 §5.1 的 16 KiB 预算本来就是对着「空闲连接」写的，那一项一直是过的。

复现（`cpp/` 下，Windows）：

```powershell
.\build\bin\io_poller_tests.exe --suite idle   --count 100000
.\build\bin\io_poller_tests.exe --suite parked --count 100000
```

## 16 KiB 不是死路：自管栈原型的实测（未落地运行时）

上面的 16 KiB 是 **`CreateFiberEx` 的下限**，不是「一个挂起任务」的下限。为了判断
要不要改架构，做了一个**不进仓库**的原型：不用 Fiber，自己 `VirtualAlloc` 栈，
用一段 x64 MASM 保存/恢复非易失寄存器（含 `xmm6`–`xmm15`、`mxcsr`）做协作切换。
1 万个任务各自在 8 KiB 提交 / 256 KiB 预留的自管栈上跑、挂起一次、再恢复收尾：

```
coroutine probe: commit=8192 reserve=262144
parked=10000 commit=87707648 B (8770.8 B/task) rss=41590784 B (4159.1 B/task)
mismatches=0
finished all, sum=6800525128 (sink=13601040256)
```

- **commit 8,771 B/任务、工作集 4,159 B/任务**，且 10 000 个任务的恢复结果与
  独立算出的期望值逐个比对 **0 处不一致**（说明寄存器与栈真的被完整保存/恢复）。
- 每加一个 guard 页 +4 KiB：8 KiB 提交 + guard = 12,801 B/任务。
- 再叠加运行时任务/连接对象（约 1.8 KiB），落点约 **10.6 KiB**（无 guard）或
  **14.6 KiB**（带 guard），**都在 16 KiB 门内**。

也就是说 16 KiB 门是可以达成的，代价是换掉 Fiber 机制。落地要动三处：

1. `cpp/runtime/swap_x64.asm`（MASM64，`enable_language(ASM_MASM)`）——切换原语；
2. `runtime/sched.cpp` 的 `createFiber`/`destroyFiber`/`switchInto`/`switchAway`/
   `worker->scheduler`/`bindStackBudget` 改成自管栈（TEB 的 `StackBase` 不再跟着换，
   栈预算要显式绑）；
3. 栈增长：8 KiB 初始提交之外要按需提交。真线程栈靠内核移动 guard 页自动增长，
   自管栈得自己装 VEH 处理 `PAGE_GUARD`/访问违规，或者把 `budget` 压到提交量以内。
   这是唯一有真实风险的部件——写错了是静默踩内存，不是崩。

建议的落地方式：**先做成可切换后端**（`THESIS_STACKS=fiber|manual`，默认仍是
fiber），跑通 69 条 CTest + 并发/HTTP/内存专项后再翻默认。这样默认路径零风险。

### 落地试过一次：切换本身对，**按需补提交**这条路不对

照上面的方案真的接了一版（`swap_x64.asm` + `runtime/task_stack.cpp` +
`sched.cpp` 的 `THESIS_STACKS=manual` 分支，默认仍是 fiber），结论分两半：

- **切换原语在真实调度器里是对的**：`concurrency`、单 worker `park`、`edge`、
  `idle` 这些用例全过；10 万挂起接收任务里浅栈那种情形实测 **6,610 B/任务**
  （commit 4 KiB 起步）。
- **栈增长用 VEH 不行**：`io_poller` 的 roundtrip 与 `http_server` 的多连接用例
  直接 `0xC0000005` 退出（6/69 条 CTest 红）。隔离探针把原因钉死了：
  一帧吃掉超过已提交量时，**故障那一刻 RSP 已经落在未提交页上**，x64 的异常派发
  要往当前栈上压一个派发帧，压不进去就 fail-fast——**VEH 根本没有被调用**
  （探针里连一条 `veh-code` 日志都没有，只有 `entry-start` 然后进程就没了）。
  把整块预留一次提交完，同一用例立刻通过，说明问题只在增长方式。

所以自管栈要落地，栈增长必须**在安全点主动做**，不能靠缺页异常：

1. 运行时已经有安全点（函数入口逐次、循环回边每 256 次采样）；在那里把
   「用了多少」和「提交了多少」比一下，不够就先补提交——这时 RSP 还在已提交区，
   补提交是安全的；
2. 再留一段**已提交余量**（8–16 KiB）兜住从不调安全点的 C++/CRT 帧（`printf`、
   `std::string` 之类），避免它们在两次安全点之间把栈踩穿。

这两条都不难，但都是「改对才敢用」的部件——**这一版没有落地**，代码已回退，
默认仍是 Fiber 后端（20.1 KiB/任务的 4 KiB 提交版本）。下一步要做的就是上面两步。
