# 用计算机组成原理改进并发与 I/O：现状、映射与落地顺序

状态：**提案，未实现**（2026-11-19）。基线 `cd0e563`。
这份文件把「计算机组成原理」里的一组概念——存储层次与局部性、缓存一致性与伪共享、
总线仲裁、程序查询/中断/DMA、流水线、虚拟存储与 TLB、NUMA、Amdahl 与 Little——
逐条落到本仓库**已经存在的代码**上，给出可验收的改法。
和 [mn-scheduler-design.md](mn-scheduler-design.md) / [concurrency-memory-design.md](../concurrency-memory-design.md)
的关系：那两份回答「语义要什么」，这份回答「数据通路怎么摆才不浪费机器」。
冲突时以语义文档为准；本文不改语言语义。

> 读法：§1 是盘点（带 `文件:行`），§2 是一页总表，§3 是逐条改法与验收，
> §4 是顺序，§5 是明确不做的事，§6 是来源。**所有数字都是估计或目标，不是实测**。

---

## 1. 现状盘点

### 1.1 并发侧

| 层 | 今天的实现 | 证据 | 组成上的问题 |
|---|---|---|---|
| 调度拓扑 | P 个 worker，每 worker 一个 `std::deque` + `std::mutex`；全局注入队列也是 mutex + deque | `sched.cpp:188-202`、`151-152` | 单端口存储器式仲裁；节点式容器 = 指针追逐 |
| 唤醒 | 每次入队 `notify_all`；空转 1 ms 超时轮询 | `sched.cpp:245`、`616-619` | 一条中断线接所有设备（惊群） |
| 让出广播 | 偷不到任务时给**每个** worker 写 `yieldRequested` | `sched.cpp:666-667` | P−1 次远程写 = P−1 次行所有权转移 |
| 安全点 | 函数入口逐次调用，回边每 256 次采样；读本 worker 的字节 | `sched.cpp:838-842`、`emit_functions.cpp:157-192` | 热路径一次函数调用；广播字与热点字段同行 |
| 栈 | Windows Fiber / ucontext；256 KiB 预留、8 KiB 提交；每 worker 池 64 块 | `sched.cpp:117-120`、`219-221` | TLB 覆盖、VMA 数量、跨节点首触 |
| 任务块 | `new TCB` + `malloc(context)` + `calloc(result)` | `task.cpp:45,52,75` | 每次 spawn 三次分配；字段同线共享 |
| 计数 | 三态；共享时原子；MSVC 走 `_InterlockedExchangeAdd`（全屏障） | `memory.cpp:48-73`、`299-345` | 强序、refs 与 payload 同行 |
| 共享标记 | `thesis_share` 每次新建 `std::vector` 工作栈，逐边间接调用 | `memory.cpp:390-414`、`emit_tasks.cpp:28-49` | 热路径分配；间接分支 |
| 释放 | TLS `vector` 队列，256 对象 / 64 KiB 分批 | `memory.cpp:79-96,181-238` | 已达成分批目标；缺跨 worker 归还 |
| 统计 | 7 个全局原子计数，所有 worker 每事件 `fetch_add` | `sched.cpp:173-181,850-865` | 一条缓存行被所有核写 |

### 1.2 I/O 侧

| 层 | 今天的实现 | 证据 | 组成上的问题 |
|---|---|---|---|
| 网络 | `accept` / `connect` / `send` / `recv` 全是阻塞系统调用 | `net.cpp:276-359` | CPU 被换出到内核等待，**整个 worker 被占住** |
| 接收 | 每次 `new vector<char>(≤16 MiB)`，读进临时缓冲再复制成 `Bytes` | `net.cpp:344-358`、`bytes.cpp:55-60` | 每字节两次拷贝、两次分配 |
| 发送 | 循环 `send` 直到写完 | `net.cpp:328-333` | 无分散聚集，长响应要拼接 |
| 句柄 | 进程级 `std::vector<std::unique_ptr<NetHandle>>`，**无锁**、只增不减 | `net.cpp:139-145` | 多任务并发即数据竞争；扩容使旧指针悬空 |
| 文件 | `fs_read` 8 KiB `fread` 循环 `append`，再复制成 `Text` | `capability.cpp:365-385` | 增长式 realloc + 二次拷贝 |
| 控制台 | `std::getline(std::cin)` | `capability.cpp:791` | 阻塞整个 worker |
| HTTP | 客户端解析大量 `substr` 拷贝 | `http.cpp:349-397` | 每字段一次分配 |
| 编译器 | 每文件 `ostringstream` 读全文；五段流水线串行 | `cli.cpp:245-248,453` | 各级都短，串行时 CPU 等 I/O |
| 观测 | 调度/内存计数器齐全 | `sched.h:39-52` | 缺缓存层与拷贝层指标 |

