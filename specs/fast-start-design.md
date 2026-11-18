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

---

## 1. 两条候选路径与取舍

### 1.1 路径 A：进程内 JIT

`thesis run` 直接把 IR 交给 LLVM ORC 执行，不起 clang/lld 子进程。`jit.cpp` 的 `JitSession`
已经是一个可用的进程内执行器（`memory_jit_tests` 在用），关键改动只有三处：

1. **`cmdRun` 改走 `JitSession`**：`load()` → `buildModule()`（前端 + 类型推断 + IR）→
   `JitSession::runModule()`。不调 `buildExecutable()`，不起链接器，不起子进程。
2. **递真的 `argc/argv`**：`jit.cpp:356` 现在递 `(0, nullptr)`，改成把 `cmdRun` 收到的
   `programArgs` 递进去。`thesis run f.ths a b c` 要让程序的 `args: List<Text>` 拿到 `a b c`。
3. **保留 `thesis run --build`（或 `--aot`）走原编译路径**：给需要真二进制（要分发、要独立进程）
   的场景留出口。

**代价与风险：**

- **stdout/stderr 的捕获**：JIT 代码和宿主在同一个进程，程序的 `printf` 直接写宿主的 stdout。
  `runInJit()`（`run.cpp:320`）现在已经处理了这一点——它调 `runInHost()`，由宿主把 fd 1/2 临时
  指到临时文件再抓回来。但走进程内 JIT（不经宿主）时，程序输出直接到终端，**不需要抓**，
  反而更简单。只要保证 `stdoutText().flush()` 的顺序对就行。
- **崩溃隔离**：JIT 程序崩溃会带走宿主进程。`run` 的语义本来就是「程序的输出和退出码回到终端」，
  程序崩溃时退出码本来就是异常的，宿主跟着死反而符合预期。`test` 不走这条路（要隔离），
  所以不受影响。
- **1.4 的「单闭合执行域」限制**：`jit.cpp:267` 拒绝在一个会话里装第二个模块。`thesis run`
  每次新建一个会话、只装一个模块，在限制之内。

### 1.2 路径 B：编译缓存

按「源文件字节 + 编译器版本 + 目标平台 + 链接参数 + 命令模式」算 key，缓存链接产物（exe）。
命中就跳过 IR 生成 + 链接，直接复用上次的 exe。

**为什么缓存也能加速 `test` 的第四行预算**：`thesis test examples/` 现在 29 个文件各编译、
链接、起进程一次，24.4 秒。缓存命中后，每个文件只剩「起进程跑 exe」，省掉 IR 生成 + 链接。
但缓存只在**同一份源码重复跑**时命中，首次仍然要编译。所以缓存是 A 的兜底，也是 `test` 的
增量加速，不是 `test` 全量加速的唯一手段。

### 1.3 推荐：两个都做

- **B 先做**：风险低、收益确定，且给 A 失败时留兜底。
- **A 后做**：是 7.1 的核心目标（`run` 不再经过链接器）。
- 两者互不冲突：`run` 默认走 A，缓存对 `run` 的 `--build` 路径和 `test`/`build` 生效。

---

## 2. 「改一行到看见结果 ≤ 100 ms」的精确定义

**计时起点**：`thesis run <文件>` 进程启动（`main` 进入 `cliExitCode`）的那一刻。
**计时终点**：程序第一行输出出现在终端（stdout 被刷新）的那一刻。

**测量方法**：写一个脚本，循环执行：
1. 改 `examples/greet.ths` 里的一个字面量（比如把 `"hello"` 改成 `"hello2"`）；
2. 记录从 `thesis run` 启动到 stdout 出现第一行的时间；
3. 把字面量改回来。

跑 N ≥ 20 次，报中位数和 p95。**基线是 3.96 秒**（含链接）。

**为什么是这个定义**：用户「改一行」的体感就是「敲下回车到看见输出」。进程启动到第一行输出
覆盖了「编译 + 执行」的全部固定成本，正好是 7.1 要压的那部分。不把「编辑」的时间算进去
（编辑是用户自己的动作，不在 `thesis` 的控制范围内）。

---

## 3. 缓存键与失效

### 3.1 键的组成

缓存键是一个 FNV-1a 哈希，输入按固定顺序拼接：

