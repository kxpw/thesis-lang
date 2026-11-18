# 标准库第二层：设计稿

状态：**设计稿（4.5）**。范围是 ROADMAP §3 阶段 4 的 4.5 行——
「HTTP 客户端、时间、子进程、正则——经 4.1 接现成的 C 库」。

**本包只做两条线（子进程、时间），另两条只写接口和接入计划**（§3.3 / §3.4）。
理由在 §6：本机既没有 libcurl，也没有 RE2 / PCRE，而 4.5 的验收标准要求
「对一个本地起的真实服务再跑一遍对照」——那条对照在取到库之前根本跑不起来。

格式照 [const-design.md](../const-design.md)：问题 → 候选 → 选了哪个 → 已知不做。
实现里的注释只留结论，理由都在这里。

---

## 1. 要解决的问题

ROADMAP §3 的 4.5 是「标准库第二层」：language 层面已经有能力参数（2.1）、
文件与流（2.3）、文本（2.4）、集合（2.5）、数值（7.4），4.1 又开了调 C 库的口子。
缺的是**一个程序要替掉 shell 脚本时所必需的四件事**：跑子进程、看时间、发 HTTP、匹配正则。

它们有一个共同点，也是这一包真正的技术问题：**四件事全都要碰外部世界，
所以四件事都得从「能力参数」这条既有规则里走**，不能新开一条通道。
否则「没有能力形参的函数是纯的、它的例子一定可重放」这句话就有了四个例外。

第二件必须回答的事写在 4.5 的验收标准里：**「example 用假能力，不碰真实网络；
对一个本地起的真实服务再跑一遍对照」**。也就是说这四条线每条都要给出
「假的怎么造、真的怎么验」两个答案，缺一个都不算做完。

---

## 2. 子进程（`Process`）

### 2.1 接口形状

```thesis-sketch
enum ProcessError
  Denied(command: Text)         # 假 Process 没有这条命令的记录；真路径下 OS 拒绝启动
  SpawnFailed(command: Text)    # shell 起不来（_popen 返回 null）
  InvalidOutput(command: Text)  # 捕获到的字节不是合法 UTF-8

enum ProcessOutput
  ProcessOutput(command: Text, code: Int, stdout: Text, stderr: Text)

fn run_process(proc: Process, command: Text) -> Result<ProcessOutput, ProcessError>

fn fake_process() -> Process
fn fake_process_result(proc: Process, command: Text, code: Int,
                       stdout: Text, stderr: Text) -> Process
```

`Process` 这个名字早就占好了（ROADMAP-DETAIL §2.1 的能力表第 6 行、§9 的内建类型名），
本包把它从占位名变成真能力：进了 `isIoBuiltinName` 的表，
于是「纯函数里调 `run_process`」自动是 `T0462 ImpureCall`，
「把 `Process` 捕获进闭包 / 存进集合 / 返回」自动是 `T0461 CapabilityEscapes`。
一条新规则都不用加。

### 2.2 三个语义裁定

**裁定一：非零退出码不是错误。** `code` 是 `ProcessOutput` 的字段，不是 `Err`。
理由和 shell 的 `$?` 一样：`grep` 没匹配到返回 1、`diff` 发现差异返回 1，
这些是**被调用程序的正常回答**，不是 thesis 这一侧失败了。
如果非零就报 `Err`，7.6 重写 `build.cmd` 时每条命令都要先判断
「这个退出码算不算失败」，而这正是调用方才知道的事。

反面：`Err(ProcessError.…)` 只留三种「根本没跑起来或结果不可用」：
被假能力拒绝（`Denied`）、shell 起不来（`SpawnFailed`）、输出不是 UTF-8（`InvalidOutput`）。

**裁定二：stdout 与 stderr 分开捕获。** `_popen` 只给一个流，所以运行期把命令
写成「命令 + 追加两条重定向」，重定向到两个临时文件，跑完读回来、删掉：
Windows 上 `_popen` 走 `cmd.exe /c`、POSIX 上走 `sh -c`，
两者的重定向语法在这里恰好一致（`1>文件 2>文件`），退出码也都由 shell 透传。
代价写在 §6：重定向接在**整条命令行**末尾，所以 `a && b` 只重定向 `b`——这是 shell 语义，
不是 thesis 发明的。