---

## 2. 原理 → 改法（一页总表）

| # | 组成原理 | 落点 | 改法 | 优先级 |
|---|---|---|---|---|
| 1 | 存储层次与局部性 | 本地队列、任务块、句柄 | 环形缓冲代替链式容器；热字段分行；句柄表连续 | P1 |
| 2 | 缓存一致性与伪共享 | `Worker`、全局计数、广播字 | `alignas(64)`；分片计数；epoch 广播 | P1 |
| 3 | 总线仲裁与单点争用 | 全局注入队列、park/wake 表 | MPSC 环；等待链侵入 TCB；分桶锁 | P1 |
| 4 | 程序查询 → 中断 → DMA | 阻塞 socket、逐次拷贝 | 非阻塞 + poller + park/wake；批量收发；零拷贝 | P0 |
| 5 | 流水线重叠 | 五段前端 + 文件遍历 | 文件级并行；预读/双缓冲；mmap | P2 |
| 6 | 指令级并行与分支预测 | 类型表间接调用、安全点调用 | 热类型直连；安全点内联 + 冷块 | P2 |
| 7 | 虚拟存储与 TLB | 每任务 256 KiB 栈 | 池化复用；大页；增长式提交 | P2 |
| 8 | NUMA 与亲和 | worker 无绑核、上下文在调用者分配 | 绑核；按节点分组；执行者就地分配 | P2 |
| 9 | Amdahl / Little | P≤16 线性目标 | 去掉单点；批处理摊薄；限制串行段 | 全局 |
| 10 | 内存序模型 | 全屏障原子 | release/acquire 配对表 + TSan | P1 |
| 11 | 缓冲与流量控制 | 无界分配、无背压 | 有界池、SO_RCVBUF 调优、背压 | P2 |
| 12 | 计时与中断合并 | 1 ms 轮询唤醒 | 事件驱动 + 批量收割 | P0 |

---

## 3. 逐条

每条格式：原理一句 → 证据 → 改法 → 收益（估计）→ 验收（可测）。

### 3.1（P0）句柄表：先修数据竞争

**原理**：这不是缓存问题，是共享总线上的非原子读改写。操作系统早就用 fd 表解决了：
小整数句柄 + 每进程表 + generation。

**证据**：`net.cpp:139-145` 的 `g_handles` 是 `std::vector<std::unique_ptr<NetHandle>>`，
任意任务 `net_listen` / `net_accept` 都会 `push_back`；`FakeNetwork::incoming`
（`net.cpp:122-124`）同样无锁。两个任务同时开连接就是 UB，`vector` 扩容还会让别的线程
手里的 `NetHandle*` 悬空。注释自己承认句柄「留到进程退出」。

**改法**：句柄变成 `{ u32 index, u32 generation }`；表按 worker 分片（每片一段 slab），
查找是两次数组读，校验 `generation`；关闭把槽位放回 freelist。arena 不再只增不减。

**收益**：消除 UB；10 万连接不再泄漏 10 万个 `NetHandle`；句柄校验从「解引用可能悬空」
变成两次连续读。

**验收**：TSan 下 8 任务 × 1000 次 listen/accept/close 无报告；连接 churn 后 RSS 走平；
`static_assert(sizeof(handle) == 8)`。

### 3.2（P0）I/O 方式：从阻塞到「中断驱动 + DMA」

