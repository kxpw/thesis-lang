# 变更记录

这份文件是 [specs/compatibility.md](specs/compatibility.md) 要求的**台账**：条文 §5 之外
的改动，每条都要写明类别（兼容 / 破坏）与判据编号。1.0 之后「破坏」行不再新增；
一旦新增，就说明兼容承诺被违反了。

编号的权威定义在 [compatibility.md](specs/compatibility.md) §1：G（语法）、S（语义）、
D（诊断）、L（库）、I（导入）、T（工具链）。

## 未发布

### 兼容

| 变更 | 判据 | 说明 |
|---|---|---|
| 依赖包的根算作允许 import 的范围 | B（缺陷） | 之前 `import` 的 `..` 只能走到入口包根，而 `[dependencies]` 解析出的依赖包在另一个目录里 —— "取到了依赖"与"能 import 它"之间是断的。现在依赖包根也进允许范围，相对路径可以指向依赖里的**非入口文件**（入口的导出本来就可见）。依赖仍须在同一工作区内。见 [cpp/docs/packages.md](cpp/docs/packages.md) |
| `thesis add --registry` 从索引挑版本 | L（工具） | 给包全名 + 版本区间，取注册表索引（JSON）、按 `semver` 选最高满足版本、走形态 ③ 取件并核对内容哈希，**写回钉死的 git 依赖**。注册表只做发现，构建不读它 —— 写回后 `fetch --offline` 照常通过。哈希不符时拒绝并给出两个哈希。`https://` 索引这一版不支持（CLI 不带 TLS 客户端），用 `http://` 镜像或 `file://`。见 [specs/registry-design.md](specs/registry-design.md) |
| 流式 JSONL 读取 | L（库） | `examples/jsonl.ths`：`json_stream_line(fs, reader, buffered, max_bytes)` 逐行读并解析，内存 O(单行)；缓冲由调用方持有，与 `csv_stream_reader` 同一形状。一行一个文档，解析复用 `json_parse`，空白行合法。见 [cpp/docs/stdlib-stage2.md](cpp/docs/stdlib-stage2.md) |
| `extern fn … -> Text` 修正返回值转换 | B（缺陷） | 以前把 C 的 `const char*` 原样当成有引用计数的 `Text`，任何 `extern fn` 返回 `Text` 都会段错误。现在走 `thesis_text_from_c_str` **复制**成运行时对象。见 [specs/foreign-handle-design.md](specs/foreign-handle-design.md) §8 |
| `extern fn` 不再被模块前缀改写 | B（缺陷） | 一个文件里出现任意 `pub` 会触发 `explicitExports`，`extern fn` 随之被当成「非导出」并改名为 `$mN$名字`，调用点报「没有定义的函数」。C 符号由链接器解析，不该经过导入层 |
| 数据库驱动：内存表引擎 | L（库） | `examples/db.ths` + `cpp/tests/support/db_support.cpp`：建表、插行、按列查、排序、计数、错误码 → `Result`。游标是句柄，逐条取；判空由 C 侧提供 `handle_is_null`。见 [specs/foreign-handle-design.md](specs/foreign-handle-design.md) §8 |
| `csv_stream_reader` 流式逐行读 CSV | L（库） | `csv_stream_reader(fs, reader, buffered, max_bytes) -> Result<Cursor, IoError>`，返回一条完整行与未消费的缓冲。引号字段跨行时继续读，切点由扫描器判定（报不报 `UnterminatedQuote`），所以与 `csv_parse` 共用一套引号规则。内存 O(单行)。见 [cpp/docs/tabular.md](cpp/docs/tabular.md) §6.2 |
| `format_time` 增加可选时区偏移 | L（库） | 第四参 `offset_seconds: Int = 0`，秒级、东正西负（UTC+8 是 `28800`）。给了它按 `gmtime` 看「挪过去之后」的墙上时间，与机器时区无关；不给或给 `0` 时保持原语义（真时钟本机时区、假时钟 UTC），现有程序行为不变。不认 IANA 名字。见 [cpp/docs/stdlib2.md](cpp/docs/stdlib2.md) §3 |
| JIT 代码注册 Win64 unwind 表 | T（工具链） | `thesis run` / `test` 的 JIT 产物把 `.pdata` 交给 `RtlAddFunctionTable`。之前 JIT 帧在系统里没有 unwind 条目，任何展开跨过它就死在 `STATUS_UNWIND_CONSOLIDATE`。现在两个平台共用 `setjmp`/`longjmp` 的恢复路径。见 [specs/http-service-design.md](specs/http-service-design.md) |
| HTTP 服务 per-request 陷阱隔离 | S（语义） | handler 内除以零、越界、栈溢出不再杀进程：这次请求回 500，服务继续跑后续连接。只接**带源码位置**的陷阱；运行时内部错误、内存耗尽照旧退出（70），因为它们可能发生在持锁或半写入的结构里。恢复是**丢弃帧**而不是展开：Windows 用 `RtlCaptureContext`/`RtlRestoreContext`（MSVC 的 `longjmp` 走 SEH，而 JIT 帧没有 unwind 表），POSIX 用 `setjmp`/`longjmp`。代价是被丢弃帧漏掉的引用计数对象，每次恢复都会在 stderr 打出泄漏量。见 [specs/http-service-design.md](specs/http-service-design.md) |
| `namespace` 声明 | G（语法） | 文件级自我命名。`namespace acme.math` 之后，`import lib/math` 在导入方绑定前缀 `math`，不必再写 `as`；`as` 优先，选择导入 `(a, b)` 一律平铺。一个文件一条、写在所有声明之前，违反报 `T0494`。没有 `namespace` 的模块行为完全不变。见 [specs/namespace-design.md](specs/namespace-design.md) |
| example 左边可以是调用链 | G（语法） | `example adder(1)(2) => 3`：左边仍从被测函数的一次调用开始，后面接对返回值的继续使用。返回闭包的函数因此写得出例子（以前只能靠 `T0411` 报「闭包不能比较」）。一般化到「值上的调用」：`f(1)(2)`、`compose(f, g)(0)` 都可写。见 [cpp/docs/closure-design.md](cpp/docs/closure-design.md) |
| `namespace` 从外来写法升格为真关键字 | G8 | 30 个真关键字 + 14 个外来写法 + 3 个为将来保留。`namespace` 作标识符从「报 T0205」变成「语法角色」，仍不能当名字 |

