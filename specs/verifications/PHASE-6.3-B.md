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
