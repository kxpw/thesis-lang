# 可观测：日志、指标、追踪与错误调用链（工作包 6.5）

状态：**实现稿**（2026-11-19，实现基线 `50643e6`）。验收记录见
[PHASE-6.5.md](verifications/PHASE-6.5.md)。

## 0. 边界：不新增能力

能力在 2.1 就冻结为七个（`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`、
`Foreign`，见 [capability-design.md](capability-design.md)）。可观测最容易被做坏的
地方，是给它单独开一条「不算 I/O」的后门：一个全局 logger、一个 `Metric` 能力、
一个「追踪不受能力约束」的例外。这三样都会让「一个程序能碰什么，看 `main` 的签名」
这条承诺漏气（[LANGUAGE.md](../LANGUAGE.md) §3.5.7）。

所以 6.5 的**开发做法**是：

- 日志写 `Console` 或 `Fs`，时间读 `Clock`；
- 指标、追踪是**普通值 + 纯函数**（聚合、格式化），不碰外部世界；
- 需要落盘的指标/追踪走 `Fs`，需要打点的日志走 `Console`；
- **没有** `Logger` / `Metrics` / `Tracer` 能力，没有全局单例，没有新诊断码。

## 1. 库接口

接口就是 [examples/log.ths](../examples/log.ths)，一屏能读完。三段：

### 1.1 日志

```thesis
enum Level
  Debug
  Info
  Warn
  Error

fn level_label(level: Level) -> Text
  intent "日志级别的固定标签；输出的每一行都以它开头。"
  example level_label(Level.Info) => "info"
  otherwise → match level
    Level.Debug → "debug"
    Level.Info → "info"
    Level.Warn → "warn"
    Level.Error → "error"

fn log_line(clock: Clock, level: Level, message: Text) -> Text
  intent "一行日志：`<Unix 秒> <级别> <消息>`；时间来自 Clock，格式固定，便于断言。"
  example log_line(fake_clock(7), Level.Info, "ready") => "7 info ready"
  otherwise → text_from_int(now_seconds(clock)) + " " + level_label(level) + " " + message
```

- **格式固定是为了可断言**：`7 info ready` 这种一行就是 `example` 的期望值；
  结构化 JSON 日志留给调用方自己拼（没有宏、没有格式化反射，见 ROADMAP §10 第 3 条）。
- 时间是 **Unix 秒**，不是单调时钟。耗时测量用两段 `now_seconds` 的差（见 §1.3），
  不承诺跨机器的墙钟一致。

### 1.2 指标

```thesis
enum Metric
  Metric(name: Text, count: Int, sum: Int)

fn metric_add(metric: Metric, delta: Int) -> Metric
  intent "累加一个指标：次数加一、和加 delta；没有全局状态，聚合是显式的值。"
  example metric_add(Metric.Metric("hits", 2, 10), 5) => Metric.Metric("hits", 3, 15)
  otherwise → Metric.Metric(metric.name, metric.count + 1, metric.sum + delta)

fn metric_text(metric: Metric) -> Text
  intent "指标的一行文本形式：`<名字> count=<次数> sum=<和>`。"
  example metric_text(Metric.Metric("hits", 3, 15)) => "hits count=3 sum=15"
  otherwise → "{metric.name} count={text_from_int(metric.count)} sum={text_from_int(metric.sum)}"
```

指标没有「注册表」：它就是记录（单变体枚举，1.5）。要导出就 `fs_append` 一行，
要测试就把值直接写进 `example`。**聚合的语义（窗口、重置）是库的事，不是能力的事**。

### 1.3 追踪

```thesis
enum Span
  Span(name: Text, start: Int, end: Int)

fn trace_span(clock: Clock, name: Text) -> Span
  intent "记一个已完成的时间段：起点读表，终点是同一台时钟上睡一秒之后。"
  example trace_span(fake_clock(100), "fetch") => Span.Span("fetch", 100, 101)
  let start = now_seconds(clock)
  let end = sleep_seconds(clock, 1)
  otherwise → Span.Span(name, start, end)

fn trace_text(span: Span) -> Text
  intent "追踪的一行文本形式：`<名字> <起点>..<终点> (<秒>s)`。"
  example trace_text(Span.Span("fetch", 100, 101)) => "fetch 100..101 (1s)"
  otherwise → "{span.name} {text_from_int(span.start)}..{text_from_int(span.end)} ({text_from_int(span.end - span.start)}s)"
```

`fake_clock` 让「过了一秒」变成确定的事实（`sleep_seconds` 在假时钟上只拨表），
所以追踪的 example 不依赖真实流逝。

### 1.4 写到真的外部世界

