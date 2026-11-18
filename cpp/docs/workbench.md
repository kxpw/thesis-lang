# example workbench（ROADMAP 7.3 交互）

> 设计稿：[specs/example-workbench-design.md](../../specs/example-workbench-design.md)（先于实现合入）。
> 验收记录：[specs/verifications/PHASE-7.3.md](../../specs/verifications/PHASE-7.3.md)。

这是一个**以 example 为中心**的交互环境：改函数体，旁边的例子立刻重跑；试出来的
调用一键存成 example。它是 REPL 的替代，不是 REPL 的复制——**不做 REPL**。

理由很简单：REPL 的一次交互产物是「进程内存里的一次求值，退出即消失」，而 thesis
的 example 是「写进源码、`check` 与 `test` 都看得见的规格」。要的是后者的实时化，
不是把前者的语法搬过来。

## 两条命令

```text
thesis workbench <文件> [--poll=<毫秒>] [--once] [--json]
thesis example add <文件> <函数> "<调用>" [<期望值>] [--dry-run]
```

### `thesis workbench`：改了就跑

常驻进程。起来先把整个文件编译、把全部 example 跑一遍，然后每隔 `--poll` 毫秒
看一次文件；变了就**只重跑受影响的 example**，打印这一轮的结果和花了多少时间。

```text
$ thesis workbench examples/greet.ths
[workbench] 第 1 轮  首次，全跑  2 个 example  23 ms
  fn greet
    ok    greet("world") => "hello, world"
    ok    greet("thesis") => "hello, thesis"
```

改了函数体、保存之后（下面这一轮只跑了 farewell 自己的一条）：

```text
[workbench] 第 2 轮  只跑受影响的  1 个 example  15 ms
  fn farewell
    ok    farewell("world") => "bye, world"
```

* `--once` 只跑第一轮就退出，给脚本和测试用。
* `--json` 每轮一条 JSON 记录，`kind:"workbench"`，带 `changed` / `examples` /
  `latency_ms`，给编辑器接。
* 打了一半的源码**不会把 workbench 打死**：报诊断，继续等下一次保存。
* 陷阱（除零、断言失败之类）会让进程退出（退出码 70）——进程内跑的就是被跑的
  那个程序，这条约束是运行期契约的一部分，见下面「限制」。

### `thesis example add`：一键存

试一次调用，拿到返回值，插进源码，**写完即验**：

```text
$ thesis example add examples/greet.ths greet 'greet("Bob")'
试出来的调用 greet("Bob") => "hello, Bob"
返回类型 Text
added  examples/greet.ths 第 4 行：example greet("Bob") => "hello, Bob"
```

文件变成（新 example 在 `intent` 的下一行——顺序固定是 `intent → example* →
prelude → clause+`，例子之间的先后没有语义）：

```thesis
fn greet(name: Text) -> Text

  intent "返回一行问候。"
  example greet("Bob") => "hello, Bob"
  example greet("world") => "hello, world"
  example greet("thesis") => "hello, thesis"

  otherwise → "hello, " + name
```

* **期望值可以省略**：省略时真的跑一次，把返回值的**显示文本**写进去。显示文本
  本来就是能写进 example 的形式（`Ok(5)`、`Some(["a", "b"])`、带转义的 `"text"`）。
* **写完立刻验**：用 `check` 的后半段验一遍；不过就**不落盘**，诊断原样打出来。
  然后还在进程内把这条新 example 跑一遍，确认它真的通过。
* `--dry-run` 只试不写，先看看会写什么。

## 「相关的 example」是怎么判定的

判定的对象是**一个文件的顶层函数**（含 `impl` 里的方法）。每轮改动后：

1. 整个文件重新走一遍前端 + 类型推断（实测 ≈12 ms——这条不能省，任何一行都可能
   改到类型，而类型是 example 判等的前提）。
2. 给每个函数算一份**语义摘要**：签名 + `prelude` + `clause` + `example` 列表，加
   每个表达式节点推断出来的具体类型。**注释、空行、缩进不进摘要**。
3. 摘要变了的函数 = `changed`。
4. 函数**行区间之外**的字节（顶层 `const` / `enum` / `import` / `extern fn` /
   `trait`）变了 → 保守地**全跑**：这些东西任何一个都可能影响任何函数。
5. 否则把 `changed` 沿**调用者**关系做传递闭包：函数 `g` 的正文里出现函数 `f` 的
   名字，`g` 就是 `f` 的调用者。被调函数改了，调用它的函数的 example 也要刷新，
   因为它们的期望值可能一起错。
6. 只把受影响函数名下的 example 交给发射器——驱动里**只有**这些例子。

实测（`cpp/tests/workbench_scope.ps1`）：

| 改动 | 重跑 |
|---|---|
| 改 `farewell` 的函数体 | 1 条（只有 farewell） |
| 改 `greet` 的函数体 | 2 条（greet + 调它的 shout） |
| 改顶层 `const` | 3 条（全跑） |
| 只加一行注释 | 0 条（语义没变） |

## 为什么能进 200 ms

单文件上两条现成的路，实测：

| 路径 | 实测 | 花在哪 |
|---|---|---|
| `thesis check` | 70 ms | 58 ms 是进程启动，**实际工作 ≈12 ms** |
| `thesis test` | 620–730 ms | 那 12 ms + 出 `.obj` + **clang 链接** + 起子进程 |

差距几乎全在链接（`clang --version` 单独就要 92 ms）。所以 workbench 一个字节的
`.obj` 都不写、一次链接都不做：常驻进程 + **进程内 ORC JIT**（7.1 修好的
`JitSession`），`emitProgram` 发出的 `__thesis_test` 驱动本来就挂在 `main` 上，
JIT 直接把它跑起来，结果写进临时报告文件再用现成的 `readExampleReport` 读回来。

实测中位数 **43.5 ms**（12 次，改函数体到新结果出现在 stdout），见
[验收记录](../../specs/verifications/PHASE-7.3.md)。

7.1 的编译缓存**没有**在这里复用：它缓存的是「这份源码 → 这个局面」的整份编译
结果，而 workbench 每一轮的源码都不同，命不中。省时间的是「不链接」和「只编受
影响的例子」这两条。

## 限制（都是设计里明确不做的）

| | 为什么 |
|---|---|
| 不做 REPL | 不读表达式、不维持跨次求值的绑定。做了就得给语言开第二个求值语义，那是另一种程序形态 |
| 不做 TUI | 只写 stdout 的增量行；「旁边的例子」由 3.3 的语言服务器画。这样它能被 `grep`、能被 CI 对比、能被编辑器当一次批处理调用 |
| 不做多文件项目 | 一次只跟一个 `.ths`。`import` 进来的模块照样编译，但**不监听它们的改动**——跨文件失效分析属于 6.8 增量编译 |
| 不做文件系统通知 | 轮询 `mtime + size`。`ReadDirectoryChangesW` / `inotify` 各要一套平台代码，收益只是省掉 20 ms 的轮询间隔 |
| 陷阱会终止进程 | 进程内 JIT 跑的就是宿主自己；`thesis_trap` 是 `std::_Exit(70)`。这和 7.1 的 `run` 走 JIT 时是同一件事，重跑即可 |
| `example add` 不改签名、不新建函数 | 调用写错就是诊断，不猜 |