**原理**：组成课把 I/O 分三档——程序查询（CPU 忙等）、中断驱动（设备就绪打断 CPU）、
DMA（设备直接与内存交换，结束时一次中断）。阻塞系统调用是「CPU 被换出到内核等待」，
在 M:N 下等于把 P 个 worker 变成 P 个 I/O 槽：P 个空闲连接就能让运行时停摆。

**证据**：`net.cpp:291`（accept）、`329`（send）、`356`（recv）都是阻塞；
`sched.cpp:3-5` 明说第 5 步（I/O 轮询）不在这里。

**改法**（就是 [mn-scheduler-design.md](mn-scheduler-design.md) §5 的落地）：
1. socket 建出来就 nonblocking（`accept4` / `ioctlsocket`）；
2. 每连接一个 wait token；`EAGAIN` 时 `thesis_sched_park(token)`，worker 去跑别的；
3. 每进程一个 poller：IOCP（Win）/ epoll（Linux）/ kqueue（BSD），完成事件投全局注入队列；
4. 注册用 `EPOLLONESHOT` / `EPOLLEXCLUSIVE`，多 poller 时不惊群；
5. 超时用最小堆/时间轮；取消先 `CancelIoEx` / `EPOLL_CTL_DEL`，再按 §8.5 走 `Cancelled`。

**收益**：10 万空闲连接从「需要 10 万线程」变成「P 个线程 + 10 万 parked 任务」；
p99 从「排在阻塞 recv 后面」变成「事件到达即唤醒」。

**验收**：①P=2 时两个任务各阻塞在永不就绪的连接上，第三个纯计算任务仍能在 50 ms 内跑完
（今天会挂住）；②10k 连接 RSS ≤ 16 KiB/连接；③p99 < 10 ms（loopback、小 JSON）；
④纯计算程序线程数不变（目标 2）。

### 3.3（P0）唤醒：广播改单播

**原理**：一条中断线接所有设备 = 惊群；每次唤醒 P−1 个 worker 抢同一把锁。

**证据**：`notifySleepers()` 就是 `g_sleepCv.notify_all()`（`sched.cpp:245`），
每次入队/窃取都调用；空转是 `wait_for(1ms)`（`616-619`）。

**改法**：每 worker 一个事件对象（Win `WaitOnAddress`/Event；Linux eventfd + epoll 或
futex 字），入队后只 set 目标 worker；彻底空闲时阻塞在事件上，用 `epoll_wait` /
`WaitForMultipleObjects` 的超时做兜底，而不是固定 1 ms。

**收益**：空闲 CPU 从「每 worker 1000 次/秒唤醒」降到 0；唤醒上界从 1 ms 降到事件延迟。

**验收**：空闲 1 s 的进程 CPU 时间 < 5 ms；`thesis_sched_stats().wakes` 与入队次数同阶；
park→wake p99 < 100 µs。

### 3.4（P1）伪共享：`Worker` 对齐与 epoch 广播

**原理**：同一缓存行两个写者 → 行所有权来回转移（MESI 的 M/E/S 抖动）。

**证据**：`Worker{index, mutex, deque, vector, current, scheduler, atomic<bool>
yieldRequested, ticks}`（`sched.cpp:188-202`）无对齐；`yieldRequested` 紧挨 `ticks`：
后者每轮自增，前者被**其他** worker 写——同一行两个写者。而空闲 worker 给所有 worker
写 `yieldRequested`（`666-667`），一次广播 = P−1 次远程写。

**改法**：
1. `alignas(64) struct Worker`，让「本线程写、别人读」的字独占一行，`ticks`/统计另一行；
2. 广播改**版本号**：全局 `atomic<uint32_t> g_yieldEpoch` 只增，空闲 worker 只
   `fetch_add` 一次；每 worker 缓存 `seenEpoch`，安全点比较「epoch 变了没有」——
   读共享行是 S 态，不产生失效；
3. 安全点仍是单次 relaxed load，守住成本门。

**收益**：去掉让出请求时每 worker 一行的 ping-pong；广播从 O(P) 远程写降到 O(1)。

**验收**：`perf c2c` 在 16 线程 spawn/join 基准上 HITM < 1%；`sizeof(Worker) % 64 == 0`；
纯循环退化仍 < 2%（今天的门是 +2.15%）。