**裁定三：假 `Process` 默认拒绝执行。** 空的假 Process 里没有任何命令的记录，
`run_process(fake_process(), "任意命令")` 一律 `Err(ProcessError.Denied(command))`。
这一条是**例子的确定性**所依赖的：`examples/stdlib2.ths` 里每一条 `run_process`
的 example 都走假路径，一个真进程都不会起（验收标准「example 不碰真实网络」的同一条）。
要演示成功路径，用 `fake_process_result(proc, 命令, 退出码, stdout, stderr)` 预置一条记录——
它和 `fake_fs_file(fs, 路径, 内容)` 是同一个形状：假能力是**输入**，
预置数据只影响输入这一侧。

### 2.3 候选：为什么不是「纯 `extern fn`」

ROADMAP-DETAIL §4.5 的字面意思是「经 4.1 接现成的 C 库」，最直接的做法是在
`.ths` 里写 `extern fn` 包住 C 运行时的 `_popen` / `_pclose`。**这条路走不通**，
证据是 4.1 自己定下的白名单（[ffi-design.md](ffi-design.md) §2 规则二、§3 的表）：

| C 侧的签名 | 它需要跨界的类型 | 4.1 的白名单里有吗 |
|---|---|---|
| `FILE *_popen(const char *, const char *)` | 返回 `FILE *`（不透明指针） | 没有 |
| `size_t fread(void *, size_t, size_t, FILE *)` | 要可变缓冲区 + `FILE *` | 没有 |
| `struct tm *localtime_s(...)` | 要 `struct tm *` | 没有 |
| `size_t strftime(char *, size_t, const char *, const struct tm *)` | 要可变缓冲区 + `struct tm *` | 没有 |

白名单只有 `Int` / `Float` / `Bool` / `Bytes` / `Text`（ffi-design §2）。
`FILE *`、`struct tm *`、可变缓冲区一个都不在里面，而且是**故意**不在里面的：
放进来就要先定义「thesis 侧的不透明句柄长什么样、谁负责释放」，
那是另一门语言的问题，4.1 明确不做。

候选与裁定：

| 候选 | 为什么不要 |
|---|---|
| ① 语言层 `extern fn` 包 `_popen` | 上表：白名单表达不了它的签名。写出来的签名和 C 侧不是一回事，属于未定义行为 |
| ② 给 FFI 加一个不透明句柄类型 | 改 4.1 已经冻结的模型（「能跨过去的只有五种」）。要动的是一整包设计，不是 4.5 |
| ③ 用 `system()`（它恰好是 `const char* -> int`，能写出来） | 拿不到 stdout，而 7.6 要靠它读构建日志；而且它同样起 shell，没有更安全 |
| ④ **原生内建 + 运行期调 C 运行时**（选中） | 见下 |

**选 ④**：`run_process` 是内建（和 `fs_read`、`println` 同一层），
它的实现落在 `cpp/runtime/process.cpp`，在那里**直接调 C 运行时的 `_popen` / `_pclose`**
（POSIX 上 `popen` / `pclose`）。也就是说：

> 「经 4.1 接现成的 C 库」这件事发生在**运行期那一层**——C++ 直接调 C 运行时；
> 语言这一层暴露的是能力参数。能出现在 thesis 签名里的类型只有那五种，
> 而 `_popen` 的签名不在五种之内，所以它只能是内建，不能是 `extern fn`。

这不是绕过 4.1：4.1 解决的是「**用户**怎么调一个 C 库」，而这里要的是
「**标准库自己**怎么用 C 运行时」，后者一直走的是 `runtime/*.cpp`
（`fs_read` 就是这么调 `std::fopen` 的）。4.1 的价值在这一包里仍然成立：
它是**用户**接第三方库的口子，`examples/ffi.ths` 与 `cpp/tests/ffi.cpp` 已经钉住了。

这条裁定要写进 ROADMAP-DETAIL 的 4.5 行（本包不改 ROADMAP，留给合并的人回填）。

