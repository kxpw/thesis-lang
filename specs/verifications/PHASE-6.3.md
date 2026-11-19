# 工作包 6.3：并发 B 期（内存切片 + 设计）

状态：**切片完成，B 期未完成（2026-11-21）**。基线 `50643e6`。
> 2026-11-19 补：M:N 调度器（Fiber 栈）与分批释放已实现，见
> [PHASE-6.3-B.md](PHASE-6.3-B.md) 与 [PHASE-6.3-release.md](PHASE-6.3-release.md)；
> 本页的「未实现」清单只保留当时的状态，不回改。

> 6.3 的四条标准依赖 6.1 的并发运行时（`spawn` / `join`、`share`、原子共享计数、
> mimalloc、A 期调度器）。**main 上还没有 6.1**，所以本工作包交付两样东西：
>
> 1. 不依赖 6.1 内部结构、今天能实测的内存切片：活对象基线进 CTest、十万节点/
>    大集合/闭包链的迭代释放与 RSS 走平、永久对象与只读借用的断言；
> 2. B 期的调度器设计：[mn-scheduler-design.md](../mn-scheduler-design.md)。
>
> **不声称完成 B 期**；10 万连接、1 万并发 p99、换调度器前后 6.1 测试不变、
> 1–16 工作线程线性，全部是设计目标或 C++ 原型证据，不是语言运行时的实测。

---

## 1. 对照 6.3 的四条标准

| # | ROADMAP-DETAIL 6.3 标准 | 今天的状态 | 本工作包给了什么 |
|---|---|---|---|
| ① | 10 万个空闲连接，每个 ≤ 16 KB | **未实现**（没有任务、没有连接、没有 M:N） | 设计预算约 13.6 KiB/连接；虚拟地址 25.6 GiB；见 [设计](mn-scheduler-design.md) §5.1。**不是实测** |
| ② | 1 万并发请求，p99 有上限并进 CI | **未实现**（没有 I/O poller） | 目标 p99 < 10 ms；测法写进设计 §5.2。本机可以测 1 万连接，但没有运行时 |
| ③ | 换调度器前后 6.1 全部测试结果不变 | **无法执行**（main 上没有 6.1 测试） | 运行时四个原语签名不变的设计（`spawn/join/cancel/park`），见设计 §2.2 |
| ④ | 工作线程 1→16，吞吐接近线性 | **语言运行时未实现** | 纯 C++ 固定线程池原型：1→16 实测 10.63×（本机 16 逻辑核），见 §4 |

此外交付了三条今天可观测的内存性质（下节），它们是 B 期「十万任务、内存走平、
共享值只读不计数」的前提。

---

## 2. ① 活对象基线进 CTest

`thesis test --leak-check` 在 1.4 已存在：每例开始前记 `live_objects/live_bytes`，
比较和输出之后清掉临时值，要求两项回到该例开始时的值；内部协议 v2 逐 R/L 配对，
缺失、重复、模式错误都拒绝。**这次没有改检查器**，补的是 CI 覆盖：

| CTest 名 | 标签 | 内容 | 实测 |
|---|---|---|---|
| `live_baseline` | `memory;leak` | 代表性分组 130 例：`closure.ths`、`recursive.ths`、`collections.ths`、`list_ops.ths`、`text.ths`、`ok-memory-ownership.ths`、`ok-recursive-deep.ths` | 130 例，0 不平衡，0.34 s |
| `release_scale` | `memory;release` | `fixtures/phase6/release-scale.ths`：十万节点链、十万元素列表、十万层闭包链、30 轮循环 | 11 例，0 不平衡，0.28 s |
| `memory`（已有） | `memory` | 全部 `../examples` + 百万轮混合值压力 | **1025 例，0 不平衡**；冷启动 23.98 s，热缓存 2.18 s |
| `collections_runtime`（已有） | `memory` | 原生运行时：对象头、永久 0、死亡测试、十万链、大列表、闭包链、RSS 复查 | 通过，1.23 s |

