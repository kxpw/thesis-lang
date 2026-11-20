# 并发 B 期切片：有界通道 + `join_until`

状态：**有界通道与 `join_until` 已整合进 M:N，保留一对一线程回退**。

整合验证：Windows 全量 CTest 69/69、语言示例 1,806 条通过；并发专项另在单 worker M:N 和线程回退模式下通过。通道满发、空收在 M:N 上挂起任务，不占 worker。函数退出先关闭自有通道、广播取消，再逐个等待并销毁。`join_until` 到期会请求取消并等待目标收尾；后续 [资源与传输工作包](../service-transport-design.md) 将 IOCP/WSAPoll/epoll/kqueue 等待接入取消协议，IOCP 必须收完真实完成包才释放操作存储。同步 DNS、其他未接入协议的能力调用和纯计算仍须自行结束。

下文保留原一对一线程切片的历史记录（基线 `70145a8`），其中对 M:N 未实现的表述不是当前状态。
`channel` / `send` / `recv` / `close` 四个原语与 `join_until` 从类型规则一路落到运行期，
拆掉了 6.1 里 `join_until` 的「还没有实现」桩；取消是这条线唯一的跨任务打断点。
**没做**：能力调用的 `Cancelled` 变体、M:N 调度器、确定性调度器、TSan、超时与能力调用的集成
（§4 逐条）。`ROADMAP.md` 与 `specs/STATUS.md` 按约定没有改。

## 范围

[concurrency-syntax-design.md](../concurrency-syntax-design.md) 的**规则七到九**（有界通道的全部写法与语义）
和**规则十四**的第二句（`join_until` 的两种结局），加上规则十三里「`send` / `recv` 上的取消表现为
通道没了」这一半。规则一到七、规则十到十二由 6.1 A 期交付，本切片只补通道带来的三个新挂点
（`T0489`–`T0492`）。

规则十三的另一半——能力调用返回 `Cancelled`、任务沿正常返回路径 `match` 回去——**没有做**，
所以「取消」今天只有一种能被观察到的形态：阻塞在 `send` / `recv` 上的任务看见取消位，
`send` 得 `false`、`recv` 得 `None`。

---

## 1. 落地的东西

| 层 | 改动 |
|---|---|
| 类型模型 | `Ty::channel(elem)`：`Ty::Kind::Resource` + 一个元素类型（不新立 `Kind`）。`displayName()` 会写成 `Channel<Text>`，`==` 比元素类型。`builtinTypeNames()` 加 `Channel` |
| 类型检查 | `channel(...)` / `send` / `recv` / `close` 是内建（用户同名函数优先，和 `join` 一样）。元素类型来自注解或 `channel::<T>(…)`（`T0491`）；容量只认整数字面量且 ≥ 1（`T0489`）；三个操作的第一实参必须是 `Channel<T>`（`T0492`）；只有创建者能 `close`（`T0490`，形参 / 别名 / 非本函数创建的名字同一个码）；通道不能装进 `Task` / 通道的元素类型（`T0475`）、不能在循环体或 `const` 上创建（`T0475`）、不能重新赋值（`T0475`） |
| 发射 | `emit_tasks.cpp`：`emitChannelNew` / `Send` / `Recv` / `Close` / `emitJoinUntil`，以及 `channelDropFor(元素类型)` 生成「原地释放一个元素」的内部函数。`send` 的值先 `thesis_share`，送不进去时那份引用由调用方释放；`recv` 搬走缓冲那一项的引用 |
| 出口清理 | `emit_functions.cpp`：函数体那一层的 `let <名字> = channel(...)` 进 `channelSlots_`，出口**先** `thesis_channel_close`（叫醒阻塞的 send / recv），**再**逐个 `thesis_task_destroy`（取消 + 等收尾），**最后** `thesis_channel_destroy`（drop 残留值 + 释放）。`Channel<T>` 形参不进这张表，所以被调方不销毁借来的通道 |
| 运行期 | 新增 `runtime/channel.cpp` / `channel.h`：有界环形缓冲 + 两个条件变量；`send` 满则等、`recv` 空则等，阻塞时每 2ms 查一次 `thesis_task_cancelled()`；`close` 幂等；`destroy` 先关、再对残留值调编译器的 drop、最后释放；`thesis_live_channels()` 给测试用 |
| 运行期（任务） | `runtime/task.cpp`：`thesis_join_until`（先看任务是否已结束，再看时钟；到点时先置取消位、再等任务真的收尾）、`thesis_task_cancel`、`thesis_task_cancelled`、`thread_local` 的当前任务指针；`thesis_task_destroy` 在出口路径上也先置取消位 |
| 接线 | `jit.cpp`：`thesis_join_until` / `thesis_task_cancel` / `thesis_task_cancelled` / 五个 `thesis_channel_*` 逐条登记（JIT 就是链接器，漏一条就是「AOT 能跑、`thesis run` 不能」——本次正是这样踩了一次，见 §3 注）；`emit_runtime.cpp` 声明同上；`CMakeLists.txt` 把 `runtime/channel.cpp` 编进 `thesis_collections`，新增 `concurrency` CTest 目标 |
| 文档 | `docs/stdlib/builtins.json` 的排除表加 `channel` / `send` / `recv` / `close` 并改写 `join_until` 的理由（它们不是标准库函数）；`python tools/gen_stdlib_docs.py` 重刷 `docs/stdlib/builtins.md`（6 个文件，`--check` 一致）；`specs/reserved-words.md` 的类型名表加 `Channel` |
| 测试 | 新增 `cpp/tests/concurrency.cpp`（22 条断言，两层：原语层直接调运行期、端到端层编译并跑 `examples/channels.ths`）；5 个新错误夹具；`golden` 快照 102 → **107** 条 |
| 例子 | 新增 `examples/channels.ths`，5 条 example |

