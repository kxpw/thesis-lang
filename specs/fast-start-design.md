# 7.1 秒开 + 2.9 性能预算：设计稿

> 状态：**设计稿，分节合入**。本节（§0）先合入，记录开工前的实测与 JIT host / IPC 那条路的真相；
> 后续各节（候选路径、计时定义、缓存键、已知不做）随实现逐步补入。

## 0. 开工前的实测

### 0.1 性能基线（本机实测，Release 构建）

本机（Windows，MSVC 18 + LLVM 23.1.5 + Ninja，worktree `F:\wt\7.1`）实测，每项取 5 次的中位数：

| 命令 | 中位数 | 说明 |
|---|---|---|
| `thesis run examples/greet.ths` | **0.573 s** | 首次冷跑 2.9 s（LLVM 目标初始化），之后稳定在 0.3–0.6 s |
| `thesis check examples/greet.ths` | **0.060 s** | 只做前端 + IR，不链接 |
| `thesis test examples/half.ths` | **0.627 s** | 前端 + 链接 + 起子进程 |
| `thesis test examples/`（29 个文件） | **约 30.6 s** | 30.2 / 33.1 / 30.6，平均约 1.04 s/文件 |

读法：`check` 的 60 ms 是纯前端成本；`run` 比它多出来的约 500 ms 是 **clang 链接 + 起 exe 子进程**。
`test examples/` 的 30 s 几乎全是 29 次「链接 + 起进程」的固定成本（前端只占其中很小一部分）。
所以 7.1 要省的是链接，2.9 第四行要省的也是链接（多文件并行或缓存）。

### 0.2 `kJitHostCommand` / IPC 那条路的真相

**它是什么。** `kJitHostCommand` 定义在 `cpp/src/thesis/host.h:38`，值是字符串 `"--jit-host"`。
它不是选项，是**同一个 `thesis.exe` 的另一个模式**的命令名。`cli.cpp:655` 见到它就抛：

```cpp
if (cmd == kJitHostCommand) throw ThesisError("JIT host disabled pending IPC authentication and stream fixes");
```

**IPC 的形状：父进程编译、子进程执行。** 这条路的客户端是 `runInJit()`（`run.cpp:320`）：
它先做前端 + IR 生成，然后调 `runInHost(arg0, module)`（`host.cpp:812`）。`runInHost` 的做法是：

1. 先试连一个**已经活着的宿主进程**——Windows 上是命名管道 `\\.\pipe\thesis-jit-<哈希>`，
   POSIX 上是 unix socket（`host.cpp:107`）；
2. 连不上就 `CreateProcess`（或 `fork+exec`）把**自己**以 `--jit-host` 模式拉起来（`host.cpp:672`），
   等它建好管道（最多 10 秒，`host.cpp:832`）；
3. 把模块序列化成 bitcode，写进管道，读回 `status | stdout | stderr`（`host.cpp:839-888`）。

宿主侧是 `runJitHost()` → `hostLoop()`（`host.cpp:498`）：建管道实例、等客户端、读一帧 bitcode、
`serveOne()` 反序列化后用 `JitSession::runModule()` 执行，把 fd 1/2 临时指到临时文件抓回输出，
写回应答，再等对端关闭（`host.cpp:553-589`）。宿主是**常驻**的，空闲 120 秒后自己退出，
下次 `run` 再起一个（`host.cpp:100`）。

**为什么当初关掉它。** 注释原话是「IPC authentication and stream fixes」：

- **认证缺失**：管道/套接字没有身份校验，任何同机进程都能连上去。它能接受任意 bitcode、
  也能把伪造的 stdout/退出码回给客户端——这是一条真实的本地攻击面，不是理论问题。
- **流处理没做完**：宿主靠 `_dup2` 把 fd 1/2 指到临时文件抓输出，靠「读到对端关闭」做同步；
  代码注释里已经记了多处实测踩坑（第二次 run 卡两分钟、输出为空、管道半关闭等）。
  这套东西在多客户端、空闲回收、文本模式等场景下不可靠。

**关键结论：进程内 JIT 根本不需要 IPC。** IPC 存在的唯一理由是「把执行放到另一个常驻进程里」，
这样多次 `run` 能复用同一个宿主、省掉每轮的 LLVM 目标初始化。但 7.1 要的是「`thesis run` 不再经过链接器」，
而**执行完全可以在编译它的那个进程里完成**：`JitSession::runModule()`（`jit.cpp:251`）本身就是
进程内的 LLJIT 执行器——建 `LLJIT`、注册运行时符号、`addIRModule`、`lookup("main")`、直接调用。
`memory_jit_tests`（`cpp/tests/memory_jit.cpp`）已经在用它，证明这条路在进程内是通的。

所以 `thesis run` 走进程内 JIT 时，**不碰 `kJitHostCommand`、不碰 `runInHost`、不碰那条禁用逻辑**——
新路径直接在 `cmdRun` 里调 `JitSession`，一个进程里做完编译 + 执行，没有管道、没有认证、没有宿主进程。
那条禁用逻辑留在原地，只是不再被新路径经过。

**1.4 记的「单闭合执行域」限制还在，但不挡这条路。** `jit.cpp:267` 仍然拒绝在一个 `JitSession` 里
装第二个模块（`hasModule` 之后抛错）。这条限制的含义是「一个会话一个模块」，而 `thesis run` 每次
新建一个 `JitSession`、只装一个模块，正好在限制之内。它只挡「跨文件复用同一个会话」，而 7.1 不做这件事。

**JIT 入口现在递的是 `(0, nullptr)`。** `jit.cpp:356` 的 `return fn(0, nullptr);` 是测试路径的写法
（`memory_jit_tests` 不需要真的命令行参数）。7.1 要把它改成递真的 `argc/argv`，
让 `thesis run f.ths a b c` 把 `a b c` 交给程序的 `args: List<Text>`。

**JIT 路径的退出码由发射器保证。** 入口包装（`emit_test.cpp` 的 `emitCFunctions`）已经把 `main`
发成 `i32 @main(i32 argc, ptr argv)`：`Unit` / `Ok` → 0，`Err(e)` → 渲染到 stderr 后 1；
陷阱走 `thesis_trap` → `_Exit(70)`（`runtime/trap.cpp:50`）。所以 JIT 路径只要把 `main` 的返回值
原样返回，三种退出码就和 AOT 一致。
