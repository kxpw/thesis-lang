# 工作包 6.1：并发 A 期

状态：**A 期核心完成，ROADMAP-DETAIL 的 5 条标准未全部通过（2026-11-19）**。
基线 `50643e6`。一对一线程的 `spawn` / `join`、任务边界的 `thesis_share` 标记、
三态引用计数与零原子路径已经落地并可运行；M:N 调度、确定性调度器、虚拟栈、
TSan、mimalloc、取消、通道、`join_until` 的运行期**没有实现**。

## 范围

`ROADMAP.md` §3 的 6.1：「一对一线程、共享状态与原子路径、跨任务标记、mimalloc、
确定性调度器。结构化的任务（子任务不会活过父任务）、取消、超时（经 `Clock` 能力）」。
写法与类型规则见 [concurrency-syntax-design.md](../concurrency-syntax-design.md)，
内存约定见 [concurrency-memory-design.md](../../concurrency-memory-design.md) §7 / §8 / §12。

ROADMAP-DETAIL §6.1 的五条标准逐条对照：

| # | 标准 | 今天的状态 |
|---|---|---|
| ① | 不开任务的程序里原子指令执行次数为 0（运行时计数器） | **原语级通过**：`thesis_atomic_refcount_ops()` 由 `collections_runtime` 的 `memory_runtime` 用例钉住；没有整程序的 CLI 读数 |
| ② | 全部并发测试在 TSan 下无报告 | **未做**：Windows + MSVC 没有 TSan，也没有另建 clang/TSan 构建 |
| ③ | 并发 example 在确定性调度器下重复 1000 次结果相同 | **未做**：没有确定性调度器；手工连跑两次结果相同（§3） |
| ④ | 父函数返回时没有存活的子任务——由运行时断言 | **结构上成立，断言未接**：每个句柄在函数出口 `thesis_task_destroy`（必要时 join）；`thesis_live_tasks()` 已提供但没有在出口断言 0 |
| ⑤ | 取消之后活对象数回到基线 | **未做**：取消不存在，`join_until` 只到类型检查 |

设计稿里的四条资源诊断编号是 `T0464` / `T0465`；6.1 实际使用 **`T0475` / `T0476` /
`T0477`**（`T0478` 留给 6.4 的 Json）。`T0475` 与 6.2 共用，合并由主线处理。

---

## 1. 落地的东西

| 层 | 改动 |
|---|---|
| 词法 | `spawn` 从保留词升格为真关键字（`kKeywords` 28 个、`kReservedWords` 4 个） |
| 语法 | `spawn 调用` 是表达式；操作数必须是一次调用，否则 `T0476`；`join` / `join_until` 仍是内建名，不是关键字（用户同名函数优先） |
| AST / 类型模型 | `ExprKind::Spawn`；`Ty::Task`（运行期是不透明 `ptr`，`element` 是 `T`） |
| 类型检查 | `spawn` 只能做函数体那一层 `let` 的初值；结果不能是 Unit；目标只能是用户函数；句柄逃逸 `T0475`；`join` 实参必须是 `Task<T>`（`T0477`）；绑了必须 join 或往下传（`T0476`） |
| 发射 | 新增 `emit_tasks.cpp`：上下文打包、实参 `thesis_share`、工作线程入口 thunk、结果缓存析构、`join` 取值；函数出口逐个 `thesis_task_destroy` |
| 运行期 | 新增 `runtime/task.cpp` / `task.h`：`std::thread`、一次性 join、结果槽缓存、线程创建失败即陷阱、工作线程退出前排空释放队列且不写内存采样 |
| 内存 | `memory.cpp` / `memory.h`：三态计数（正 = 本地、负 = 共享、0 = 永久）、`thesis_share` 显式工作栈标记、进程级共享账目、原子加减、共享列表写时复制、原子操作计数器 |
| 接线 | `jit.cpp` 注册 `thesis_share` / `thesis_task_context_new` / `thesis_spawn` / `thesis_join` / `thesis_task_destroy`；`emit_runtime.cpp` 声明同上；`CMakeLists.txt` 编入 `emit_tasks.cpp`、`task.cpp` |
| 文档 | `docs/stdlib` 把 `join` / `join_until` 记为语言级原语（17 个显式排除名）；`specs/reserved-words.md` 关键字表更新 |
| 测试 | `grammar` 的 `spawn` 产生式改为「可解析」；`reserved_words` / `explain` / `unit` 随关键字升降级调整；`memory_runtime` 增加三态计数断言；新增 4 个错误夹具，`golden` 92 → **96** 条 |
| 例子 | 新增 `examples/concurrency.ths`，5 条 example |

