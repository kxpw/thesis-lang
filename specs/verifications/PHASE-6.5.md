# 工作包 6.5：可观测

状态：**完成（2026-11-19）**。实现基线 `50643e6`（阶段 5 落账后）。
设计稿：[observability-design.md](../observability-design.md)。依赖：4.6 的「陷阱带调用链」，
本包一并补齐（1.12 一直留空的第三行）。

## 规则与接口

- **不新增能力**：能力仍是七个。日志写 `Console`/`Fs`，时间读 `Clock`；
  指标、追踪是普通值 + 纯函数；**没有** `Logger`/`Metrics`/`Tracer` 能力、没有全局单例、
  没有新诊断码。
- 库接口落在 [examples/log.ths](../../examples/log.ths)（12 条 example）：
  `Level`/`level_label`/`log_line`/`log_console`/`log_append`；
  `Metric`/`metric_add`/`metric_text`；`Span`/`trace_span`/`trace_text`；
  外加 `fake_observation_demo`（写进假 `Fs` → 读回来逐字比对）。
- 错误上下文的标准写法（ROADMAP §10 第 9 条）：变体字段装原因
  （`Config.Read(cause: IoError)`、`AppError.Config(cause: ConfigError)`），
  可运行例子是 [examples/error_context.ths](../../examples/error_context.ths)（5 条 example +
  一个 `main`）。调用栈**不进类型**。

## 调用链（4.6 的第三行 + 6.5 的 `Err` 链）

实现（`cpp/runtime/trap.cpp`、`cpp/src/thesis/emit_{runtime,functions,calls,closure,test}.cpp`、
`cpp/src/thesis/jit.cpp`）：

- 每个 thesis 函数入口 `thesis_frame_push(文件, 函数名)`、出口 `thesis_frame_pop()`；
  每个用户函数调用点与每个 `Err(...)` 构造点发 `thesis_frame_line(行号)`。
- 帧表是线程局部的定长环形数组（64 帧）：深递归保留最内层 64 帧，外层写成
  `……外层还有 N 层未显示`。`push`/`pop`/`set-line` 都是几条机器指令，不分配内存。
- 返回 `Result` 的函数在出口按 tag 调 `thesis_err_note`：`Err` 时快照帧表，
  **更深的记录不会被更浅的覆盖**（最先出错那层的完整链留下）；`main` 打印错误值之后
  调 `thesis_err_chain_print`。
- `thesis_test_protect` 的 `longjmp` 恢复帧深度与错误快照，example 之间不会串帧。
- LLVM 调试信息**没有**动：`.ths` 行号仍不进 `!dbg`，在调试器里按 `.ths` 行号下断点
  仍是 4.6 未做的另一半。Release 边界见设计稿 §3.3。

### 实测输出（MSVC Release，`thesis run`）

三层陷阱（`inner → middle → main`，除零在 `inner`）：

```text
thesis: 除以零
  位置 trap3.ths:3，函数 inner
  调用  inner ← middle ← main
    在 trap3.ths:3，函数 inner
    在 trap3.ths:7，函数 middle
    在 trap3.ths:11，函数 main
```

未处理 `Err` 三层（退出码 **1**，不是 70）：

```text
Boom.Bad(1)
  调用  inner ← middle ← main
    在 err3.ths:6，函数 inner
    在 err3.ths:10，函数 middle
    在 err3.ths:14，函数 main
```

真实示例（`thesis run examples/error_context.ths 不存在的文件`）：

```text
AppError.Config(ConfigError.Read(IoError.NotFound("no-such-config.toml")))
  调用  read_config ← config_lines ← main
    在 examples/error_context.ths:19，函数 read_config
    在 examples/error_context.ths:25，函数 config_lines
    在 examples/error_context.ths:48，函数 main
```

## 验收清单

- [x] ① 陷阱调用链：`ctest -R observability` 的第一项跑三层除零夹具，断言退出码 70、
  首行 `thesis: 除以零`、位置行指向缺陷层、`调用  inner ← middle ← main`、
  至少三条 `在 文件:行，函数 …` 帧（含 `middle` 的调用点行号）。既有的
  `ctest -R traps`（4 类陷阱 + example 恢复）同时保持通过；前两行逐字节不变。
- [x] ② 未处理 `Err` 调用链：同一测试的第二项跑三层 `Result` 夹具，断言退出码 1、
  第一行仍是渲染后的错误值、`调用  inner ← middle ← main`、至少三条带文件:行的帧。
- [x] ③ 日志示例：同一测试的第三项跑 `thesis test examples/log.ths`，断言
  `12 个例子通过` 且假能力演示 `fake_observation_demo(fake_fs(), fake_clock(41)) => true`
  出现在报告里。
- [x] ④ 兼容性：同一测试的第四项断言 `check --error-format=json` 仍输出
  `{"level":"error","code":…}`（schema 字段未变），且编译诊断里不出现运行期调用链。
  退出码 0 / 1 / 70 三支在 ① ② 与 `traps`、`cli` 里各自钉住。
- [x] ⑤ 既有回归：`thesis test examples` **1042 条**全部通过（基线 1025 + 新增
  日志 12 + 错误上下文 5）；`thesis check examples` 47 个文件通过；
  `ctest -R ir_scalar` 的纯标量 IR 门仍为 0 次计数调用。

## 本包未做 / 边界

- 调试器里按 `.ths` 行号下断点、看局部变量（4.6 的另一半）：需要把 AST 位置写进
  LLVM `!dbg`，与调用链是两条路。本包只做了运行时帧表。
- 跨 `import` 的帧文件名仍是入口文件（和 1.12 的「位置」行同一个已知边界）；
  按声明记文件属于 4.2 的模块展开。
- 运行期自身触发的陷阱（内存耗尽/内部错误）仍打印 `位置 运行时内部`；有 thesis 帧时
  链照常打印。
- 采样、异步批量导出、线上协议（OTLP/StatsD/Prometheus）不做，理由见设计稿 §5。

## 实测

- `ctest`（MSVC Release，38 个测试）：**38/38 通过**（基线 37 + 本包新增 `observability`；
  既有的 `traps`、`cli`、`memory`、`ir_scalar`、`docs_blocks` 全绿）。
- `thesis test examples`：**1042 条全过**（基线 1025 + 日志 12 + 错误上下文 5）。
- `thesis check examples`：**47 个文件通过、54 条警告**（警告均为既有的「没有 example」类）。
- 64 帧边界实测：`down(100)` 递归到 102 层后除零，stderr 恰好 64 条 `在 …，函数 down`
  帧，末尾 `……外层还有 38 层未显示`；`位置` 行仍指向缺陷那一层。
- 以上输出均在 `CMAKE_BUILD_TYPE=Release`（MSVC）下取得，未开 LLVM 调试信息。