### 3.5（P1）分片计数

**原理**：所有核写同一行，一致性协议把它串行化，等于把并行总线退化成单端口存储器。

**证据**：`g_steals`、`g_stealsTaken`、`g_yields`、`g_parks`、`g_wakes`、`g_localRuns`、
`g_globalRuns` 各一个原子（`sched.cpp:173-181`），每次事件 `fetch_add`。

**改法**：每 worker 一组**普通**计数器（各自独占缓存行），`thesis_sched_stats` 时求和；
只有跨 worker 的事件才用原子。

**收益**：热路径原子 RMW 从「每事件一次」降为 0；统计读取变 O(P)。

**验收**：16 worker 空转/窃取基准的 cycles 下降（估计 5–15%）；新老计数逐项相等。

### 3.6（P1）本地队列：mutex + `std::deque` → Chase-Lev 环形

**原理**：mutex 是总线仲裁；节点式容器是非连续存储，取下一个任务要跳一次指针，
硬件预取器帮不上。

**证据**：`popLocal` / `pushLocal` 每次 `lock_guard`（`sched.cpp:412-440`）；注释自己写着
「换成无锁双端队列是纯局部改动」（`190-192`）。

**改法**：Chase-Lev 有界/可增长环形：owner 端 push/pop 用 release/acquire 不 CAS，
窃取端 CAS；数组按 2 的幂增长、元素连续；保留「一次搬一半」的批量窃取（已是突发传输）。

**收益**：owner 路径从「lock/unlock + 链表跳转」变成一次 store + 一次 load。

**验收**：单 worker 10⁷ 次 push/pop 基准（估计 2–4×）；现有 sched 测试 + 随机窃取压力绿。

### 3.7（P1）全局注入队列：mutex + deque → MPSC 环

**原理**：非 worker 线程（今天的 join 唤醒、将来的 I/O 完成/定时器）和 P 个 worker
抢同一把锁，就是所有外设共用一个总线主控。

**证据**：`pushGlobal` / `popGlobal` 每次锁 `g_injectMu`（`sched.cpp:420-431`）。

**改法**：Vyukov 有界 MPSC 环（生产者 CAS tail、消费者 load head），满了走低频扩容；
worker 空转先看全局。

**验收**：poller 线程 10⁶ 次投递 + P=16 收割的吞吐基准；计数核对无丢失；TSan 绿。

### 3.8（P1）park/wake：全局锁 + map → 每任务等待字

**原理**：一把锁保护全部等待者 = 所有设备共用一条中断向量；10k 连接时每次 park/wake
都排同一把锁。

**证据**：`thesis_sched_park` / `wake` 都拿 `g_waitMu`（`sched.cpp:773,796`），
token 表是 `std::map<void*, WaiterQueue>`；`join`/`finishTask` 也共用这把锁（`526,562,572`）。

**改法**：等待链**侵入式**放进 TCB（设计稿 §2.1 的 `WaitNode` 已有），token 只需一个
`atomic<uint32_t> seq` 做 futex 风格等待字；「按 token 找队列」的外部件（通道、fd）
用 64/256 桶、每桶一把锁；唤醒先到的「许可」用 seq 自增编码，不额外存 permits。

**验收**：1 万连接互 ping 的 park/wake 吞吐；`parks`/`wakes` 计数精确；
「唤醒不丢」的现有测试保持。

### 3.9（P1）引用计数：收窄序，合并次数

**原理**：`lock xadd` 无竞争也约 20 周期量级，且会把含 payload 首字节的那一行从 S 拖到
M；共享只读对象的读者本可以一直待在 S 态。

**证据**：MSVC 分支一律 `_InterlockedExchangeAdd`（`memory.cpp:48-73`，注释明说
「不追求最弱指令」）；每实参**每对象**一次 share/retain/release。

**改法**（语义不变）：
1. 收窄：retain = relaxed（对象已活着，不需要栅栏）；release = release，归零后 acquire
   fence 再释放（GCC 已是这样，`memory.cpp:60-73`）；