---

## 2. 语义钉在哪

### 2.1 一个任务 = 一个 `std::thread`

`runtime/task.cpp` 不建池、不偷任务、不复用线程：`thesis_spawn` 直接构造
`std::thread`，句柄保存线程、结果槽与析构函数。`thesis_join` 只 join 一次，之后
返回缓存的结果槽指针，所以同一个句柄可以 `join` 多次（每次拿到一份独立的
结果值，见 2.2）。

- **线程创建失败不降级**：`std::thread` 构造抛异常时释放上下文与结果槽，然后
  `thesis_trap("无法创建任务线程")`。不允许悄悄改成在父线程里内联执行——那会
  改变「任务是否真的并发」的语义。
- **结果槽在 `calloc` 里清零**：工作线程若在写结果前触发陷阱，进程反正退出，
  但析构函数读到的不是未初始化内存。
- **工作线程退出前**：`thesis_memory_profile_disable_thread()`（否则会截断主线程
  正在写的采样文件）→ `thesis_drain()` 排空本线程的释放队列。释放队列是线程
  本地的，不排空就丢账（内存设计 §5.5 / §12 第 8 步）。

### 2.2 任务边界的值：一律标记，不做小对象拷贝

`emit_tasks.cpp` 对每个 `spawn` 结点生成两个内部函数：

```text
__thesis_task_body_N(ptr ctx, ptr result)   工作线程入口
__thesis_task_drop_N(ptr result)            句柄销毁时释放缓存结果
```

父任务启动前：

1. `thesis_task_context_new` 在堆上开上下文，实参按值逐个拷入（每一份都是自有
   引用；缺省参数在父任务里求值，时刻与普通调用一致）；
2. 对每个跨界的实参对象图调用 `markShared`：它走 `valueVisitFor` + 一条内部
   visitor `__thesis_edge_share`，对每条托管边调 `thesis_share`；
3. 调 `thesis_spawn`，把入口、上下文、结果大小、结果析构交过去。

工作线程：从上下文逐个 load 实参 → 调用目标函数 → 结果写进结果槽 → 对结果槽
再做一次 `markShared`（结果是在工作线程上分配的，账必须挪到进程级）→ 释放
上下文里未被被调方收养的实参。

`join` 返回的是结果的一份**新引用**：句柄自己缓存一份，`copyValue` 再 retain
一份给调用方；句柄销毁时 `__thesis_task_drop_N` 释放缓存的那一份。所以
「先 join 后函数返回」与「join 两次」都不会二次释放。

**没有做小对象拷贝阈值**（设计 §7 第 2 条）：所有跨界实参一律标记共享。

### 2.3 三态计数与零原子

| `refs` | 含义 | 加减方式 |
|---|---|---|
| `> 0` | 任务本地，只有一个线程会改 | 普通 `++` / `--` |
| `< 0` | 共享，绝对值是计数 | `_InterlockedExchangeAdd`（MSVC）/ `__atomic`（GCC/Clang）；加一宽松、减一释放、归零补获取栅栏 |
| `0` | 永久（字面量、永久空列表、计数溢出后粘住） | 不计数、不释放 |

- `thesis_share` 沿类型表的 `visit` 走整张对象图，用**显式工作栈**而不是递归；
  碰到 `refs <= 0` 就停，所以是单向、幂等的。标记本身是普通写入，不计入原子
  操作计数。
- 标记时把这一份对象从线程本地账目挪到进程级 `sharedObjects` / `sharedBytes`；
  最后一个引用可能在任意线程上归零，所以共享账目必须是进程级的。
- 共享计数溢出粘成 `INT32_MIN` 而不是 0（0 是永久，会和共享对象的手写竞争）。
- 共享列表上的 `thesis_list_append_take` 走写时复制：仍在共享的缓冲区上追加
  必须拷贝，原值不动。