## v1.0.0 — 2026-11-29

首个冻结版本。语法、语义、诊断码与标准库签名从这一版起受 compatibility.md 约束。

**这一版本身没有破坏性变更**：它是起点。1.0 之前的破坏集中记在
[compatibility.md](specs/compatibility.md) §7 的台账里，本文不重复。

### 兼容

| 变更 | 判据 | 说明 |
|---|---|---|
| `thesis --version` / `-V` / `version` | T5（api-diff 看不到 CLI） | 新增入口，不改任何 `.ths` 的编译结果。版本号唯一来源是 `cpp/CMakeLists.txt` 的 `project(VERSION)` |
| `thesis new <目录>` | T5 | 生成 `thesis.toml` + 可运行可测的 `src/main.ths`；不覆盖已有包 |
| `-g` / `--debug` | T5 | 打开调试信息，与 `THESIS_DEBUG_INFO=1` 等价；不开时产物不变 |
| `DILocalVariable` + `dbg.declare` | T5 | `-g` 下每个 `let` 绑定可被调试器读出；不开时零变化 |
| CTest `tool_lines` / `tool_json_tool` / `tool_csv_tool` | T5 | 阶段 2 的三个工具进三平台 CI，不是语言变更 |

### 规格

| 变更 | 判据 | 说明 |
|---|---|---|
| `cpp/docs/debug-info.md` 新增 | — | 记录 `-g` 发什么、怎么验、四条已知边界 |
| §3.5.16 的六条「还没做」保持原样 | G1 | `namespace`、`../` 导入、`match` 分支条件、命名实参、远程 registry、JIT IPC 边界；都带诊断码，写出来不会静默失败 |

## 未发布 — v1.0.0 之后

### 兼容