---

## 2. 语义钉在哪

### 2.1 一个通道 = 一块环形缓冲 + 两个条件变量

`runtime/channel.cpp` 不认识 thesis 的类型：它只知道「容量」「元素字节数」和一个
`void (*)(void *)` 的 drop 回调。`send` 把值**按字节**拷进缓冲，引用所有权同时交给通道；
`recv` 把字节拷到调用方的槽里，所有权一起交出去；`destroy` 对还在缓冲里的每个值调用一次
drop，然后释放。所以「发送者送出之后就不再管那份引用」「销毁时残留值有人释放」这两句话
在运行期是可执行的，而不是约定。

- **容量 < 1 走陷阱**：类型检查已经拒了 `channel(0)`，运行期再遇到就是编译器缺陷，按陷阱处理。
- **`close` 幂等**：出口会再关一次（规则九的配套行为），所以 `close` 里没有「已关」错误。
- **关闭不等于销毁**：关掉之后缓冲里剩下的值仍然能被 `recv` 取走，取空才是 `None`。
  这条在 `concurrency_tests` 里逐条钉住（先 send 两个、关、再 recv 两次成功、第三次 `None`）。
- **出口清理只有一条路**：语言里没有 `return`（它是一个会报错的保留词），函数只有一个
  `fn.return` 块，`when` / `match` 的各支都汇到它，所以「先 close、再收任务、最后 destroy」
  这个顺序对每一条路径都成立，不需要在分支里各加一遍。

### 2.2 取消 = 每 2ms 看一眼取消位

一个任务一个线程（A 期），没有调度器能叫醒阻塞者，所以 `send` / `recv` 用
`condition_variable::wait_for(2ms)` 轮询 `thesis_task_cancelled()`。取消位是
`ThesisTask::cancelled`；`thesis_task_cancelled()` 只在线程自己的 `currentTask` 上回答，
主线程里恒为 0（主线程被 `join_until` 打断这件事不存在，它本来就在等）。

这条是**本切片唯一的取消打断点**：阻塞在能力调用（`fs_read`、`net_recv`）或纯计算里的任务
看不见取消位，`join_until` 到点之后会一直等到它自己结束。规则十三想要的是「能力操作立刻返回
`Cancelled` 变体」，那需要给 `IoError` / `NetError` / `ClockError` 加变体并扫全部 `match`，
见 §4。

### 2.3 `join_until` 的两种结局

先看 `done`（工作线程收尾、释放队列排空之后才置位），再看 `thesis_clock_now_millis(clock)`：
已经结束的任务哪怕过了截止也返回 `Some`（规则十四第二句，消掉一次竞争）。到点时先置取消位、
再等 `done`，所以返回 `None` 时任务一定已经收尾——`thesis_task_destroy` 之后不会再有线程碰通道。

---

## 3. 例子与实测

`examples/channels.ths`（5 条 example）：

- `pipeline(count)`：容量 16，生产者送 `0..count-1`、消费者收 `count` 个求和；两个子任务都
  `join` 之后 `close`，再 `recv` 一次（得 `None`，记 0）与 `send` 一次（得 `false`）——
  这两条都落在返回值里，写坏了会变成 `-1`。`pipeline(4) => 6`，与线程交错无关；
- `leftover(seed)`：送一个 `Text` 进通道就不取，靠出口的 drop 释放；逐例内存检查盯住那一份引用；
- `doubled(n)` + `wait_job(clock, seed)`：`join_until` 的**有界等待正例**——纯计算任务一定在
  截止之前结束，所以拿到 `Some`（`wait_job(fake_clock(0), 21) => 42`）。

命令与实测（Windows 11 / AMD64 / MSVC Release / 仓库内 LLVM 23.1.5）：