| 成分 | 来源 | 为什么进键 |
|---|---|---|
| 缓存格式版本 | 常量 `kCacheVersion` | 缓存布局变了，旧条目作废 |
| 编译器版本 | `LLVM_VERSION_STRING` + `thesis.exe` 自身的大小/mtime | 换 LLVM 或重建 thesis 本身，IR 可能不同 |
| 目标平台 | `_WIN32` / `__APPLE__` / Linux | 平台不同，产物不同 |
| 产物种类 | `exe`（`run`/`build` 共用）或 `test` | 测试驱动的 IR 和普通程序不同 |
| `leakCheck` | `test --leak-check` | 改变测试驱动的 IR |
| 链接参数 | `-Wl,/STACK:...` + 运行时库路径 | 链接参数变了，产物不同 |
| 缓存目录（仅 `test`） | `cacheDirectory()` | `test` 的报告路径烘焙在 IR 里，目录变了必须换键 |
| 每个输入文件 | `collectInputFiles()` 的清单 | 源文件字节（含 import）变了，产物不同 |

**`run` 和 `build` 共用一个键**：两者产物是同一个 exe，没必要分开缓存。`test` 单独一个键，
因为它的 exe 里多了测试驱动，而且把报告路径烘焙进了 IR。

### 3.2 输入文件清单

`collectInputFiles(entry)` 递归收集：入口文件 + 它 `import` 的模块 + 传递 import。
用 `weakly_canonical` 规范化路径、去重。解析失败时返回已经找到的文件（入口一定在列表里）。

### 3.3 失效规则

- **源文件变了**：文件字节进键，变了键就变，命中失效。**必须写测试**（见 §5）。
- **缓存目录被删**：下次运行自动重建（查不到就重新编译 + 写缓存）。
- **`THESIS_CACHE=off`**：整体关闭，行为与无缓存完全一致。
- **`THESIS_CACHE_DIR`**：覆盖缓存目录位置（测试用）。

### 3.4 缓存位置

- 默认：`%LOCALAPPDATA%\thesis\cache`（Windows）/ `$XDG_CACHE_HOME/thesis` 或 `~/.cache/thesis`（POSIX）。
- 可被 `THESIS_CACHE_DIR` 覆盖。
- 可被 `thesis cache --clear` 清空，清空后下次运行自动重建。

### 3.5 缓存产物

缓存里存的是**链接后的 exe**（不是 IR 或 obj）。理由：`run`/`test`/`build` 最终要的都是
可执行文件，缓存 exe 命中后可以直接起进程，省掉 IR 生成 + 对象文件生成 + 链接三步。

`test` 的 exe 把报告路径当字面量烘焙进了 IR（`emit_test_driver` 的 `thesis_test_open(path, …)`），
所以缓存模式下报告路径必须**按 key 固定**：放在 `<cacheDir>/<key>.bin`。同一个 key 的 exe
每次写同一个位置，才能跨进程复用；代价是**同一个缓存目录里并发跑同一个文件不受支持**
（顺序跑、以及 ctest 默认串行都正常）。这条限制写在这里，不假装支持。

### 3.6 实测（本机，Release）

| 场景 | 耗时 |
|---|---|
| `thesis run examples/greet.ths`，`THESIS_CACHE=off` | 2.13 s（首次冷盘）/ 0.57 s（热盘） |
| 同上，缓存冷（改了一行） | 0.46 s |
| 同上，缓存热 | **0.075 s** |
| `thesis test examples/half.ths`，缓存冷 / 热 / 关 | 均 3 例通过；冷热输出逐字节相同 |
| `thesis test examples/`，`THESIS_CACHE=off` | 20.8 s（585 例） |
| 同上，缓存冷 | 18.6 s（585 例） |
| 同上，缓存热 | **0.76 s**（585 例） |

**结论**：缓存把「没改源码的重复运行」压到 0.08 秒量级，`test examples/` 从 20.8 s 降到
0.76 s。但**改一行会换 key**，所以缓存救不了「改一行到看见结果」这条验收——那要靠进程内 JIT。

---

## 4. 已知不做

- **不做增量编译**（6.8）：缓存是按「整个编译单元」的全量 key，不是按函数或包的增量。
- **不做守护进程 / 常驻服务**：进程内 JIT 是「一次 `run` 一个进程」，不驻留。
- **不做 cross-process warm cache 的分布式部分**：缓存是本机文件，不做网络同步。
- **不改 `kJitHostCommand` / IPC 那条路**：进程内 JIT 不经过它，那条禁用逻辑留在原地。
- **不做 `thesis test` 的全量并行编译**：2.9 第四行预算的「多文件并行」是另一条手段，
  本包先做缓存，并行编译如果不够再单独立项。