```thesis-sketch
fn log_console(out: Console, clock: Clock, level: Level, message: Text) -> Unit
  intent "写到控制台；main 给真的 Console，example 给假的。"
  example log_console(fake_console(), fake_clock(7), Level.Warn, "disk nearly full") => ()
  otherwise → println(out, log_line(clock, level, message))

fn log_append(fs: Fs, clock: Clock, path: Text, level: Level, message: Text) -> Result<Unit, IoError>
  intent "把一行日志追加到文件；写不进去时把底层 IoError 原样交给调用方。"
  example log_append(fake_fs(), fake_clock(7), "app.log", Level.Info, "started") => Ok(())
  otherwise → fs_append(fs, path, log_line(clock, level, message) + "\n")
```

这两支是**薄壳**：拼行是纯函数（有 example），落盘/打印是能力调用（错误是值）。
`main` 拿真能力时它们才碰真实文件与终端，这一点和 `fs_read`、`println` 完全一致。

## 2. 假能力验收

验收分两层，都在 `ctest` 里：

| 层 | 位置 | 钉住什么 |
|---|---|---|
| example | [examples/log.ths](../examples/log.ths) 的 12 条 | 每一行日志/指标/追踪的**文本形状**；写→读回的往返一致 |
| 端到端 | `ctest -R observability`（`cpp/tests/observability.cpp`） | 示例文件 12 条全过；假能力演示出现在报告里 |

`examples/log.ths` 的最后一条是整条链的合练（下段引它的原文，依赖 §1 的定义，故标 sketch）：

```thesis-sketch
fn fake_observation_demo(fs: Fs, clock: Clock) -> Bool
  intent "假能力上的端到端验收：日志、指标、追踪各写一行进假文件，再读回来逐字比对。"
  example fake_observation_demo(fake_fs(), fake_clock(41)) => true
  let line1 = log_line(clock, Level.Info, "started")
  let metric = metric_add(Metric.Metric("requests", 0, 0), 7)
  let span = trace_span(clock, "fetch")
  let payload = line1 + "\n" + metric_text(metric) + "\n" + trace_text(span) + "\n"
  otherwise → match fs_write(fs, "obs.txt", payload)
    Result.Err(e) → false
    Result.Ok(written) → match fs_read(fs, "obs.txt")
      Result.Err(e2) → false
      Result.Ok(text) → text == payload and payload == "41 info started\nrequests count=1 sum=7\nfetch 41..42 (1s)\n"
```

## 3. 错误上下文与调用链（ROADMAP §10 第 9 条）

### 3.1 约定：原因装进外层变体的字段

错误是枚举，没有异常、没有 `?`（[compatibility.md](compatibility.md) S10）。
「在哪一层出的错」由**变体的字段**携带：

```thesis
enum ConfigError
  Missing(path: Text)
  Read(cause: IoError)

enum AppError
  Usage
  Config(cause: ConfigError)

fn read_config(fs: Fs, path: Text) -> Result<Text, ConfigError>
  intent "读配置；底层文件错误装进 Read 的 cause，不再压成一句文本。"
  example read_config(fake_fs(), "app.toml") => Err(ConfigError.Read(IoError.NotFound("app.toml")))
  otherwise → match fs_read(fs, path)
    Result.Err(e) → Err(ConfigError.Read(e))
    Result.Ok(text) → Ok(text)

fn main(out: Console, fs: Fs, args: List<Text>) -> Result<Unit, AppError>
  intent "打印参数里那个配置文件的行数；错误带上每一层的原因。"
  otherwise → match list_get(args, 0)
    Option.None → Err(AppError.Usage)
    Option.Some(path) → match read_config(fs, path)
      Result.Err(e) → Err(AppError.Config(e))
      Result.Ok(text) → Ok(println(out, text))
```

完整可运行版（含 `config_lines` 与 `describe`）见
[examples/error_context.ths](../examples/error_context.ths)。**没有错误码表、
没有全局错误注册**：`cause` 是字段，编译器不需要认识这些枚举。

### 3.2 调用链由运行时打印，不进类型

`Config.Read(cause: IoError)` 说「哪一层」，**不说「怎么走到这里的」**。后者由运行时在
两个地方打印，格式沿用 1.12 的三段（消息 / 位置 / 调用）：

```text
thesis: 除以零
  位置 ledger.ths:42，函数 average
  调用  average ← summarize ← main
    在 ledger.ths:42，函数 average
    在 ledger.ths:50，函数 summarize
    在 ledger.ths:60，函数 main
```

- 第一行、第二行是 1.12 就冻结的契约（退出码 70 的陷阱）；**第三段是 4.6 欠下的那一行**，
  现在补上。
