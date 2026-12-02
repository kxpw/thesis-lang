# 标准库第二层（ROADMAP 4.5）

`specs/stdlib2-design.md` 是设计稿。这一页讲**现在能写什么**。

四个模块的落地程度不一样，先说清楚：

| 模块 | 状态 |
|---|---|
| 子进程（`Process`） | **可用**，`run_process(proc, command)`；跑完一次性读回，边界见 §4 |
| 时间（`Clock`） | **可用**，`now_seconds` / `now_millis` / `sleep_seconds` / `format_time`（含时区偏移）；没有文本解析，边界见 §4 |
| HTTP 客户端 | **可用（HTTP/1.1，`http` 与 `https`）**：`http_get` / `http_post`；单次响应上限 8 MiB、总截止 30 秒；进程内有界 keep-alive 连接池（空闲上限 32，只复用「完整、自界定」的响应；GET 在复用连接上失败且还没收到响应时重试一次）；`chunked` 响应会解码。`https` 在 Windows 走 SChannel、在 POSIX 走运行期内置的 Mbed TLS 引擎，证书/主机名校验默认开启（握手/证书失败是 `HttpError.Tls`，不假装成功）；服务端 TLS 见 `http_serve_tls` / `http_serve_tls_with_fs`。**边界**：不跟随重定向（3xx 原样返回）、不自动解压（gzip/zstd 响应体原样交回，可自己调 `gzip_decompress`）、无 HTTP/2、无代理、无 cookie 管理；POSIX 的 TLS 路径还没在本机实跑（靠 CI）。详见 [标准库参考](../../docs/stdlib/builtins.md) 与 [examples/http-client.ths](../../examples/http-client.ths) |
| 正则 | **可用**：`regex_match` / `regex_find` / `regex_replace`，引擎是自带的 Thompson 构造 + Pike VM（最坏 O(n·m)，无回溯，不会 ReDoS）；下标按码点。支持的语法子集见 §4 |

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
| `format_time` | `(clock: Clock, epoch_seconds: Int, format: Text, offset_seconds: Int = 0) -> Result<Text, TimeError>` | 按 `strftime` 的格式串打印；可选第四参是时区偏移 |

**`sleep_seconds` 返回 `Int` 而不是 `Unit`**，这是有意的：语言里语句位置只接受
`Unit` 类型的调用，返回 `Unit` 的话 `sleep_seconds` 只能当尾部表达式用。
返回睡醒后的读数既能当语句用（`otherwise → sleep_seconds(clock, 1)`），
又顺带给了「现在几点」。完整理由在 `runtime/clock.h`。

**假的 `Clock` 是固定时刻，不读这台机器的墙上时钟**——所以
`format_time(fake_clock(0), 0, "%Y-%m-%d")` 在任何机器上都给 `Ok("1970-01-01")`。
让例子依赖机器时区，例子就不再是规格。

**时区靠第四参的偏移，不做 IANA 数据库。** 第四参是秒数，东正西负
（UTC+8 是 `28800`）。给了它，这一刻就按 `gmtime` 看「挪过去之后」的墙上时间，
与机器时区无关：

```thesis
fn shanghai_clock(clock: Clock) -> Result<Text, TimeError>
  intent "同一时刻按 UTC+8 看是早上八点。"
  example shanghai_clock(fake_clock(0)) => Ok("08:00")
  otherwise → format_time(clock, 0, "%H:%M", 28800)
```

不给（或给 `0`）时保持原样：真时钟按本机时区、假时钟按 UTC。**为什么不做
IANA 名字**：那要一整套历史规则表（每年几次立法变更、闰秒、缩写歧义），
而语言里没有「包数据文件」的通道；偏移是调用方确实知道的那个量。夏令时如果
要正确处理，调用方按自己的规则算好偏移再传。

**四个函数全部要 `Clock` 能力**：读时间和睡觉都是碰外部世界，纯函数里调它们是 `T0462`。

## 4. 已知不做

- **HTTP 的这几项**：跟随重定向、自动 gzip/zstd 解压、HTTP/2、代理、cookie 管理。3xx 原样返回；压缩体原样交回（用 `gzip_decompress` / `zstd_decompress` 自己解）；协议只有 HTTP/1.1。连接复用与 TLS 已经可用，见上表。
- **子进程**：流式读输出（现在是跑完一次性读回）、给子进程喂 stdin、信号与超时。
- **时区数据库与时间解析**：`format_time` 只接受秒级偏移，不认 `"Asia/Shanghai"` 这类名字（理由见 §3）；也没有把文本解析成时刻的内建（假 `Clock` 固定 UTC，与它无关）。
- **正则的语法子集**：支持字面量、`.`（不含 `\n`）、字符类 `[abc]` / `[a-z]` / `[^…]`、转义 `\d \w \s \n \t \r \\` 与任意 ASCII 标点的转义、锚点 `^ $`（只匹配整个文本的首尾）、分组 `(…)`、选择 `|`、量词 `* + ?`、有界重复 `{m}` / `{m,}` / `{m,n}`（`m ≤ n ≤ 1000`）。**不支持**反向引用、lookaround / 非捕获组 / 命名组（任何 `(?`）、`\b` / `\B` 等边界断言、`\A` / `\z` / `\G`、`\uXXXX`、递归与条件组——一律报 `RegexError.InvalidPattern(pattern, at)`，`at` 是第一个看不懂的码点下标。`regex_replace` 的替换串里 `$0` 是整串、`$1`–`$9` 是捕获组、`$$` 是字面 `$`。