---

## 3. 时间（`Clock`）

### 3.1 接口形状

```thesis-sketch
enum TimeError
  InvalidInstant(seconds: Int)     # localtime_s / gmtime_s 拒绝这个时刻
  InvalidFormat(format: Text)      # strftime 写不下或格式不合法

fn now_seconds(clock: Clock) -> Int
fn now_millis(clock: Clock) -> Int
fn sleep_seconds(clock: Clock, seconds: Int) -> Unit
fn format_time(clock: Clock, epoch_seconds: Int, format: Text) -> Result<Text, TimeError>

fn fake_clock(start_seconds: Int) -> Clock   # 已有，本包把它变成真的有状态
```

四个函数全部进 `isIoBuiltinName` 的 `Clock` 那一格：**读时间和睡觉都是碰外部世界**，
所以纯函数里调它们是 `T0462`。这一条和 `fs_*` 完全对称。

### 3.2 候选：真假两条路径的语义

**候选一：真 `Clock` 用 OS 的墙上时钟，假 `Clock` 用「固定时刻」哨兵。**
否决：那样 `format_time(fake_clock(0), 0, "%Y")` 会依赖运行这台机器的时区，
例子在不同机器上给出不同答案——例子就不再是规格（ROADMAP §1.2）。

**候选二（选中）：假 `Clock` 是一台虚拟时钟。**

- 起点由 `fake_clock(起始 Unix 秒)` 给定；
- `now_seconds` / `now_millis` 读它，**不读系统时钟**；
- `sleep_seconds(clock, n)` 不睡，只把虚拟时钟往前拨 `n` 秒，立刻返回
  （和 Go 的 testing clock 同一个思路）；
- 时区**固定 UTC+0**，`format_time` 走 `gmtime` 而不是 `localtime`。

于是例子全部确定：`format_time(fake_clock(0), 0, "%Y-%m-%d %H:%M:%S")` 在任何机器、
任何时区都是 `Ok("1970-01-01 00:00:00")`。

**真 `Clock`** 按 ROADMAP-DETAIL §4.5 的点名走 C 运行时：
`time` 拿秒、`std::chrono` 拿毫秒、`sleep_for` 睡、`localtime_s` + `strftime` 格式化
（POSIX 上 `localtime_r`）。

**真假不同在哪，写在文档里**：真路径是本机时区、真的流逝；假路径是 UTC、虚拟流逝。
这一条**不能**用 2.1 的「真假行为一致」来要求——时间的真值本来就不可重放，
假时钟的作用是把「不可重放」关进例子之外。验收因此分两半（§5）：
例子全部走假的，真路径用「形状断言」（同一个时刻格式化两次结果相同、
`now_seconds` 单调不减、`sleep_seconds(clock, 0)` 是空操作）。

### 3.3 候选：为什么 `format_time` 返回 `Result`

`strftime` 失败是真会发生的：缓存区不够（本包 8192 字节）、时刻超出
`localtime_s` 能表示的范围。**静默返回空文本**会让「格式串写错了」看起来像
「时间就是空的」。返回 `Result<Text, TimeError>` 和 `fs_read -> Result<Text, IoError>`
是同一个形状：错误是具名枚举（ROADMAP §10 第 9 条），`TimeError` 按需注入
（和 `IoError` / `TextError` 同一套做法，`parser.cpp` 里那份合成声明）。

`now_seconds` / `now_millis` / `sleep_seconds` 不返回 `Result`：它们没有可失败的地方
（`time()` 不失败，`sleep_for` 不失败）。

---

## 4. HTTP 客户端：只写接口与接入计划

**本包不做实现**（理由见 §6）。下面是**定下来的接口形状**和**接入步骤**，
留给 6.2「网络」。