- `main` 返回 `Err(e)` 时，第一行是**错误值本身**（2.2 的渲染，形状不变），
  之后是同样的 `调用` 与逐帧行；退出码仍是 **1**，不是 70。
- 帧的形态是 `文件:行，函数 名字`。最内层是缺陷/构造 `Err` 的那一行；外层是**调用点**的
  行号，也就是「它从哪里被调到」。三段输出顺序：消息 → 位置 → 调用 → 逐帧。

**实现**（`cpp/runtime/trap.cpp` + 发射器）：

- 每个 thesis 函数入口 `thesis_frame_push(文件, 函数名)`，出口 `thesis_frame_pop()`；
  每次调用用户函数之前 `thesis_frame_line(行号)` 更新**本帧**的行号；
  `Err(...)` 构造处也记一次行号（最内层因此指向构造点）。
- 返回 `Result` 的函数在出口按 tag 调 `thesis_err_note`：Err 时把帧表快照成
  「最近一次错误的调用链」，**更深的快照不会被更浅的覆盖**——外层只是转手，
  第一次出错那层的完整链留下来。
- `main` 渲染完错误值后调 `thesis_err_chain_print`，打印那份快照。
- 帧表是**线程局部**的定长环形数组（64 帧）：`push`/`pop`/`set-line` 各是几条机器指令；
  深递归时保留最内层 64 帧，外层省略的层数写成 `……外层还有 N 层未显示`。
- 陷阱恢复（`thesis_test_protect` 的 `longjmp`）同时恢复帧深度与错误快照，
  一个 example 撞陷阱不会把死帧留给下一个 example。

### 3.3 Release 边界（如实记录）

- **不依赖 LLVM 调试信息**：帧表是程序自己维护的运行期数据，MSVC Release 下行为与
  Debug 相同。反过来，`.ths` 的行号也**没有**进 LLVM 的 `!dbg`——在主流调试器里按
  `.ths` 行号下断点仍属于 4.6 的另一半，**本包没做**。
- 行号来自编译器的 AST 位置，不是调试器符号化；两者互不替代。
- 文件名统一是本次编译的**入口文件**（`Program.file`）。跨 `import` 时，被导入文件里的
  函数帧也会显示入口文件名 + 那一条语句在自己文件里的行号——和 1.12 的「位置」行同一个
  已知边界（按声明记文件属于 4.2 的模块展开，不在本包内）。
- 闭包 thunk 没有自己的源码名，帧名写成 `<外层函数> 的闭包`；example 里的闭包写作 `闭包`。
- 运行期自己触发的陷阱（内存耗尽、内部错误）没有源码位置，「位置」行仍是
  `运行时内部`；此时帧表照常打印（能走到运行期的那条 thesis 链还在）。

## 4. 兼容性

| 面 | 变化 | 兼容性 |
|---|---|---|
| 退出码 | 0 / 1 / 70 不变；加调用链不改变任何一支 | 不变 |
| 陷阱 stderr | 前两行**逐字节不变**；第三段是新增行 | 兼容（1.12 只承诺前两行） |
| `main` 的 `Err` stderr | 第一行（错误值）不变；其后新增 `调用` 段 | 兼容（2.2 只承诺值本身） |
| `--error-format=json` | 编译诊断的 schema 一个字段没动；运行期输出从来不是 JSON | 不变 |
| 诊断码 | 没有新增、没有改含义 | 不变（D 类承诺） |
| 能力 | 没有新增；`Logger`/`Metrics`/`Tracer` 都不存在 | 不变 |
| IR | 每个用户函数多 `frame_push`/`frame_pop`，每个调用点 / `Err` 构造点多一条 `frame_line` | 语义等价；纯标量 IR 门（`ir_scalar`）仍为 0 次计数调用 |

## 5. 不做什么

- **不新增能力**，也不给 `Console`/`Clock` 加日志专用函数。
- **不做全局 logger / 级别开关**：级别是值，写不写由调用点决定；`main` 从 `Env`
  读一个级别再往下传是普通的库写法。
- **不做采样、不做异步批量导出**：这两个都需要后台任务（6.1 之后）与新的能力形状，
  现在做等于先定死一个错的接口。
- **不定义线上协议**（OTLP、StatsD、Prometheus 文本格式）：一行文本足够让 example 断言；
  协议实现是用户库的事。
- **不把调用栈放进类型**：`Err` 的值形状不变，栈只在打印时出现。重开条件见
  [freeze-decisions.md](freeze-decisions.md) §9（需要机器可消费的栈才谈 JSON schema）。
