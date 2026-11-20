# 标准库第二层（ROADMAP 4.5）

`specs/stdlib2-design.md` 是设计稿。这一页讲**现在能写什么**。

四个模块的落地程度不一样，先说清楚：

| 模块 | 状态 |
|---|---|
| 子进程（`Process`） | **可用**，`run_process(proc, command)` |
| 时间（`Clock`） | **可用**，`now_seconds` / `now_millis` / `sleep_seconds` / `format_time` |
| HTTP 客户端 | **可用（HTTP/1.1 + `https`）**：`http_get` / `http_post`，一次请求一个连接，响应上限 8 MiB。`https` 走 Windows SChannel，证书校验默认开启（握手/证书失败是 `HttpError.Tls`，不假装成功）。**边界**：只有 Windows 有 TLS 实现；无 keep-alive、连接池、HTTP/2、重定向、gzip。详见 `docs/stdlib/builtins.md` 与 `examples/http-client.ths` |
| 正则 | **未实现**（本机没有正则库）。设计稿 §5 有接口与接入计划 |

## 1. 子进程

```thesis
fn main(proc: Process, out: Console) -> Unit
  intent "跑一条命令，把它的 stdout 打出来。"
  let step = run_process(proc, "echo hello")
  otherwise → match step
    Result.Err(e)     → println(out, "起不来")
    Result.Ok(output) → println(out, output.stdout)
```

`ProcessOutput.ProcessOutput(command, code, stdout, stderr)`：

| 字段 | 含义 |
|---|---|
| `command` | 原样回显跑了哪条命令 |
| `code` | **退出码**。非零是命令的正常回答，**不是** `Err` |
| `stdout` / `stderr` | 分开捕获，不混在一起 |

`ProcessError` 只留三种「根本没跑起来或结果不可用」：

| 变体 | 什么时候 |
|---|---|
| `Denied(command)` | 假 `Process` 拒绝执行（见下面） |
| `SpawnFailed(command)` | shell 起不来 |
| `InvalidOutput(command)` | 输出不是合法 UTF-8 |

**为什么不是 `extern fn` 包 `_popen`**：4.1 的跨界白名单只有 `Int` / `Float` / `Bool` /
`Bytes` / `Text`，而 `_popen` 返回 `FILE *`、`fread` 要可变缓冲区——那些**故意**不在
白名单里（放进来就要先定义「thesis 侧的不透明句柄长什么样、谁释放」）。所以
`run_process` 是**运行期内建**，不是用户可见的 `extern fn`。设计稿 §2.3 有完整的对照表。

**实现方式**：运行期把命令写成「命令 + 两条重定向到临时文件」，经 `_popen`
（Windows 走 `cmd.exe /c`，POSIX 走 `sh -c`）跑完读回来、删掉。
**代价**：重定向接在整条命令行末尾，所以 `a && b` 只重定向 `b`——这是 shell 语义。

## 2. 例子怎么用假 `Process`

**空的假 `Process` 一律拒绝执行**：

```thesis
fn try_it(proc: Process) -> Text
  intent "空的假 Process 里没有任何命令的记录，所以一律 Denied。"
  example try_it(fake_process()) => "denied"
  let step = run_process(proc, "anything")
  otherwise → match step
    Result.Ok(_) → "ran"
    Result.Err(_) → "denied"
```

要演示成功路径，用 `fake_process_result(proc, 命令, 退出码, stdout, stderr)` **预置**一条记录——
和 `fake_fs_file(fs, 路径, 内容)` 同一个形状：**假能力是输入**，预置数据只影响输入这一侧。

```text
example exit_code(fake_process_result(fake_process(), "echo hi", 0, "hi\n", ""), "echo hi") => Ok(0)
```

## 3. 时间

```thesis
fn at(clock: Clock) -> Int
  intent "假时钟从一个固定时刻开始。"
  example at(fake_clock(1234)) => 1234
  otherwise → now_seconds(clock)
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `now_seconds` | `(clock: Clock) -> Int` | Unix 秒 |
| `now_millis` | `(clock: Clock) -> Int` | Unix 毫秒 |
| `sleep_seconds` | `(clock: Clock, seconds: Int) -> Int` | 睡 `seconds` 秒，**返回睡醒之后的读数** |
| `format_time` | `(clock: Clock, epoch_seconds: Int, format: Text) -> Result<Text, TimeError>` | 按 `strftime` 的格式串打印 |

**`sleep_seconds` 返回 `Int` 而不是 `Unit`**，这是有意的：语言里语句位置只接受
`Unit` 类型的调用，返回 `Unit` 的话 `sleep_seconds` 只能当尾部表达式用。
返回睡醒后的读数既能当语句用（`otherwise → sleep_seconds(clock, 1)`），
又顺带给了「现在几点」。完整理由在 `runtime/clock.h`。

**假的 `Clock` 是固定时刻，不读这台机器的墙上时钟**——所以
`format_time(fake_clock(0), 0, "%Y-%m-%d")` 在任何机器上都给 `Ok("1970-01-01")`。
让例子依赖机器时区，例子就不再是规格。

**四个函数全部要 `Clock` 能力**：读时间和睡觉都是碰外部世界，纯函数里调它们是 `T0462`。

## 4. 已知不做

- **正则**：见设计稿 §5 的接口与接入计划；本机没有正则库。
- **TLS**：`https://` 认识但不支持，`http_get` / `http_post` 回报
  `Err(HttpError.Tls(url, "TLS 未接入"))`。阻塞点是「`Net` 要不要拆成 `Net`/`Tls`」
  与信任根放哪（specs/net-design.md §8）；明文 HTTP/1.1 本身已经可用了。
- 流式读子进程输出（现在是跑完一次性读回）、给子进程喂 stdin、信号与超时。
- 时区的显式指定（`format_time` 走本机时区；假 `Clock` 与它无关）。