| 变更 | 判据 | 说明 |
|---|---|---|
| 泛型 `impl<T> Trait for List<T>` | G5（新增产生式）、T3 | 旧程序一个字节不用改；新写法在 1.0 里本就不存在。同类型的具体 `impl` 仍优先，两条泛型 `impl` 重叠时报 `DuplicateName` |
| 新诊断 `T0493` | D2（新增码） | 泛型 `impl` 的方法写了 `example`：例子必须钉住具体类型 |
| 新内建 `bytes_from_list` | L1（加函数）、G5 | `List<Int>` → `Option<Bytes>`，元素必须在 0..255（越界给 `None`，不截断） |
| 命名实参 `f(w: 1, h: 2)` | G5（新增产生式）、T3 | 位置实参在前、命名在后；名字必须存在且不重复；只能省略末尾的默认值。只对本文件声明的函数成立 |
| `import ../x`（包内向上导入） | G5（新增产生式）、T3 | `..` 只能在工作区根内部向上走；跨出包根报「导入路径越界」。独立脚本没有工作区，`..` 仍越界 |
| 7 个定宽类型 | G5（新增类型名）、L1 | `I8` `U8` `I32` `U32` `I64` `U64` `F32`，各带 `X_from_int` / `int_from_x`（`F32` 是 `f32_from_float` / `float_from_f32`）。收窄查范围给 `None`，运算在宽度内回绕，比较按符号性；`Int` / `Float` 保持原名，所以 `I64` 与 `Int` 是不同类型 |
| 6 个位运算内建 | L1（加函数）、G5 | `int_and` / `int_or` / `int_xor` / `int_not` / `int_shl` / `int_shr`（算术右移）。移位数不在 0..63 时按「移光」给结果，不是未定义；用户定义的同名函数优先 |
| 库 `examples/lib/binary.ths` | L1 | 定长大端/小端整数的读写：`read_u16_be/le`、`read_u32_be/le`、`write_u16_be/le`、`write_u32_be/le`；越界读给 `None`，写只保留低位 |
| 库 `examples/lib/cli.ths` | L1 | `has_flag` / `option` / `int_option` / `positionals`；认 `--name=值` 与 `--name 值` 两种写法，不合并短名，`valued` 名单由调用者给 |
| 库 `examples/lib/dates.ths` | L1 | UTC 日期：`civil_from_seconds` / `iso_date` / `iso_datetime` / `days_from_civil` / `weekday`；用 Hinnant 的 civil-from-days 算法，纯整数运算，不需要新能力 |
| 库 `examples/lib/random.ths` | L1 | 在 `crypto_random_bytes` 上的均匀抽样（拒绝采样避免取模偏差）：`random_word` / `random_below` / `random_int` / `random_bool`，都要 `Foreign` 能力 |
| 库 `examples/lib/codec.ths` | L1 | 十六进制与 base64 的编码/解码，纯 thesis 实现，43 条 example |
| `thesis add --version <区间>` | T5、L1 | 从远端 tag 里挑满足区间的最高稳定版本，再钉成提交号；单依赖选取，不是跨包求解。旧写法（`--rev` / 不带参数）不受影响 |
| 元组 `(A, B)` 与 `let (a, b) = …` | G5（新增产生式）、T3 | 旧程序不受影响。`(a)` 仍是括号、`()` 仍是 `Unit`；相等按字段逐个比；含闭包/句柄的元组不能比较（`T0411`）；元组暂不能作 `Map` 键 |
| 11 个浮点数学内建 | L1（加函数）、G5 | `float_sqrt` / `sin` / `cos` / `tan` / `log` / `exp` / `floor` / `ceil` / `round` / `abs` / `pow`；输入输出都是 `Float`，NaN 与无穷按 IEEE 原样传出。旧程序不受影响（新名字在 1.0 里不存在） |

**这是一次规格反转，要如实记下来**：4.3 曾把「泛型 impl」写成**决定不做**
（理由：`impl<T: A> B for T` 与 `impl<T: C> B for T` 重叠时选谁都需要约束
求解）。现在的实现把范围收窄到「类型参数必须出现在目标类型里」，重叠不
靠求解、直接报错，兜底 `impl<T> Trait for T` 仍然拒绝。原决定与理由改写在
[LANGUAGE.md](LANGUAGE.md) §3.5.4。

## 怎么加一条

1. 改动按 compatibility.md §5 分类：兼容（C）、破坏（B1 编译不过 / B2 行为变了）。
2. 破坏类只能发生在 1.0 之前，或按 §4 的提案流程通过。
3. 每条写清**判据编号**和**是否能被 `thesis api-diff` 判到**——后者判不到的，
   要写一条 `thesis test` 的回归用例。