采样理由：全量 1025 例约 24 秒，适合 `memory` 目标而不适合每次提交的快速门；
`live_baseline` 选覆盖闭包环境、递归装盒、集合值语义、列表容量、文本和所有权
夹具的一百多例，几秒内跑完。三份大文件（`tabular` 244 例、`json` 142 例、
`numeric` 105 例）刻意留在 `memory` 的全量里，不重复进快速门。

`ctest -L memory` 现在选中 4 个目标（`collections_runtime`、`memory`、
`live_baseline`、`release_scale`），`-L release` 单选释放规模门，`-L leak`
选逐例基线门。

---

## 3. ② 十万级释放：不爆栈、RSS 走平

### 3.1 原生运行时（`collections_runtime_tests`）

在 1.4 已有的「十万节点链、访问深度 1」之外，本次补了两类宽对象，并给释放访问
加了深度计数：深度恒为 1 表示子对象是**入队后由 `thesis_drain` 处理**的，不是在
`visit` 里递归释放。

| 用例 | 规模 | 断言 | 实测 |
|---|---|---|---|
| 递归链（已有） | 100 000 节点 | 访问 100 000 次、最大深度 1、活对象/字节回基线 | 通过 |
| 大列表（新） | 100 000 个独立 `Text` 元素 | 列表 visit 1 次、深度 1、活对象回基线 | 通过 |
| 闭包环境链（新） | 100 000 层，每层捕获上一层 | 环境 visit 100 000 次、深度 1、活对象回基线 | 通过 |
| RSS 复查（新） | 17 × 100 000 节点构造/丢弃 | 预热后增长 ≤ max(16 MiB, 10%) | 预热 5 799 936 B，峰值 5 947 392 B，门限 16 777 216 B |

释放路径仍是 `runtime/memory.cpp` 的 TLS 工作队列：`thesis_release` 归零入队，
`thesis_drain` 迭代处理，`visit` 期间再入队不递归。**分批释放仍未实现**：今天
`thesis_drain` 一次排空；设计 §3.3 定了上限（256 对象或 64 KiB）与验收
（十万节点链单次最长停顿 < 1 ms），那是 6.3 的实现项，不在本切片。

### 3.2 语言层（`release_scale`）

`cpp/fixtures/phase6/release-scale.ths` 的四类例子：

- `release_chain(100000)`：递归枚举链，字段自动装盒；
- `release_texts(100000)`：唯一持有的大列表逐项 `list_append`；
- `release_closures(100000)`：每层闭包捕获上一层，形成环境链；
- `release_cycles(30)`：30 轮 ×（10 000 + 10 000 + 10 000）= 90 万次构造/丢弃。

`thesis test --leak-check` 打开 `THESIS_MEMORY_PROFILE`，每 10 000 次分配采样
`total_allocations, live_objects, live_bytes, rss_bytes`。实测：

```text
释放规模：1 230 000 次分配，123 个采样
RSS 预热（前 30% 分配之后）= 5 353 472 B
    最小 = 5 218 304 B（-2.5%）
    最大 = 5 488 640 B（+2.5%）
    门限 = 预热值 ±10%
```

（数值随进程工作集基线有几 MB 的正常浮动；一次运行一个值，门限按同一次运行的
预热采样算。）

前 30% 是预热：三个一次性十万级例子会在这一段把堆抬到约 8.6 MB，之后
`release_cycles(30)` 的 90 万次分配/释放不再推高 RSS。用 30% 而不是 1% 是因为
一次性大对象会让早期采样出现合法峰值；`memory` 目标的百万轮渐进压力仍是
「前 1% 后 ±5%」的严格门（见 PHASE-1.4）。

---

## 4. ③ 永久对象与只读传参

### 4.1 永久对象 `refs == 0`