```thesis-sketch
enum HttpError
  Connect(host: Text, cause: Text)      # DNS / 连接失败
  Tls(host: Text, cause: Text)          # 握手失败或证书不通过
  Timeout(url: Text, millis: Int)
  TooLarge(url: Text, limit: Int)       # 超过响应体上限

enum HttpResponse
  HttpResponse(status: Int, headers: List<Text>, body: Text)

fn http_get(net: Net, url: Text) -> Result<HttpResponse, HttpError>
fn http_post(net: Net, url: Text, body: Text, content_type: Text) -> Result<HttpResponse, HttpError>

fn fake_net() -> Net
fn fake_net_response(net: Net, url: Text, response: HttpResponse) -> Net
```

三条留给 6.2 的形状决定（现在只记下，不改）：

1. **能力是 `Net`，不是 `Console`。** 名字已经占好（§9 的内建类型名）。
   本包让它**报错而不是静默编译**（`T0473`，§5）：`fn f(net: Net)` 现在会明确说
   「`Net` 要 6.2 才实现」，而不是拿到一个假的 `null` 之后在运行期神秘失败。
2. **`http_get` 走假的就完全确定。** `fake_net_response` 是 `fake_fs_file` 的翻版：
   假 `Net` 里预置「这个 URL 回这个响应」，example 因此不碰网络（4.5 验收标准原文）。
   真路径的对照是 6.2 的「本地起一个真实服务」（4.5 验收标准的后半句）。
3. **没有「打开的连接」这种二等值。** 和 2.3 的「第一版只有整文件操作、没有文件句柄」
   同一条裁定：`http_get` 一次请求一次返回，连接池藏在运行期里，
   不进类型系统。连接池和 `Net` 的假/真分派都留给 6.2。

**接入计划（6.2 照这个做）：**

| 步 | 做什么 | 验收 |
|---|---|---|
| 1 | 传输层选型：先用**明文的 HTTP/1.1 over socket**（`runtime/net.cpp` 调 OS socket），不引第三方 | 对一个本地 `python -m http.server` 拉的 GET/POST 用例全过 |
| 2 | TLS：**静态链一个现成的库**（候选 BoringSSL / mbedTLS），不让用户装东西 | 用该库自己的测试向量（ROADMAP-DETAIL §6.2 标准①原文） |
| 3 | 能力：`Net` 从占位名变成真能力（照本包 `Process` 的做法进 `isIoBuiltinName`） | 纯函数里调 `http_get` 是 `T0462`；`Net` 捕获/存储/返回是 `T0461` |
| 4 | 假 `Net` + 录制回放（6.7）：把一次真实交互录成 example 的输入 | 同一个 example 在无网络机器上重放结果不变 |
| 5 | 把 `T0473` 对 `Net` 的报错删掉 | 上面那条夹具改成「正例」 |

**为什么不用 libcurl 当第一步**：它是 C 库，确实可以 `extern fn` 一层薄接口——
但它的接口全是 `CURL *` 句柄和回调函数指针，正好落在 4.1 明确不做的两格里
（不透明句柄、回调）。要走通就得先把 4.1 扩成两包，而 6.2 本来就要自己定
「连接池 / 超时 / 上限」的语义。先自己的 socket 层，TLS 再借库，是顺的。

---

## 5. 正则：只写接口与接入计划

**本包不做实现**（理由见 §6）。

```thesis-sketch
enum RegexError
  InvalidPattern(pattern: Text, at: Int)   # at 是第一个看不懂的字符的下标（码点）

enum RegexMatch
  RegexMatch(start: Int, end: Int, groups: List<Text>)

fn regex_match(pattern: Text, s: Text) -> Result<Bool, RegexError>
fn regex_find(pattern: Text, s: Text) -> Result<Option<RegexMatch>, RegexError>
fn regex_replace(pattern: Text, s: Text, to: Text) -> Result<Text, RegexError>
```

三条形状决定：

1. **正则不碰外部世界**，所以**不需要能力形参**。它是纯函数：`regex_find` 的
   example 直接给字符串，不需要 `fake_*`。这一条和 text 那一族（`text_split` 等）一致。
2. **下标按码点**，和 2.4 的裁定一字不差（`text_len` / `text_slice` 按码点），
   不是字节、也不是用户看到的「字」。
3. **失败是具名的**：`InvalidPattern` 带位置。**不做**「返回 `Option` 把错误吞掉」——
   写错的正则和没匹配上是两件事。