- **零原子保证的可测形式**：`thesis_atomic_refcount_ops()` 统计本线程执行的
  原子引用计数操作（共享对象的加/减各一次）。`memory_runtime` 用例在普通分配、
  `thesis_share` 标记之后断言它仍是 0；不 spawn 的程序根本不会进入
  `thesis_share` 或原子加减路径。

### 2.4 三条诊断与四个夹具

| 码 | 含义 | 夹具 | 实际输出（`thesis check`） |
|---|---|---|---|
| `T0475` | 任务句柄出现在不允许的位置 | `err-task-escapes.ths` | `函数 leak 不能返回任务句柄 Task<Int>` |
| `T0476` | `spawn` 位置不对 / 句柄没人用 | `err-spawn-arg.ths` | `spawn 只能写在 let 的初值位置` |
| `T0476` | 同上 | `err-task-not-joined.ths` | `任务句柄 t 绑了但没人用` |
| `T0477` | `join` 的参数不是句柄 | `err-join-not-task.ths` | `join 的参数是 Int，不是任务句柄` |

`T0475` 的其它挂点在同一层检查，没有各配一个夹具：返回值（有夹具）、
`List` / `Map` / `Set` 元素、枚举字段、闭包捕获、`Task` 自身类型实参、
`Fn` 的参数与返回、打印句柄。手工抽验 `List<Task<Int>>` 报
`任务句柄不能装进 List：List<Task<Int>>`。

`golden` 快照从 **92 条增加到 96 条**，四条新记录的命令、退出码、stderr 与
上面一致。

---

## 3. 例子与实测

`examples/concurrency.ths` 用两个纯函数演示任务：

- `double` / `label`：被 spawn 的纯函数；
- `sum_two(a, b)`：两个任务各翻倍一半，`join` 后相加（`sum_two(20, 22) => 84`）；
- `two_labels(a, b)`：结果是 `Text`，验证值跨任务按值取回；
- `main` 里再套一层 `spawn sum_two(...)`，`join` 后打印。

共 **5 条 example**（`double` 1、`label` 1、`sum_two` 2、`two_labels` 1；`main` 没有
example，只有警告）。

命令与实测（Windows 11 / AMD64 / MSVC Release / 仓库内 LLVM 23.1.5）：

| 命令 | 结果 |
|---|---|
| `build.cmd`（全量，前台） | 成功，`179/179` |
| `thesis run examples/concurrency.ths`（连跑两次） | 两次输出逐字节相同：警告 + `84`，退出码 0 |
| `thesis test examples` | **1030 个例子通过**（基线 1025 + 新增 5） |
| `thesis test --leak-check examples/concurrency.ths` | 5 个例子，**0 个不平衡** |
| `ctest --test-dir build --output-on-failure` | **37/37 通过**，总耗时 342.65 s |
| `ctest --test-dir build -R "^collections_runtime$"` | 通过（0.16 s）——`memory_runtime.cpp` 编在这个目标里，含三态计数与零原子断言 |
| `ctest --test-dir build -R "^memory$"` | 通过（28.11 s）——全部 examples 的逐例 leak-check |

两次运行的完整输出：

```text
warning: fn main 没有 example —— 例子就是这个函数的规格
84
```

另外用两个**未入库**的临时文件做了手工验证：

- `Text` 实参交给任务、由工作线程释放最后一个共享引用：例子通过，leak-check
  2 个例子 0 不平衡；
- 同一个句柄 `join` 两次（`join(t) + join(t)`）：结果正确，0 不平衡。

---

## 4. 回归

补丁改动 36 个文件（+671 / −68，不含本记录），核心是：

- 编译器：`lexer.cpp`、`parser.cpp`、`ast.*`、`ty.*`、`types_call.cpp`、
  `types_check.cpp`、`types_infer.cpp`、`types_recursive.cpp`、
  `types_resolve.cpp`、`types_internal.h`、`emit*.cpp`、`emit_internal.h`、
  `emit_tasks.cpp`（新）、`jit.cpp`、`imports.cpp`、`codes.h`；
- 运行期：`runtime/task.cpp`（新）、`task.h`（新）、`runtime/memory.*`；
- 测试与夹具：`unit`、`grammar`、`reserved_words`、`explain`、
  `memory_runtime`、`diagnostics.golden.json`、4 个 `fixtures/err-*.ths`；