| 对象 | 断言 | 结果 |
|---|---|---|
| `Text` 字面量（栈上夹具，`refs=0`） | bytes 偏移 8；retain/release 后 `refs` 仍是 0；饱和到 `INT32_MAX` 后 retain 粘成 0 | 通过（1.4 已有，本次复核） |
| 永久空列表 `thesis_empty_list()` / `thesis_list_alloc(..., 0, ...)` | 同一地址；`type_index == THESIS_HEAP_EMPTY_LIST`；retain/release 后 `refs` **仍是 0**；活对象/字节不变 | 通过（本次补了「之后仍是 0」的断言） |

编译器侧已有 `cli` 的 `@.text.0` 永久头检查（`i32 0, i32 1, i64 7`），本次未改。

### 4.2 只读传参不动计数

`cpp/tests/fixtures/ir_scalar.ths` 新增两个函数，`ir_scalar` 逐函数统计 IR 里的
计数调用：

| 函数 | 签名 | 函数体 | retain | release | alloc |
|---|---|---|---:|---:|---:|
| `borrow_text_len` | `Text` 形参 | `text_len(word)` | 0 | 0 | 0 |
| `borrow_list_len` | `List<Text>` 形参 | `len(items)` | 0 | 0 | 0 |

**差距（如实记录）**：只读、不保存、不返回时是 0；一旦把形参**返回**或**存进容器**，
仍然是拥有边，今天的发射器会 retain——`keep` 1 次、`pack` 2 次 retain + 1 次 alloc。
这不是漏优化：返回值是拥有的（ABI 契约），接收方要独立一份就必须加一。
B 期真正要的是「把共享配置一路传下去读」这条路径零计数，上面两行钉住了它；
跨任务后的原子路径归 6.1 的 `share`，今天负数计数直接 trap。

---

## 5. ④ 固定线程池原型（设计证据）

`cpp/tests/scheduler_proto.cpp`，CTest `scheduler_proto`，标签 `design`。
不链接编译器、不碰 `runtime/`、不改语言语法；删掉它不影响设计文档。

- **队列形状**：P 个 worker；每线程本地双端队列（自己压尾、取尾 LIFO），空闲时
  从别的 worker 队头批量偷一半（FIFO），外部投递走全局 MPSC；worker 内
  `spawn` 压自己的本地队列。
- **正确性**：20 000 个任务（10 000 全局 + 4 个扇出任务各压 2 500 本地）
  恰好各执行一次。实测本地队列取走 9 985、全局取走 10 004、窃取事件 15 次
  （其中 4 个任务被二次窃取，所以事件数大于「靠窃取直接执行」的任务数）。
- **吞吐**（256 个 CPU 任务，每任务 200 000 次累加；只记录、不设门槛）：

| workers | 毫秒 | 加速比 |
|---:|---:|---:|
| 1 | 70.23 | 1.00× |
| 2 | 36.33 | 1.93× |
| 4 | 18.76 | 3.74× |
| 8 | 9.72 | 7.22× |
| 16 | 6.61 | 10.63× |

机器：Windows 11、AMD64、16 逻辑核、LLVM 23.1.5、MSVC Release。测试时同机还有
其它构建任务，数字只作趋势证据；P=16 时受物理核/超线程与共享负载限制，10.63×
低于线性是预期的。**这是 C++ 原型的数字，不是 thesis 语言运行时的吞吐。**

---

## 6. 设计交付

新增 [specs/mn-scheduler-design.md](../mn-scheduler-design.md)：

- M:N：固定 P 工作线程、本地双端队列、批量窃取、全局 MPSC、任务控制块与
  `spawn/join/cancel/park` 四个运行时原语（A/B 两期签名相同，这是 ③ 的实现基础）；
- 虚拟栈：256 KiB 预留、8 KiB 初始提交、保护页、16 字节对齐、Win64 TEB/SEH
  约束；不搬栈；32 位与 wasm 不支持；
- 安全点：函数入口 + 循环回边，只为公平与取消，没有 STW；纯循环退化 < 2% 的门；
- I/O 轮询：Windows IOCP / Linux epoll / kqueue；能力参数是「运行时拥有每个可能
  阻塞点」的前提；外部 C 调用走独立阻塞池；