**接入计划（候选与理由）：**

| 候选 | 优点 | 为什么不选 / 什么时候选 |
|---|---|---|
| ① 自己写一个回溯实现 | 零依赖，几百行 | 回溯有指数级最坏情况（ReDoS），而 thesis 的立场是「确定、可重放」；除非限制成「不支持嵌套量词」的子集，否则和立场冲突 |
| ② **接 RE2**（选中） | 线性时间保证、无 ReDoS；纯 C++，可以静态链进 `runtime/` | 大依赖（~1 MB 源码），要在 `thesis_collections` 里加一个第三方目录 |
| ③ 接 PCRE2 / Oniguruma | 功能最全（回溯引用、lookaround） | 同样是回溯引擎，最坏情况同 ①；功能全在这一版不是需求 |
| ④ `extern fn` 接系统正则 | 不增加构建负担 | 三平台的 C 正则库接口各不相同（`regex.h` 的 `regcomp` 语义有差异），会给「三平台结果相同」加一个新变量 |

选 ② 的理由就一条：**RE2 的复杂度保证和这门语言的立场一致**——
example 必须确定，那么一个「同一个输入可能跑 1 ms 也可能跑 1 小时」的正则库
不该进标准库。落地顺序：把 RE2 源码放进 `cpp/third_party/re2/`、
在 `thesis_collections` 里编成一个静态库、加 `runtime/regex.cpp` 做三个原语、
按 §5 的三个签名接进 `types_call.cpp` / `emit_calls.cpp`（和本包子进程那条线同一个改法）。

**本机为什么不做**：没有 RE2 的源码或二进制，而且这一轮不联网（硬性约束）。
自己写则落进 ① 的 ReDoS 问题，是**故意**不做，不是来不及。

---

## 6. 诊断码

本包只加一条：**`T0473 CapabilityUnimplemented`**。

```text
T0473  用到「名字占住了但还没有实现」的能力
```

- 触发点：签名里出现 `Net`（`imports.cpp` 的类型解析处）。
- 为什么加：capability-design.md §1 原文写着「`Net` 和 `Process` 的名字先占住，
  写出来是「**还没有实现**」的带码错误，而不是「不认识的名字」」。
  实现时发现这条只做了一半：名字认得（不报「不认识的名字」），
  但**没有**报「还没有实现」——`fn f(net: Net)` 会静默地拿到一个 `null`，
  然后运行期神秘失败。本包把 `Process` 和 `Clock` 变成真的，
  只剩 `Net` 停在这个状态，正好把这条码补上（HTTP 是 4.5 的交付物之一，
  没做就要如实说，而不是让它看起来能用）。
- **不改已有的码**：`T0461`（能力逃逸）、`T0462`（纯函数调 I/O 内建）、
  `T0464`/`T0465`/`T0466`（4.1 的 FFI 三条）全部照旧，
  新能力直接落进它们的判据里。
- 夹具：`cpp/fixtures/phase4/err-net-unimplemented.ths`（`golden.cpp` 的
  `checkCodeCoverage` 会扫到它，码表覆盖因此仍然 100%）。

`Env` 也是占位名（`env_get` 至今不要求 `Env` 能力），但那是 2.3 的账，
不在这一包里动它——记在 §7，不改行为。

---

## 7. 已知不做

**这一包明确不做的六件事**（每条都有理由，不是「没时间」）：