2. **合并**：贵的是 spawn 时对整张实参图做 share。用 5.3「最后使用即移交」
   （`last_use.cpp` 已有分析）把唯一持有的实参**直接移交**，跨任务边界零原子操作；
3. 只读传递继续借用（已是 §5.3 约定）。

**收益**：唯一持有路径的原子操作从「每实参每对象一次」降到 0；共享路径不变。

**验收**：`thesis_atomic_refcount_ops()` 在「spawn 纯函数 + 移交一个唯一 List」的例子里为 0；
6.1 现有测试逐字节不变；TSan 绿。

### 3.10（P1）分配：spawn 三次分配合一 + 分片分配器

**原理**：分配器是存储层次的最底层：全局 malloc 有锁与线程缓存，返回地址不保证同页；
对象分散 → TLB 与预取都变差。

**证据**：`new ThesisTaskBlock`（`sched.cpp:885`）+ `malloc(context)`（`task.cpp:75`）+
`calloc(result)`（`task.cpp:52`）；`thesis_share` 每次 new `std::vector`
（`memory.cpp:392`）；`thesis_alloc` 走 `std::malloc`（`memory.cpp:288`）。

**改法**：TCB + context + result 按「一次分配、三段布局」（两者大小在 spawn 时已知）；
TCB 从 per-worker slab 空闲链表取；`std::malloc` 换 mimalloc（设计 §5.6 已定）；
`thesis_share` 的工作栈用 TLS 复用缓冲（深度 < 64 走内联数组）。

**收益**：每次 spawn 分配 3→1（可测：`thesis_total_allocations`）；同 worker 对象同页。

**验收**：10⁶ 次 spawn 后 `thesis_total_allocations` 增量 ≈ 1/次；RSS 走平；
10 万任务创建/销毁 p99 不变差。

### 3.11（P2）零拷贝与分散聚集

**原理**：每多一次拷贝就多占一倍内存总线带宽；DMA 的本意是「设备直接写进最终位置」。

**证据**：recv 先 `new vector(≤16 MiB)`、读、再 `thesis_bytes_from_raw` 复制
（`net.cpp:344-358` + `bytes.cpp:55-60`）；send 逐段循环（`328-333`）；
HTTP 解析大量 `substr`（`http.cpp:349-397`）。

**改法**：
1. recv 先按上限 `thesis_alloc(THESIS_HEAP_BYTES, n+9)`，把 `recv` 直接写进 `payload+8`，
   成功后按实际长度收缩（或按 4 KiB 取整）。每字节只剩内核→用户一次拷贝；
2. send 用 `writev` / `WSASend` 的 `WSABUF` 数组（头 + 正文分散聚集），不拼接；
3. 解析用 `string_view` + 不复制，只在交付语言值时构造一次 `Text`；
4. 缓冲按 64 B / 4 KiB 对齐，避免跨行、跨页 DMA。

**验收**：新增计数器 `bytes_copies`，1 MiB `http_get` 断言 ≤ 1；大响应峰值 RSS 下降
（估计 30–50%）。

### 3.12（P2）前端流水线与文件 I/O 重叠

**原理**：五段流水线每级都短，串行时 CPU 在等 I/O；应让不同文件的同一级重叠
（数据并行/软件流水），或在编译当前文件时预取下一个（双缓冲）。

**证据**：`cmdTest` / `cmdCheck` 顺序遍历文件（`cli.cpp:453,314`），`load` 用
`ostringstream` 读全文（`245-248`），五段在单线程串行；`imports.cpp` 递归读被导入文件。

**改法**：
1. 文件级并行：worker 池按文件分发，结果**按原顺序归并**输出（快照必须逐字节不变）；
2. 单线程模式也预读下 N 个文件（overlapped `ReadFile` / 线程池），隐藏 I/O 等待；
3. 大文件 mmap（`CreateFileMapping` / `mmap`），词法器直接在映射上扫，省一次拷贝。

**验收**：`thesis test ../examples` 输出与今天逐字节相同；`--jobs=1` 与 `--jobs=N`
退出码/输出一致；墙钟进 `specs/perf` 基线（估计 4–6×，受 JIT 串行段限制）。

