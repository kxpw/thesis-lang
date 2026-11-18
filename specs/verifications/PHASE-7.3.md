# 工作包 7.3：交互（example workbench）

状态：**完成（2026-11-18）**。设计稿
[example-workbench-design.md](../example-workbench-design.md) 先于实现合入。

## 范围

ROADMAP-DETAIL §8 的 7.3 两条验收：

| 标准 | 结果 |
|---|---|
| ① 改函数体后相关的 example 在 **200 ms 内**重跑 | ✅ 中位数 **43.5 ms**（12 次，改函数体 → 新结果出现在 stdout） |
| ② 试出来的调用**一键存成 example**，存下来的文件通过 `check` | ✅ `thesis example add` 写完即验；落盘后 `check` 通过、`test` 里出现并 pass |

一条命令都没有新增语法：`thesis workbench` 与 `thesis example add` 都是**批处理**，
不读表达式、不维持求值状态——按设计稿 §2 的立场，这是「REPL 的替代」而不是「REPL
的复制」。

## 这一包的关键决定

### 1. 为什么必须走进程内 JIT

先量，再决定。单文件（`examples/greet.ths`）：

| 路径 | 实测 | 花在哪 |
|---|---|---|
| `thesis check` | **70 ms** | 其中 **58 ms 是 `thesis.exe` 进程启动**，实际工作 **≈12 ms** |
| `thesis test` | **620–730 ms** | 那 12 ms + 出 `.obj` + **clang 链接** + 起子进程跑 exe |
| `clang --version`（只起一次 clang） | **92 ms** | 光进程启动 |

也就是说：前端 + 推断 + 发 IR 只占 **≈12 ms**，剩下的六百多毫秒**全是链接那一套**。
所以 200 ms 不可能靠「把 `thesis test` 起在循环里」达到，必须一个字节的 `.obj` 都不写、
一次链接都不做。落地就是 7.1 已经修好的那条路：常驻进程 +
`JitSession`（进程内 ORC JIT）。`emitProgram` 发出的 `__thesis_test` 驱动本来就挂在
`main` 上，JIT 直接跑它，结果写进临时报告文件，再用现成的 `readExampleReport` 读回来。

**7.1 的编译缓存没有复用**：它缓存的是「这份源码 → 这个局面」的整份编译结果，而
workbench 每一轮的源码都不同，命不中。省时间的是「不链接」和「只编受影响的例子」。

### 2. 「相关的 example」口径（设计稿 §3）

判定的对象是一个文件的顶层函数（含 `impl` 方法）：

1. 整文件重新走前端 + 推断（≈12 ms，不能省：任何一行都可能改到类型）。
2. 每个函数一份**语义摘要**：签名 + `prelude` + `clause` + `example`，加每个表达式
   节点的具体类型。**注释、空行、缩进不进摘要。**
3. 摘要变了的 = `changed`。
4. 函数**行区间之外**的字节变了（顶层 `const` / `enum` / `import` / `extern` /
   `trait`）→ 保守**全跑**。
5. 否则沿**调用者**关系传递闭包（`g` 的正文里出现 `f` 的名字，`g` 是 `f` 的调用者）。
6. 只把受影响函数的 example 交给发射器。

这条口径是可测的纯函数：`cpp/tests/workbench.cpp` 的 `plan_*` 七条用例断言集合本身，
`cpp/tests/workbench_scope.ps1` 在真进程上再验一遍。

### 3. 一键存 example（设计稿 §4）

`thesis example add <文件> <函数> "<调用>" [<期望值>]`：

* 省略期望值时**真的跑一次**，把返回值的显示文本写进去。
  * 目标是 `Int` 时写 `42`，是 `Text` 时写 `"hello, Bob"`——显示文本本来就是能写进
    example 的形式。
  * 函数已有 example 时借它的一条期望值当占位（同一个函数的 example 返回类型相
    同，所以任何类型通用）；一条都没有时按推断出的具体类型现造一个同型常量
    （Int → `0`、Text → `""`、List → `[]`、Option → `None`、Result → `Ok(…)`）。
* 写进去的位置：**`intent` 的下一行**。顺序固定是 `intent → example* → prelude →
  clause+`，例子之间的先后没有语义。缩进照 `intent` 那一行。
* **落盘之前先跑一遍**：（一）真跑一次这条新 example，比值相等，（二）用**全新
  AST** 跑一遍 `check` 的后半段。任何一步不过都**不写文件**，诊断原样透出。
  用户显式给错期望值时，文件一个字节都不动（`cpp/tests/workbench.cpp` 的端到端
  用例里有一条专门断言这件事，比的是写入前后文件的哈希内容）。

## 实现时撞到的两件事（都改进了实现，值得记下来）

1. **`example` 必须调用「它所属的那个函数」**（`checker.cpp` 的
   `ExampleWrongCallee`）。设计阶段打算用「合成一个探针函数、把调用挂在它身上」，
   这条路被检查器当场拒绝。结果是探针只能**长在目标函数身上**——把这条 example
   真的插进去、编译、只跑这一条、丢掉源码。好处是探针路径和真正的写入路径变成
   了**同一段代码**（`insertExample`），少一份会飘的实现。