| 命令 | 结果 |
|---|---|
| `build.cmd thesis concurrency_tests ...`（前台，`CMAKE_BUILD_PARALLEL_LEVEL=2`） | 成功，`67/67` |
| `ctest --test-dir build -R "concurrency\|^memory\|typed_examples\|^unit$\|corpus\|golden\|stdlib_docs\|docs_codes\|reserved_words\|^cli$"` | **11/11 通过**（107.13 s + cli 41.44 s） |
| `concurrency_tests.exe build/bin/thesis.exe` | **22 条断言全过** |
| `thesis test ../examples`（从 `cpp/` 跑） | **1094 个例子通过**（基线 1089 + 5） |
| `thesis test --leak-check ../examples/channels.ths` | 5 个例子，**0 个不平衡** |
| `thesis run ../examples/channels.ths` | 警告 + `6`，退出码 0；连跑两次逐字节相同 |
| `thesis build <临时项目>` + 跑产物 | 打印 `6`，退出码 0（AOT 侧 `thesis_collections` 里的 `channel.cpp` 跟着静态链进去） |
| `python tools/gen_stdlib_docs.py` / `--check` | 生成 6 个文件 / `生成页一致：6 个文件` |

注：第一次跑 `concurrency` 时端到端那两条是红的，原因是 **JIT 没登记五个 `thesis_channel_*`**
（AOT 侧因为静态库自动带上而看不出问题）。补进 `jit.cpp` 之后转绿——这就是 6.1 记过的
「AOT 能跑、`thesis run` 不能」那个坑，第二次踩。

---

## 4. 没落地的部分（如实记）

| 想做的事 | 今天 |
|---|---|
| 能力调用的 `Cancelled` 变体（规则十三） | **未做**。`IoError` / `NetError` / `ClockError` 都没有这个变体，所以阻塞在 `fs_read` / `net_recv` 上的任务**看不见取消**，`join_until` 到点后会等到它自己返回 |
| M:N 调度器 / 确定性调度器 | **未做**。仍是一任务一线程；并发例子靠「答案与交错无关」+ 固定条数保证确定性，没有调度器重放 |
| 超时与能力调用的集成（规则十四的落点） | **部分**。`join_until` 只对能看见取消位的阻塞点（通道）有效；「睡 5 秒的 `sleep_seconds`」打断不了 |
| 取消打断纯计算任务 | **做不到**（A 期没有抢占，也没有栈展开；规则十六只保证陷阱杀进程） |
| 通道的 drop 回调开销 | 元素不需要 RC 时为 `null`，`destroy` 直接跳过；需要 RC 时每个元素类型生成一个内部函数，`channel` 调用点传指针 |
| 通道登记的范围 | 只有**函数体那一层**的 `let`（循环体 / `const` 在类型检查就被拒了），和 6.1 任务句柄同一条既有模式；`spawn` 的操作数里现造一个通道不是合法写法（规则十），所以没有第二个挂点 |
| TSan / 原子计数整程序读数 | **未做**（Windows + MSVC 无 TSan），与 6.1 的 ①② 同状态 |

---

## 5. 与设计稿的对齐：改了规格哪一边

规则七到九的实际行为与设计稿原文有出入，逐条裁定如下——**改的都是规格正文，代码按本切片的
行为为准**（验收要的是可执行的规则，不是更宽的措辞）：

1. **规则七：容量从「≥ 1 的编译期常量」收窄到「≥ 1 的整数字面量」。** 实现只认
   `ExprKind::Int`（可带一元负号），`channel(2 * 8)` 与 `len(n)` 里 `n` 是 `let` 都被
   `T0489` 拒。理由：「缓冲多少」要能一眼读出来，常量折叠会把「写死的」和「算出来的」混成一件事。
   规格正文与 `codes.h` 的 `T0489` 标题一起改成「整数字面量」。
2. **诊断编号按实现为准。** 设计稿原本给这四条留的是 `T0464`–`T0467`，6.1 落地时那几个号
   已被占用（实际是 `T0475` / `T0476`）；本切片用的是 `T0489`–`T0492`，其中 `T0491`
   （推不出元素类型）与 `T0492`（第一实参不是通道）是实现时补的两个码。`§1.5` 的表格、
   规则二 / 五 / 七 / 九 / 十里的编号、§5 的前提表、6.1 的验收表全部按实际编号改写。
3. **规则八不需要改**：`send` 满则等 / `recv` 空则等 / `close` 幂等 / 关了还有值先取完再 `None`
   ——四条实测与正文一致。
4. **规则九不需要改**：只有创建者能 `close`（形参、别名、非本函数创建的名字都报 `T0490`），
   创建者返回时通道自动关闭（出口先 `close` 再 `destroy`）。补了一句实现约束：通道句柄不能
   重新赋值（`T0475`），所以「本函数创建的名字」和「创建它的那个名字」是同一件事。

---

## 6. 回归

改动 34 个文件（+1324 / −57，含本记录与全部新增文件），其中新增 4 个源文件
（`runtime/channel.cpp` / `channel.h` / `tests/concurrency.cpp` / `examples/channels.ths`）
与 5 个夹具。相关的既有目标
（`unit` / `memory` / `memory_jit` / `typed_examples` / `golden` / `corpus` / `cli` /
`stdlib_docs` / `docs_codes` / `docs_blocks` / `reserved_words`）全部通过，`thesis test ../examples` 从
1089 涨到 1094，说明没有改动既有例子的语义。