- 文档：`docs/stdlib/builtins.*`、`specs/reserved-words.md`。

全量 37 个 CTest 目标全部通过。没有为了变绿而放宽与 6.1 语义无关的断言；
`memory_runtime` 删掉的是 `negative-retain` / `negative-release` / `negative-unique`
三个「负数引用即致命」的死亡用例——6.1 起负数表示共享，继续要求它们死才是错的。
`docs_blocks` 本次没有出现 `%TEMP%` 竞争导致的假失败。

---

## 5. 没有做到 / 不能声称的

- **M:N 调度**：没有工作线程池、本地队列、窃取、全局 MPSC。一个任务一条 OS 线程，
  任务数没有上限。
- **确定性调度**：没有调度器，也没有「重复 1000 次」的测试。例子只连跑两次，
  结果相同是值语义 + `join` 的结果，不是调度确定性的证据。
- **虚拟栈**：没有预留/提交/保护页，工作线程用 OS 默认栈。
- **TSan**：MSVC 工具链没有 TSan，没有另建 clang/TSan 构建；数据竞争没有工具证据。
- **mimalloc**：没有引入依赖，仍用 `std::malloc` / `std::free`。
- **取消与超时**：没有取消；`join_until(t, clock, deadline_ms)` 只做到解析与类型
  检查（3 个参数、返回 `Option<T>`），发射期直接报
  `join_until 在 6.1 A 期还没有实现`，不会生成半成品。
- **Channel**：语言层完全没有 `Channel<T>` / `channel` / `send` / `recv` / `close`；
  `Channel` 只是 `host.cpp` 里和语言无关的宿主 IPC 类。`T0475` 消息里提到的
  `Channel` 类型实参是为将来预留的说法。
- **标准 ④ 的运行时断言**：`thesis_live_tasks()` 实现了，但没有在函数出口
  `assert == 0`；目前靠「每个句柄都在出口 destroy」的结构保证。
- **小对象拷贝优化**：所有跨任务实参一律 `share` 标记。
- **`Task` 句柄作为实参跨任务传递的并发安全**：类型层允许把句柄传给别的函数
  （由被调方 join），但同一个句柄被两个线程同时 `join` 没有互斥；6.1 不建议
  跨任务传句柄，这条没有专门的检查或测试。

---

## 6. 遗留风险

1. **线程本地内存统计的盲区**：`thesis_live_objects()` = 本线程本地账 + 进程级
   共享账。工作线程上尚未共享的本地对象，主线程看不到；`--leak-check` 的采样
   点也在主线程。工作线程退出前的 `thesis_drain` 能排空已归零的对象，但真正
   漏掉的线程本地对象不会被父线程的检查发现。
2. **工作线程不写采样文件**：`THESIS_MEMORY_PROFILE` 只记录主线程的分配；任务的
   分配不计入采样曲线。这是为了避免两个线程同时写同一个文件，不是完整的统计。
3. **共享对象跨线程释放**：实现走进程级账目 + 原子减，工作线程退出前排空队列；
   结果 `Text` 从工作线程回到父线程的路径由 `two_labels` 覆盖，`Text` 实参在
   工作线程归零的路径只做了临时文件手工验证，没有进仓库回归。
4. **一任务一线程**：线程创建失败直接陷阱（不降级）；大量任务会耗尽线程资源。
5. **工作线程里的陷阱**：和主线程一样终止整个进程，没有取消或局部收尾。
6. **设计稿状态陈旧**：`specs/concurrency-syntax-design.md` 头部仍写「设计稿，未实现」，
   诊断编号仍是 `T0464` / `T0465`；实现已经落地一部分并使用 `T0475`–`T0477`。
   合并时若要改设计稿状态，以本记录为准，不要改诊断编号。

## 7. 未完成项

- 取消、`join_until` 的运行期与「取消后活对象回基线」；
- `Channel<T>` / `channel` / `send` / `recv` / `close` 与有界缓冲；
- M:N 调度器、确定性调度、虚拟栈；
- TSan 门（需要非 MSVC 构建）；
- mimalloc；
- 函数出口的 `thesis_live_tasks() == 0` 运行时断言；
- 跨任务传句柄的并发限制或检查；
- 线程本地内存统计的汇总（目前只汇总共享部分）。