- 十万空闲连接预算约 13.6 KiB/连接（虚拟地址 25.6 GiB）、1 万并发 p99 < 10 ms、
  1–16 线程线性（P=8 ≥ 6.0×、P=16 ≥ 10.0×）的目标与测法；
- 落地 7 步与每步验收、未实现清单、风险与逃生方案（Windows Fiber、降低栈预留、
  回边采样、水平触发 epoll）。

设计里明确标注「未实现」的：`spawn`/`join` 语法与代码生成、负数原子共享计数、
`share`、mimalloc、M:N 调度器、虚拟栈、安全点、I/O poller、分批释放、显式冻结。

---

## 7. 回归

改动只在测试与文档：`cpp/tests/runtime_type_resolver.cpp`（释放深度计数）、
`cpp/tests/runtime_test_types.h`、`cpp/tests/memory_runtime.cpp`、
`cpp/tests/ir_scalar.cpp`、`cpp/tests/fixtures/ir_scalar.ths`、
新增 `cpp/tests/live_baseline.cpp`、`cpp/tests/scheduler_proto.cpp`、
`cpp/fixtures/phase6/release-scale.ths`、`cpp/CMakeLists.txt`（三个新目标 + 标签）、
新增本文件与 `specs/mn-scheduler-design.md`。**编译器与运行时实现没有改一行**。

验证命令（`cpp/`）：

```sh
thesis test --leak-check ../examples            # 1025 例，0 不平衡
ctest --test-dir build -R "live_baseline|release_scale|collections_runtime|ir_scalar|scheduler_proto"
ctest --test-dir build                           # 全量
```

结果：

```text
1025 个例子通过；内存检查：1025 个例子，0 个不平衡
40/40 CTest 通过，总耗时 541.03 s
其中相关目标：collections_runtime 0.74 s、memory 5.50 s、ir_scalar 1.25 s、
             live_baseline 10.57 s、release_scale 3.48 s、scheduler_proto 2.95 s
标签：memory=4 个、leak=1 个、release=1 个、design=1 个
```

`live_baseline` 直接跑约 0.5 s；全量 CTest 时同机还有别的构建任务，所以记 10.57 s。
构建侧有一处环境噪音：8 个 agent 并发时 `build.cmd` 的 `%TEMP%\vcvars.log` 会被
别的进程占用，导致某次 `cl` 找不到 `INCLUDE`（C1034）；把 `TEMP/TMP` 指到私有目录
后全量构建通过，**与本次改动无关**。

---

## 8. 全量 CTest 实测

2026-11-21，最终工作区（含本文件所述改动），`ctest --test-dir build`：

```text
40/40 Test 通过
100% tests passed, 0 tests failed out of 40
Total Test time (real) = 541.03 sec

Label Time Summary:
design     =   2.95 sec*proc (1 test)
leak       =  10.57 sec*proc (1 test)
memory     =  20.29 sec*proc (4 tests)
release    =   3.48 sec*proc (1 test)
```

新增的三个目标全部通过：`live_baseline`、`release_scale`、`scheduler_proto`；
原有 37 个目标（含 `memory` 的 1025 例逐例 leak-check）全部通过。

---

## 9. 没有做 / 不能声称的

- 6.3 四条标准本身：① 10 万连接内存、② 1 万并发 p99、③ 换调度器前后 6.1
  测试、④ 语言运行时的 1–16 线程线性——全部没有实现或无法执行。
- 分批释放：今天一次排空；只有迭代释放（不爆栈）与 RSS 走平的实测。
- 10 万连接、百万任务、90 天注册表服务端：没有压测环境，只有设计预算。
- 永久对象的「显式冻结大对象」没有；只有字面量与永久空列表的 `refs == 0`。
- 只读借用只在「不保存、不返回」时零计数；拥有返回/存入容器仍 retain（正确行为）。