| 不做 | 为什么 |
|---|---|
| **HTTP 客户端的实现** | 本机没有 libcurl，也没有任何 TLS 库；4.5 的验收标准要求「对一个本地起的真实服务再跑一遍对照」，没有传输层就没法跑那条对照。只交了接口形状与接入计划（§4）。做它的正主是 6.2「网络」，那里才有 `Net` 能力的真交付和超时/上限/连接池的语义 |
| **正则的实现** | 本机没有 RE2 / PCRE / Oniguruma，也不联网取。自己写一个回溯引擎会把「example 一定确定」这条承诺变成「大多数输入确定」（ReDoS），选型理由与落地顺序见 §5 |
| **`_popen` 走语言层 `extern fn`** | §2.3 的表：`FILE *` / `struct tm *` / 可变缓冲区不在 4.1 的五种跨界类型里。走的是「标准库自己调 C 运行时」那条既有的路（`fs_read` 调 `fopen` 也是这么做的） |
| **标准输入/输出的重定向、管道、后台作业** | `run_process` 是同步的「跑完拿结果」。`a \| b`、`&`、重定向用户可以直接写进命令字符串（shell 语义），标准库不解析它 |
| **`ProcessOutput` 超时 / 取消** | 要超时就得能杀进程树，而 `_popen` 只给 shell 的句柄——那需要 4.4 的取消语义和 6.1 的并发基础。真要做，正主是 6.1/6.5 |
| **`Env` 能力的真交付** | `env_get` 至今是纯内建（不要求 `Env` 形参），这是 2.3 留下的口径，本包不顺手改——改了会动 2.3 的验收 |

还有两条**已知代价**（做了但不够好，如实记下）：

- **命令走 shell**：`run_process` 的命令字符串会被 `cmd.exe /c` / `sh -c` 解释。
  这是 7.6 需要的（重写 `build.cmd` 靠的就是这一层），代价是命令注入是调用方自己的事，
  而且用户要自己给含空格的路径加引号。
- **重定向接在整条命令末尾**：`a && b` 只有 `b` 的输出被单独捕获，`a` 的输出
  落回管道（运行期把它追加到 `stdout` 上）。这是 shell 语义，文档写明。

---

## 8. 过 ROADMAP §4 的两问

**问一：它让六条原则里的哪一条变弱了？**

原则 1.2「示例即规格」在**时间**这条线上变弱了一点：真 `Clock` 不可重放，
所以 `now_seconds` 的 example 只能断言一个虚拟时钟的读数，真路径只能用形状断言
（§3.2）。我们接受这个代价——把不可重放关进「假时钟 + 形状断言」这两个盒子里，
比让 `now_seconds` 变成一个纯内建（那会让「纯函数一定可重放」这句话当场破功）好得多。
这一条写进提交说明。

**问二：它有没有让「意图和例子进语法」这个卖点更强？**

有，而且是这一包的主线。四条线各自都要回答「假的怎么造」，而答案**全都**
落在既有机制里：假 `Process` 是 `fake_fs_file` 的翻版、虚拟 `Clock` 是
`fake_clock` 的翻版、假 `Net` 是 `fake_fs` 的翻版，正则根本不需要假的（它纯）。
也就是说，一个新能力要进标准库，要交的东西是**一张假的构造器 + 一组 example**，
而不是一段「怎么 mock」的说明——审一个包能不能碰外部世界，
仍然只看签名（`Process` / `Clock` / `Net` 写在形参上）和例子。

---

## 9. 落地顺序（实现看的部分）

1. **本设计稿先合入**（本文件）。
2. **子进程**：`runtime/process.{h,cpp}`（`thesis_fake_process_new` /
   `thesis_fake_process_put` / `thesis_process_run_raw`），
   `emit_stdlib2.cpp` 组装 `Result<ProcessOutput, ProcessError>`，
   `parser.cpp` 按需注入两个枚举，`types_call.cpp` 加参数规则。
3. **时间**：`runtime/clock.{h,cpp}`（`thesis_fake_clock_new` /
   `thesis_clock_now_nanos` / `thesis_clock_sleep_nanos` / `thesis_clock_format_raw`），
   `TimeError` 按需注入。
4. **诊断**：`T0473` 追加到 `codes.h` **末尾**，各写 `thesis explain` 正文；
   `fixtures/phase4/err-net-unimplemented.ths`。
5. **例子与文档**：`examples/stdlib2.ths`（每个公开函数至少一条 example，全用假能力）、
   `cpp/docs/stdlib2.md`、`LANGUAGE.md` 一小节。
6. **验收**：`cpp/tests/stdlib2.cpp` + 新 CTest 目标 `stdlib2`；
   `specs/verifications/PHASE-4.5.md` 记实测数字与未做清单。