### 3.13（P2）指令路径：安全点内联、热类型直连

**原理**：调用与间接分支都是流水线断点；间接分支靠 BTB，类型一多就误预测
（每次约 15–20 周期）。

**证据**：函数入口逐次发 `thesis_safepoint` 调用（`emit_functions.cpp:159-161,251`），
回边 1/256（`157,164-192`）；类型表 visit/drop/equal 都是间接调用
（`memory.cpp:202-203`、`emit_tasks.cpp:34-35`）。

**改法**：
1. 安全点内联成 `load worker; load yield; test; jne cold`，慢路径放 `cold` 块再调
   `thesis_sched_yield`；热路径只有两条 load 和一个可预测分支；
2. 为 `Text`/`List`/内建集合生成**直接**调用版本，表的间接调用只留给动态类型；
3. 回边计数用寄存器（今天用 alloca 槽：每次回边两次内存操作）。

**验收**：`int_loop` 退化从 +2.15% 降到 < 1%（估计）；IR 里 `thesis_safepoint`
调用数下降（单元测试可断言 IR 形状）。

### 3.14（P2）虚拟存储、TLB 与 NUMA

**原理**：TLB 覆盖 = 页大小 × 条目数；10 万任务各一块栈 + 一个 guard 页 = 10 万 VMA；
跨 NUMA 节点访问延迟约 1.5–2×、带宽减半。

**证据**：256 KiB 预留 / 8 KiB 提交（`sched.cpp:117-120`），Fiber 池 64（`221`）；
worker 无绑核；上下文在 spawn 调用者线程分配（`emit_tasks.cpp:150-153`）。

**改法**：
1. 栈按 worker/节点池化复用（`spare` 已有），已增长的栈换 2 MiB 大页
   （`MEM_LARGE_PAGES` / `MADV_HUGEPAGE`），小栈不预提交；
2. worker 绑核（`SetThreadAffinityMask` / `sched_setaffinity`），默认 P = 物理核；
   多路机器按节点分组；
3. 上下文/结果槽在**目标 worker** 上分配，first touch 落在执行者节点；
4. 预留改增长式（触页增长），10 万任务的 VA 记账可降一个量级。

**验收**：`perf stat -e dTLB-load-misses,dtlb_walk` 在 10k 任务基线上下降；
`stack_reserved/committed/RSS` 三个数进 PHASE-6.3 记录；有 NUMA 机器时记录本地/远端比。

### 3.15 观测：把组成指标变成门

已有：`thesis_sched_stats`、`thesis_live_objects`、`thesis_atomic_refcount_ops`、
`THESIS_MEMORY_PROFILE`。补：per-worker 计数（3.5）、`bytes_copies`（3.11）、
park→wake 延迟直方图；CI 加 `perf c2c`（HITM）与 `perf stat`
（cycles/instructions/cache-misses）的**软门**（只记录，发布基准里设阈值）。

---

## 4. 落地顺序

每一步独立通过全部测试；编号对应 §3，最后一列挂到既有工作包。

| 步 | 做什么 | 依赖 | 验收 | 工作包 |
|---|---|---|---|---|
| 1 | 句柄表（3.1） | — | TSan + 连接 churn RSS | 6.2 补丁 |
| 2 | 非阻塞 + poller + park/wake（3.2） | 1 | 三个连接测试 | 6.3 步 5 |
| 3 | 唤醒单播 + 空闲阻塞（3.3） | 2 | 空闲 CPU 门 | 6.3 步 5 |
| 4 | `Worker` 对齐 + yield epoch（3.4） | — | `perf c2c` | 6.3 |
| 5 | 分片计数（3.5） | 4 | 计数一致 | 6.3 |
| 6 | Chase-Lev（3.6）+ MPSC（3.7） | 4、5 | 吞吐基准 | 6.3 |
| 7 | park/wake 等待字（3.8） | 2 | 1 万连接 | 6.3 |
| 8 | spawn 单次分配 + slab（3.10） | — | 分配计数 | 6.1 后续 |
| 9 | 计数收窄 + 移交（3.9） | 8 | 原子操作 0 | 5.3 |
| 10 | 零拷贝（3.11） | 2 | 拷贝计数 | 6.2 |
| 11 | 前端并行/预读（3.12） | — | 输出逐字节 | 2.5 / 工具链 |
| 12 | 安全点内联/热类型直连（3.13） | — | IR 形状 | 2.10 |
| 13 | 大页/绑核/NUMA（3.14） | 3 | `perf stat` | 6.3 |