2. **`intent` 是每个函数的强制要求**（`MissingIntent`，`impl` 里的方法也一样）。
   所以 `insertExample` 里原本写的「没有 intent 时插在函数体第一行之前」是**死
   代码**，已经删掉，换成一个断言式诊断。同理 `withProbeFunction` 里给合成函数
   补 `intent` / 返回类型 / `otherwise` 的那些行本来也是被这条规则逼出来的。

* **写完即验 → 改成「落盘之前先跑一遍」**：最初的实现是先 `check` 通过就写文件、
  写完再跑一遍确认，结果是**用户显式给错期望值**时文件已经被改坏了（实测确认：
  哈希变了）。改成落盘之前就（一）真跑一次这条 example、（二）用全新 AST 跑一遍
  `check` 的后半段，任何一步不过都**一个字节都不写**。

  （顺带记一个自己撞的坑：在同一份 AST 上先 `checkBackend` 再跑 example，第二次
  类型推断看不到已经定型的 example 节点，报「example missing concrete types」；
  所以现在是**两次全新编译、各只推断一次**，各 ≈12 ms，换两个独立保证。）

## 实测结果

- **延迟（验收①）**：`cpp/tests/workbench_latency.ps1`，12 次「改一个函数体 → 新结果
  出现在 stdout」：

  | 样本 | 第 2 … 13 轮 |
  |---|---|
  | 第一次（ms） | 42.4 / 53.8 / 55.5 / 44.1 / 29.2 / 42.7 / 43.4 / 61.9 / 26.9 / 42.8 / 43.5 / 53.2 |
  | **第一次中位数** | **43.5 ms**（最小 26.9 / 最大 61.9） |
  | 第二次（ms） | 43.4 / 44.4 / 46.3 / 42.4 / 43.9 / 55.6 / 28.5 / 45.2 / 42.8 / 44.3 … |
  | **第二次中位数** | **43.6 ms**（最小 27.0 / 最大 55.6） |

  两次独立跑，中位数 43.5 / 43.6 —— 这个数**含 `--poll=20` 的轮询间隔**和观测脚本
  2 ms 的轮询粒度，是「改完到看见结果」的端到端时间。上限 200 ms 有 4 倍余量。

  首轮（首次全跑，含 `thesis.exe` 启动）**23 ms**；之后每轮在进程内只做
  「前端 + 推断 + 发 IR + JIT 出机器码 + 执行 + 读报告」。

- **口径（验收①的「相关」二字）**：`cpp/tests/workbench_scope.ps1` 在真进程上：

  | 改动 | workbench 的判定 | 实际重跑 |
  |---|---|---|
  | 改 `farewell` 的函数体 | 只跑受影响的 | **1** 个 example（只有 farewell） |
  | 改 `greet` 的函数体 | 只跑受影响的 | **2** 个 example（greet + 调它的 shout） |
  | 改顶层 `const` | 函数之外的字节变了，全跑 | **3** 个 example |
  | 只加一行注释 | 没有受影响的 example | **0** 个 |

- **一键存（验收②）**：`examples/greet.ths` 上试 `greet("Bob")`：

  ```text
  $ thesis example add examples/greet.ths greet 'greet("Bob")'
  试出来的调用 greet("Bob") => "hello, Bob"
  返回类型 Text
  added  examples/greet.ths 第 4 行：example greet("Bob") => "hello, Bob"
  ```

  然后 `thesis check` 该文件 **1 个文件通过**，`thesis test` **3 个例子通过**（原来
  两条 + 新的那条）。一条 example 都没有的函数也验过：`fn double(n: Int)` 上试
  `double(21)`，写进去 `example double(21) => 42`，`check` 通过、`test` 通过。

- **`ctest`**：**26/26 通过**（新增 `workbench` 目标，**18 条用例、0 失败**；其中一条
  是端到端——真起 `thesis example add` 与 `thesis check`，两条都不需要 clang）。
- **`thesis test examples`**：**737 条**逐例通过（没有新增 example 文件；这一包只
  新增工具、不改语言）。
- **`thesis check examples`**：**42 个文件通过**（51 条警告）。

## 未在本包内完成

- **多文件项目**：一次只跟一个 `.ths`。`import` 进来的模块照样编译（依赖它的
  example 在同一份 IR 里），但**不监听它们的改动**——跨文件失效分析属于
  「增量编译」（6.8），不属于 7.3。
- **文件系统通知**：轮询 `mtime + size`，没有接 `ReadDirectoryChangesW` / `inotify`。
  收益只是省掉 20 ms 的轮询间隔。
- **TUI / 编辑器面板**：「旁边的例子」那一半归 3.3 的语言服务器；这一包只提供
  「改了就跑、结果在 stdout」的批处理，外加 `--json` 给编辑器接。
- **陷阱隔离**：进程内 JIT 跑的就是宿主自己，`thesis_trap` 是 `std::_Exit(70)`，
  一个除零的 example 会让 workbench 退出。要隔离就得开子进程，而子进程启动本身
  就要六十多毫秒，把这 200 ms 的预算花掉一大半——按设计稿 §6 明确不做。
- **`example add` 的期望值**：返回类型是记录、闭包这类造不出占位常量的，需要显式
  给出第二个位置参数；这不是缺陷（那类值本来也不能做 example 的常量期望值），
  但提示信息里已经写明怎么给。