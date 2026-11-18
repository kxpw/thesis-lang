# 工作包 4.5：标准库第二层

状态：**部分完成（2026-11-18）**。子进程与时间**可用**，HTTP 客户端与正则**未实现**
（本机没有对应的 C 库）。设计稿 [stdlib2-design.md](../stdlib2-design.md) 先于实现合入。

## 范围

ROADMAP §3 阶段 4 的 4.5：「HTTP 客户端、时间、子进程、正则——经 4.1 接现成的 C 库」。
依赖 4.1（`extern fn` / `Foreign`）。

## 1. 为什么不是 `extern fn` 包 C 库（设计稿 §2.3）

ROADMAP 的字面意思是「经 4.1 接现成的 C 库」，但**4.1 自己的白名单挡住了这条直路**：

| C 侧签名 | 它需要的跨界类型 | 4.1 白名单里有吗 |
|---|---|---|
| `FILE *_popen(const char *, const char *)` | 返回 `FILE *`（不透明指针） | 没有 |
| `size_t fread(void *, size_t, size_t, FILE *)` | 可变缓冲区 + `FILE *` | 没有 |
| `struct tm *localtime_s(...)` | `struct tm *` | 没有 |
| `size_t strftime(char *, size_t, const char *, const struct tm *)` | 可变缓冲区 + `struct tm *` | 没有 |

白名单只有 `Int` / `Float` / `Bool` / `Bytes` / `Text`，而且是**故意**只放这些的——
放进来就要先定义「thesis 侧的不透明句柄长什么样、谁负责释放」，那是另一门语言的问题。
所以子进程与时间是**运行期内建**（和第二层的 `fs_*` 同一层），不是用户可见的 `extern fn`。
这一条是 4.5 最重要的实现裁定，**不是绕过 4.1，而是 4.1 的边界在这里被如实遵守**。

## 2. 落地的东西

### 子进程（可用）

```thesis
fn run_process(proc: Process, command: Text) -> Result<ProcessOutput, ProcessError>
```

- `ProcessOutput.ProcessOutput(command, code, stdout, stderr)`。**非零退出码是 `Ok`**
  ——它是被调用程序的正常回答，不是 thesis 这一侧失败了。
- `ProcessError` 只留三种「根本没跑起来或结果不可用」：`Denied(command)`
  （假 `Process` 拒绝）、`SpawnFailed`、`InvalidOutput`（不是合法 UTF-8）。
- **实现**：运行期把命令写成「命令 + 两条重定向到临时文件」，经 `_popen`
  （Windows `cmd.exe /c`、POSIX `sh -c`）跑完读回来、删掉。stdout 与 stderr 分开捕获。
  **代价**（设计稿 §6）：重定向接在整条命令行末尾，所以 `a && b` 只重定向 `b`——shell 语义。
- **假 `Process`**：`fake_process()` 里没有命令记录，`run_process` 一律
  `Err(Denied(command))`；要演示成功路径用
  `fake_process_result(proc, 命令, 退出码, stdout, stderr)` **预置**一条记录
  （和 `fake_fs_file` 同一个形状：假能力是输入）。
- `Process` 在 `isIoBuiltinName` 那张表里 → 纯函数里调 `run_process` 是 `T0462`。

### 时间（可用）

| 函数 | 签名 |
|---|---|
| `now_seconds` | `(clock: Clock) -> Int` |
| `now_millis` | `(clock: Clock) -> Int` |
| `sleep_seconds` | `(clock: Clock, seconds: Int) -> Int`（**返回睡醒后的读数**） |
| `format_time` | `(clock: Clock, epoch_seconds: Int, format: Text) -> Result<Text, TimeError>` |

**`sleep_seconds` 返回 `Int` 而不是 `Unit`**：语言里语句位置只接受 `Unit` 类型的调用，
返回 `Unit` 的话它只能当尾部表达式用。返回睡醒后的读数既能当语句用，又顺带给了「现在几点」。
理由写在 `runtime/clock.h`。

**假 `Clock` 是固定时刻，不读这台机器的墙上时钟**——所以
`format_time(fake_clock(0), 0, "%Y-%m-%d")` 在任何机器上都给 `Ok("1970-01-01")`。
让例子依赖机器时区，例子就不再是规格（ROADMAP §1.2）。

## 3. **未实现**的两块（如实记录）

| 模块 | 为什么没做 | 交付了什么 |
|---|---|---|
| **HTTP 客户端** | 本机没有 libcurl；而且 HTTP 需要 sockets，那是 `Net` 能力（6.2），4.5 拿不到 | 设计稿 §4 的接口形状 + 接入计划 |
| **正则** | 本机没有 RE2 / PCRE；MSVC 也没有 POSIX `regex.h` | 设计稿 §5 的接口形状 + 接入计划（含「为什么不用 thesis 自己写一个最小子集」的取舍） |

## 4. 验收（ROADMAP-DETAIL §6 的 4.5 表）

| 标准 | 结果 |
|---|---|
| 每个公开函数有 `intent` 和 example | ✅ `examples/stdlib2.ths` **23 条 example**，覆盖子进程的三个变体、两步构建、假 `Process` 拒绝、假 `Clock`、`format_time` |
| example 用假能力，不碰真实网络 | ✅ 23 条 example 一条真进程都不起（假 `Process` 全部 `Denied` 或走预置记录） |
| 对一个本地起的真实服务再跑一遍对照 | ⚠️ **部分**：HTTP 没实现，所以没有「真实服务」可对。**子进程与时间有真路径对照**：`cpp/tests/stdlib2.cpp` 用真 `Process` 起真命令、真 `Clock` 读墙上时钟 |

## 5. 实测

| 项 | 结果 |
|---|---|
| 构建 | `build.cmd` 通过（MSVC 18 + LLVM 23.1.5） |
| `ctest` | **26/26 通过**（基线 25 + 新增 `stdlib2`） |
| `thesis test examples` | **760 条通过**（基线 737 + `stdlib2.ths` 的 23） |
| `stdlib2` 测试 | 6 组用例：真 Process 跑真命令、非零退出码走 `Ok`、纯函数起进程被拒（`T0462`）、假 Process 一律拒绝、假 Clock 确定性、`examples/stdlib2.ths` 全过 |
| 文档 | `cpp/docs/stdlib2.md`；`LANGUAGE.md` 未改（4.5 没动语言层，`Process` 名字在 §9 的能力表里早就占好了） |

## 6. 遇到的问题

1. **`sleep_seconds` 一开始写不出「当语句」的用法。** 语言语句位置只认 `Unit` 类型的
   调用，所以设计稿从「返回 `Unit`」改成「返回睡醒后的 `Int`」。这一条写在
   `runtime/clock.h` 与设计稿 §3，因为下一个写时间函数的人还会撞到它。
2. **`_popen` 只有一个流。** 要分开拿 stdout / stderr，只能在命令行末尾接两条重定向；
   而重定向接在**整条命令**上，所以 `a && b` 只有 `b` 被重定向。这是 shell 语义，
   写进设计稿 §6 的已知代价，不是 thesis 发明的。

## 7. 没做的

- HTTP 客户端与正则的实现（见 §3）。
- 流式读子进程输出（现在是跑完一次性读回）、给子进程喂 stdin、信号与超时。
- 时区的显式指定（`format_time` 走本机时区）。