顺序的三条理由：**正确性先于性能**（1 是 UB）；**I/O 模型先于队列微观优化**
（2、3 决定 P 个线程够不够用）；**布局先于算法**（4 会让 5–7 的基准读数变干净）。

---

## 5. 明确不做

- 不把锁、原子变量、缓存行暴露给语言（不变量 I7）。
- 不做用户态协议栈；第一版不做 io_uring，只留成 poller 的后端。
- 不用「一律原子」或「每对象一把锁」换简单——那是 Swift / 自由线程 Python 付过的账
  （[concurrency-memory-design.md](../concurrency-memory-design.md) §3.1）。
- 不为并发引入 STW：没有追踪式回收，安全点只为公平与取消。
- 不为 NUMA 改语言语义：亲和是运行时的调参，程序看不出。
- 不把「估计」写成「实测」：§3 里的百分比都是目标，落地后由基准回填。

---

## 6. 来源

**组成/体系结构**

- Hennessy & Patterson，《Computer Architecture: A Quantitative Approach》第 4 版全文：
  <https://archive.org/stream/ComputerArchitectureAQuantitativeApproach4thEdition/Computer-Architecture-A-Quantitative-Approach-4th-Edition_djvu.txt>
  （存储层次、Amdahl、Little、多处理器与一致性）
- 中文教材章节（I/O 三种方式：程序查询 / 中断驱动 / DMA）：
  <https://www.hxedu.com.cn/hxeduRes/simplecharacter/1597800348751.pdf>
- Intel 64 and IA-32 优化手册（对齐、伪共享、非临时存储）：
  <https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html>

**缓存与内存序**

- Drepper，《What Every Programmer Should Know About Memory》：
  <https://www.akkadia.org/drepper/cpumemory.pdf>
- McKenney，《Is Parallel Programming Hard?》（perfbook，store buffer / invalidate queue）：
  <https://kernel.org/pub/linux/kernel/people/paulmck/perfbook/perfbook-1c.2025.12.18a.pdf>
- 64 字节缓存行与跨行访问的通行说明：
  <https://stackoverflow.com/posts/34860520/revisions>
- 相邻行预取导致的「128 字节伪共享」（ARM Linux `perf c2c --double-cl` 提交）：
  <http://git.armlinux.org.uk/cgit/linux-arm.git/log/tools/perf/util/sort.h?h=rtc&showmsg=1>

**调度与工作窃取**

- Chase & Lev，《Dynamic Circular Work-Stealing Deque》，SPAA 2005：
  <https://dl.acm.org/doi/10.1145/1073970.1073974>
- Go 运行时 netpoller（阻塞调用的运行时接管）：
  <https://github.com/golang/go/blob/master/src/runtime/netpoll.go>

**内核 I/O**

- `EPOLLEXCLUSIVE` 提交（惊群问题的直接证据）：
  <https://kernel.googlesource.com/pub/scm/fs/fscrypt/linux/+/df0108c5da561c66c333bb46bfe3c1fc65905898%5E%21/fs/eventpoll.c>
- Linux futex 哈希桶实现说明（等待队列分桶）：
  <https://git.kernel.dk/cgit/linux/log/include/linux/futex.h?h=for-4.13/merge&id=bd87b5898a72b1aef6acf3705c61c9f6372adf0c&showmsg=1>
- io_uring 在 DBMS 中的批量/异步模型：
  <https://export.arxiv.org/pdf/2512.04859>
- 透明大页与 TLB：
  <https://www.kernel.org/doc/html/latest/admin-guide/mm/transhuge.html>

**引用计数**

- Choi、Shull、Torrellas，《Biased Reference Counting》，PACT 2018：
  <https://iacoma.cs.uiuc.edu/iacoma-papers/pact18.pdf>
