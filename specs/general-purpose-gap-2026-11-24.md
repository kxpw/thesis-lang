# 距离「通用语言」还差什么

> 盘点日期：2026-11-24。对象是当前工作树（分支 `feat/service-foundation`，HEAD `e70c2b1`）。
> 方法：ROADMAP §1.2 的五条判据 + 30 个探针程序逐条实测 + 直接读源码/CI。
> 所有「现状」列都是跑出来的或有文件行号；所有「缺口」列都写明它是**设计决定**还是**没做**。
>
> 一句话结论在 §1，逐项清单在 §3–§8，优先级在 §10。想直接看「先做什么」跳到 §10。

---

## 2026-11-28 复核（工作树，未提交）

> 复核对象：`feat/service-foundation` 工作树。HEAD 仍是 `e70c2b1`，但有 91 个文件、
> 4564 行新增未提交。11-24 之后有两项 P0 在工作树里落地，本文 §0 与 §10 的相关条目已经过时。

| 11-24 说 | 11-28 实测 |
|---|---|
| `derive Json` 报 `T0478` | 编码 `Json.encode(p)` 与解码 `json_decode::<Point>(text)` 都可用；`.scratch/gap-probe/p33_jsondecode.ths` 往返通过。限制仍在：只支持非泛型具名枚举，任意 JSON 值、泛型枚举、`List`/`Map` 字段的组合仍要走 `examples/json.ths` |
| 源码 0 处 `DIBuilder` / `!dbg` | `THESIS_DEBUG_INFO=1 thesis emit examples/greet.ths` 生成 `DISubprogram` 与 `DILocation`（21 处 `!dbg`）。只有环境变量：没有 `-g` 命令行开关、没有文档、没有 lldb/VS 断点验收 |
| CI 两个 LLVM 资产 404 | `automation.yml` 已改用 `LLVM-23.1.5-Linux-X64` / `LLVM-23.1.5-macOS-ARM64`；但这是**未提交**改动。最近一次远端运行（11-20）仍是 failure，4s/2s 即挂，没有新的绿记录 |
| 文档与实现脱节 | 部分修好：`stdlib2.md` 的正则/TLS、`LANGUAGE.md` §9 的集合/`for` 已对齐。本轮已把剩下的 Json 条目全部对齐（`status.md`、`ROADMAP.md`、`LANGUAGE.md`、`derive-design.md`、`freeze-decisions.md`、`STATUS.md`），并给 `THESIS_DEBUG_INFO` 补了文档；`fixtures/err-derive-json.ths` 改为 `FloatArray` 拒例，快照已重刷 |

**2026-11-28 收口后（本工作树实测）**：`golden_tests` 111 条快照一致、诊断码 105/105；
`unit_tests` 142 条通过；`stdlib_docs_tests` 155 条内建 example 通过（159 个名字、130 条正文、
29 个排除）；`docs_block_tests` 104 个代码块通过；`docs_codes_tests` 24 个文件 148 处引用通过；
`thesis test ../examples` **1880 条全过**（新增 2 条 Json 派生示例）。`derive Json` 的拒例
改为 `FloatArray` 字段，`T0478` 覆盖未丢；`json_decode` 进了标准库参考与 `status.md`。

**2026-11-29 已落地（提交 `005ef2c`、`cc45aa4`、`3ddc7b3`）**：

| P0 项 | 现状 |
|---|---|
| CI 三平台 | **`cc45aa4` 三平台全绿**（macos-15 / ubuntu-24.04 / windows-2025，73/73 用例，macOS 上 `scheduler_runtime`、`scheduler_stress`、`scheduler_scale`、`release_latency` 均通过）。`net_http` 在 WSL 上曾 15/15 挂起，根因与修法见下 |
| `-g` / `--debug` | 已落地，与 `THESIS_DEBUG_INFO=1` 等价（`cli.cpp`），`thesis emit -g` 实测 19 处 `!dbg` |
| macOS M:N | 手写纤程切换（`runtime/fiber_switch.S`，x86-64 SysV + AArch64），删掉 `__APPLE__` 线程后端降级与 3 处测试跳过 |
| 文档门 | 新增 CTest `stdlib_docs_generated`：生成页与实现逐字节比对，人为改一行即失败 |

**P0-4 已完成**：lldb 实测断点停在 `.ths` 行、`frame variable` 读出值（见 `cpp/docs/debug-info.md`）；Windows 侧用 `llvm-pdbutil` 核对了行表与 `S_LOCAL`。

**`net_http` 偶发挂起：已定位并修好(2026-11-29)**。症状是子进程卡在 `accept`、测试卡在
`recv`，ctest 只报 `Timeout`。原因不在 poller：`probeLoopbackPort()` 先绑一个端口探出号码、
**立刻关掉**，再让子进程去绑同一个号；这中间有段谁都没监听的窗口，测试在这段窗口里
`connect` 可能成功（内核先接了），但那条连接**进不了子进程之后才建立的 accept 队列**，
于是双方互等。`THESIS_IO=block` 与 `poll` 都能复现（15/15），所以与 I/O 后端无关。

修法在测试侧：每次尝试带 3 秒上界（`exchangeWithin`），失败就换一条新连接重试，最多 60 次。
子进程一旦真的 `listen`，下一次 `connect` 必然进队列。修后 15/15 → 0/15。

**没有变化的**：§3 的表达力缺口（泛型 `impl`、trait 对象、元组、方法、命名实参、
`match` 条件支、模块向上路径、`namespace`、const 泛型、位运算/定宽整数、浮点数学）
一条都没动；§4–§8 的库、工具链、平台、运行时、生态缺口也一条都没动。
所以 11-24 的结论仍然成立：**语言已经能写程序，还不能写库，也还不能被外人用。**

---

## 0. 这次盘点推翻了两类说法

**第一类：ROADMAP 记的「没做」已经过时（代码跑在文档前面）。**

| ROADMAP 说 | 实际（2026-11-24 实测） |
|---|---|
| 4.5「正则未实现」 | `regex_match` / `regex_find` / `regex_replace` 已在 `imports.cpp:99`，自研 Thompson + Pike VM，`examples/regex.ths` |
| 6.1「通道未做」 | `channel` / `send` / `recv` / `close` 已在 `imports.cpp:133`，`examples/channels.ths` 62 行 |
| 6.2「TLS 服务端未实现」 | `http_serve_tls` / `http_serve_tls_with_fs` 已在 `imports.cpp:128` |
| 6.3「epoll/kqueue 未实现」 | 提交 `e70c2b1` 起有跨平台 TLS 服务引擎；Windows IOCP 之外的部分仍未验 |
| 2.8「安装未做」 | `cli-release.yml` 已产出四个平台单文件（windows-x64 / linux-x64 / linux-arm64 / macos-arm64），带 sha256 与冒烟测试 |
| 4.5「HTTP 客户端未做」 | `http_get` / `http_post` 可用（HTTP/1.1，响应上限 8 MiB） |

**第二类：文档里写着「可用」，实际不成立或者反过来。** 这不是笔误，是**卖点的漏洞**——这门语言的全部信任建立在「读 intent 和 example 就够」上，文档说错一次，读者就得回去读实现。

| 位置 | 写的 | 实测 |
|---|---|---|
| `cpp/docs/stdlib2.md` 表格 | 「正则：**未实现**（本机没有正则库）」 | 已实现且有 3 个内建、示例、文档页 |
| `cpp/docs/stdlib2.md` 表格 | 「TLS 只有 Windows 有」 | 提交 `10b0722` 之后有跨平台 TLS 服务引擎 |
| `LANGUAGE.md` §9 第 6 条 | 标准库有「栈、队列、双端队列、链表、有序搜索树、有向图」 | 1.8 已全部删除，只剩 `List`/`Map`/`Set` |
| `LANGUAGE.md` §9 第 7 条 | 「`for` 只能数整数区间，不能直接遍历列表」 | `for item in items` 从 2.x 起可用，官方示例在用 |
| `ROADMAP.md` §1.1 | 「`build` 仍写死本机路径」「输出目录 `cpp/build/`」 | 2.7 已改为发现式，产物在 `cpp/build/bin/` |
| `.github/workflows/automation.yml` | 「三平台」 | **ubuntu / macos 两格的 LLVM 资产 404**，见 §7 |

---

## 1. 结论

**语言本身已经跨过了「写不出」这道线。** 命令行工具、HTTP/1.1 服务（含 TLS）、并发管道、正则、压缩、加密、FFI、包依赖、增量编译、可复现构建——这些今天都能跑，1878 条 example 全过（`cd cpp && thesis test ../examples`）。

**它离「通用」差的是三件互相独立的事，按难度从低到高：**

1. **可信（可验证）**：跨平台 CI 实际是红的（§7），文档与实现脱节到会误导（§0），Linux 全量测试未绿。这一层一周的工作量，但不修完，后面所有「跨平台」「生产可用」都是断言。
2. **可写库（表达力）**：没有泛型 `impl`、没有 trait 对象、没有元组、没有向上的模块路径、`derive Json` 被拒。结果是**标准库之外的一切都要复制粘贴**——仓库自己就是证据：JSON 解析器 678 行、CSV 1482 行，都放在 `examples/` 当示例，而不是能 import 的库。
3. **可被用（生态与治理）**：0 个外部包、0 个外部用户、注册表是「保留未实现」（`T0468`）、没有自举、没有治理结构、没有第二个能合代码的人。这一层不是写代码能解决的，ROADMAP §1.3 自己说得很清楚。

**所以：继续加语言特性是当前最不该做的事。** ROADMAP §0 那条规矩（进度只看阶段出口）现在还成立，只是出口从「能力」变成了「证据」和「用户」。

---

## 2. 五条判据的计分

ROADMAP §1.2 定的五条，逐条对照。分数是判断，不是测量。

| # | 判据 | 分数 | 现状证据 |
|---|---|---:|---|
| 1 | 广度：三个领域各有一个**作者之外**的生产项目 | **0/5** | 仓库里 3 个 ≥300 行工具（`lines.ths` 355、`json_tool.ths` 451、`csv_tool.ths` 516）全部作者自己写，只在 Windows 跑过 |
| 2 | 自足：编译器 / 包管理 / 注册表服务端 / LSP 至少两样用 thesis 写 | **0/5** | 四样都是 C++。`tools/build.ths` 是唯一用 thesis 写的工具链脚本 |
| 3 | 生态：20 项日常清单每项都有在维护的包 | **1/5** | 见 §5。语言自带 HTTP/正则/压缩/加密，但**包**是 0 |
| 4 | 稳定：1.0 后两年不改一行 | **2/5** | `compatibility.md` 58 条承诺、47 份回归语料、可复现构建已就位；但还没打 1.0 标签，条文未生效 |
| 5 | 不依赖作者 | **0/5** | 一个人 + AI；无治理、无资金、无第二维护者 |

**这套计分说明一件事**：技术项的分数（判据 3 的一半、判据 4）是能靠写代码提上去的；判据 1、2、5 不能。ROADMAP §1.3 也承认「阶段 4 起每个阶段都以多了几个人为前提」。

---

## 3. 表达力：30 个探针

全部是 `.scratch/gap-probe/*.ths`，用 `thesis check --error-format=short` 跑。**✅ = 能写；❌ = 写不出来，附诊断；⚠ = 能写但有坑。**

### 3.1 类型与抽象（写库的前提）

| 项 | 结果 | 诊断 / 说明 |
|---|---|---|
| 枚举、带字段变体、记录、递归类型 | ✅ | 1.5/1.6 落地 |
| 泛型函数、泛型枚举 | ✅ | `fn f<T>(x: T)`、`Pair<A, B>` |
| 泛型 `impl`（`impl<T> Trait for List<T>`） | ❌ | 「impl 不支持泛型或兜底写法」——**库无法对任意 T 实现 trait** |
| trait 对象 / 动态分发（`dyn Trait`） | ❌ | 「不支持动态 trait 对象」——无插件、无异构集合、无运行期策略选择 |
| 关联类型、默认方法体 | ❌ | 4.3 裁决不做 |
| 元组 `(Int, Int)` | ❌ | 解析器在 `(` 处报「这里应该是 IDENT」——多返回值必须造一个具名枚举 |
| 命名实参 `f(a: 1)` | ❌ | 语法错；超长参数表只能靠位置 |
| 方法语法 `x.f()` | ❌ | `T0412`「只能直接调用函数名」。全部自由函数，没有 `impl Type` 固有方法 |
| `match` 条件支 | ❌ | 读到 `when` 就报错；组合条件要退回 `when`/`otherwise` 嵌套 |
| 闭包（值、捕获、返回、进列表、进枚举字段） | ✅ | 5 个探针全过：`List<Fn<Int> -> Int>`、`enum Holder { Make(f: Fn…) }`、返回闭包都行 |
| **闭包参与 example** | ❌ | `T0411`「这个类型不能作结构比较：example result -> Fn (闭包)」——**返回闭包的函数写不出合法 example**，见 §3.3 |
| 递归闭包 / 闭包捕获函数名 | ❌ | `LANGUAGE.md` §9 第 8 条，未定 |
| 顶层 `namespace` | ❌ | 「文件里只能有 import、fn、enum 或 const」 |
| 向上导入 `import ../lib/x` | ❌ | `T0202`。**后果**：`tools/` 看不见 `examples/`，所以 `json_tool.ths` 只能放在 `examples/` 里 |
| 常量泛型 `fn f<N: Int>()` | ❌ | 「不认识的类型 Int」 |
| `derive Json` | ❌ | `T0478`「derive Json 还没有实现」 |

### 3.2 数值与位运算

| 项 | 结果 | 说明 |
|---|---|---|
| `Int`（i64）、`Float`（f64）、`Decimal`（i128 定点 scale=4）、`BigInt`、`FloatArray` | ✅ | 没有隐式转换 |
| 定宽整数 `U8` / `I32` / `U64` | ❌ | 「不认识的类型 U8」。FFI 只能靠 `Int` 白名单 |
| 位运算 `& | ^ << >>` | ❌ | `&` 是**词法层的「看不懂的字符」**——连解析都到不了 |
| 浮点数学 `sqrt/pow/round/floor…` | ❌ | `float_sqrt` 未定义；`Decimal` 只有 `decimal_round` |
| 随机数 | ⚠ | 只有 `crypto_random_bytes`，且要 `Foreign` 能力；没有 `random_int(n)` |
| 溢出 | ⚠ | 静默回绕（§9 第 6 条，决定保持） |

**这一栏的实际影响**：写哈希、编解码、位图、协议解析时，位运算是刚需。今天的绕法是调 C（`extern fn`）或调 `crypto_*`/`gzip_*` 内建——这是 4.1 白名单撑不住复杂 C API 的同一个问题。

### 3.3 招牌卖点上的洞

「例子就是规格」这条承诺有两个已知缺口：

1. **返回闭包的函数写不出 example**（`T0411`）。`fn make(n: Int) -> Fn<Int> -> Int` 能编译，但它唯一的 `example` 行会失败，因为闭包不可比较。今天的写法是先抽一个可比较的包装函数——**等于绕开了卖点**。
2. **`example` 缺失只是警告，不是错误**（`checker.cpp:134`）。`fn f(a: Int) -> Int` 不给 example 只报
   `warning: fn f 没有 example —— 例子就是这个函数的规格`，文件照样 `ok`；**没有 `--strict` 可以把它升成错误**。
   这是有意的宽松（样板函数不必写例子），但它让「每个函数都有规格」这句话在工具层面不可检查。

### 3.4 控制流与错误

| 项 | 结果 | 说明 |
|---|---|---|
| `when`/`otherwise` 表、`match` 穷尽检查 | ✅ | `T0431` 漏支 |
| `while`、`for i in 0..n`、`for item in items`、`for k, v in m`、`break`/`continue` | ✅ | 循环是语句，不能当值 |
| `for` 可迭代表达式（迭代器组合子） | ❌ | 1.9 有意删除；`map`/`filter`/`fold` 不提供 |
| `if` / `return` / `switch` / `null` / `try` | ❌ | 词法层给替代写法（`T0205`），这是「一种写法」原则 |
| `?` 运算符 | ❌ | 3.x 删除；连续失败要 `match` 嵌套 |
| 异常 / `catch` / `defer` | ❌ | 非目标。**陷阱是进程级**：`spawn` 出来的任务里除零，整个进程退出（实测 `thesis: 除以零`，exit 70） |
| 深递归 | ⚠ | 100 000 层触发「thesis: 栈溢出」陷阱（带 64 帧调用栈，exit 70）。**不是段错误**，但解析器类代码必须自己写显式栈 |
| 全局可变状态 / 静态变量 | ❌ | 顶层只有 `const`；`let` 在顶层是语法错 |
| 锁 / 原子 / 引用 / 指针 | ❌ | 永久非目标（§9 第 15 条）；共享只能走「一个任务持有 + 通道」 |

### 3.5 元编程

| 项 | 结果 |
|---|---|
| 宏、模板、代码生成 | ❌ 非目标 |
| 派生（固定几样） | ⚠ 只有 `Eq`、`Show`；`Json` 拒绝（`T0478`） |
| 反射 | ❌ |

---

## 4. 标准库：约 160 个内建名，但没有「日常 20 项」

`imports.cpp` + `numeric_builtins.h` + `service_builtins.h` 三个表合计 **161 个名字**，减去 21 个构造器（`Ok`/`Err`/`Some`/`None`/`none` + 16 个 `fake_*`），真正可调用的**约 140 个内建函数**。对照 ROADMAP §1.2 第 3 条那张 20 项清单：

| 日常清单项 | 状态 | 说明 |
|---|---|---|
| HTTP 客户端 | ✅ | HTTP/1.1 + `https`；一次一连接、无 keep-alive/重定向/gzip、响应上限 8 MiB |
| HTTP 服务端 | ✅ | 编译后的 handler + 假网络；TLS 服务端有；HTTP/2 无 |
| JSON | ⚠ | **不是标准库**，是 678 行示例（`examples/json.ths`），要 user 自己 vendor 或复制 |
| 数据库驱动 | ❌ | 无。FFI 白名单装不下句柄，见 §6 |
| 时间 | ⚠ | `now_seconds` / `now_millis` / `sleep_seconds` / `format_time`；**无解析、无时区、无时长类型** |
| 日志 | ⚠ | `examples/log.ths` 79 行示例，不是库 |
| 命令行解析 | ❌ | 无。`tools/lines.ths` 手写参数解析，每个工具重来一遍 |
| 压缩 | ✅ | `gzip_*` / `zstd_*`，带输出预算 |
| 加密 | ✅ | `crypto_sha256` / `crypto_seal` / `crypto_open` / `crypto_password_hash` / `crypto_random_bytes` |
| 正则 | ✅ | 自研线性时间引擎，三个内建 |
| 模板 | ❌ | 非目标（无宏） |
| 序列化（derive） | ❌ | `T0478` |
| XML / YAML / TOML | ❌ | TOML 只存在于编译器内部 |
| 文本/Unicode | ⚠ | 按码点切片、`text_upper/lower`（ASCII 语义）；无规范化、无分词、无格式化 |
| 数学 | ❌ | 无三角函数/开方/幂/取整 |
| 随机 | ⚠ | 只有 crypto 级 |
| 文件系统 | ✅ | 流式句柄、原子写、stat/mkdir/rename/remove |
| 进程 | ⚠ | `run_process` 走 shell（无 `execve`）；无信号、无 argv 数组 |
| 网络 | ⚠ | 阻塞 IPv4 TCP；**无 UDP、无 IPv6、无 DNS 内建**；WebSocket 无 |
| 并发 | ✅ | `spawn`/`join`/`join_until`/`Channel<T>`/`close` |

**判断**：作为「语言自带」的库，覆盖面已经超过预期（正则/压缩/加密/HTTP 服务端都比同级项目早）。真正缺的是两类：**（a）随便写个工具就要用的**——CLI 解析、JSON、日期、数学；**（b）接外部世界的**——数据库、XML/YAML。

---

## 5. 工具链

| 项 | 状态 | 证据 |
|---|---|---|
| `check` / `test` / `run`(JIT) / `build` / `emit` / `format` | ✅ | `thesis --help` |
| 诊断码 | ✅ | **105 条**，三种渲染（human / short / json），`explain` |
| LSP | ✅ | 独立 `thesis-lsp`，诊断/悬停/跳转/格式化 |
| 格式化器 | ⚠ | 单文件到 stdout / `--check`；没有 `--write` 批量，靠脚本 |
| 包管理 | ⚠ | `thesis.toml` + `thesis.lock`，path / git+rev+hash 三形态；**有** `add`/`fetch`/`api-diff`/`docs`/`audit`；**无** 注册表（`T0468` 保留）、**无** 版本求解、**无** 统一发布 |
| 项目脚手架 | ❌ | 没有 `thesis new` / `init`，新项目要手写 `thesis.toml` |
| 增量编译 | ✅ | 按包缓存（6.8），`--stats` |
| 可复现构建 | ✅ | 同源三目录同哈希；`/Brepro`；缓存关闭后逐字节相同 |
| 调试器 | ❌ | **源码里 0 处 `DIBuilder` / `!dbg`**——没有行号、没有断点、没有变量查看。只有运行时帧表（陷阱/`Err` 时给 64 帧调用栈） |
| 性能剖析 | ❌ | 无。基准是外部 Python 脚本（`tools/bench/stdlib`） |
| 覆盖率 | ❌ | 无 |
| 文档生成 | ✅ | `thesis docs` 由 `intent` + `example` 生成 |
| 一致性测试集 | ⚠ | 47 份回归语料（`specs/regression-corpus`），只保证「还编译」，不判行为 |

---

## 6. 平台与部署

| 项 | 状态 | 证据 |
|---|---|---|
| Windows | ✅ | 全量 ctest 84/84（本轮实跑）；唯一在本地验过的平台 |
| Linux | ⚠ | 构建可用（本轮修了 4 处可移植性：zlib 占位 target、LLVM 组件、双参 `assert`、命名空间内限定定义）；**全量 ctest 未绿**：`typed_example_tests` 链接缺 `thesis_type_info` |
| macOS | ⚠ | `cli-release.yml` 有 macos-arm64 目标、`automation.yml` 有 macos-15 格；但 `automation.yml` 用的 LLVM 资产 **404** |
| 三平台 CI | ❌ | `automation.yml` 的 `clang+llvm-23.1.5-x86_64-linux-gnu-ubuntu-24.04.tar.xz` 与 `clang+llvm-23.1.5-arm64-apple-darwin.tar.xz` 都返回 **404**（`cli-release.yml` 用的新名 `LLVM-23.1.5-Linux-X64.tar.xz` 才是 200）。**这两个 job 必然挂在第一步** |
| 安装 | ⚠ | release 已产出四个平台**单文件**（145 MB 左右，静态链 LLVM），能 `check`/`run`；但 `thesis build` **仍要外部 `clang`**（`toolchain.cpp:167`，找不到时给安装指引） |
| WebAssembly | ❌ | 源码 0 处 `wasm` |
| 交叉编译 | ❌ | 没有 `--target`；四个平台是四个 runner 各自原生编 |
| 被别的语言嵌入（C ABI 导出） | ❌ | 无 8.2 的落地 |

**这是「可信」那一层最硬的证据**：仓库最显眼的「三平台」承诺，其中两格的下载地址是 404。

---

## 7. 运行时与可靠性

| 项 | 状态 | 说明 |
|---|---|---|
| 内存模型 | ✅ | 引用计数 + 值语义 + 写时复制；三态计数（本地/共享/永久）；无 GC 停顿 |
| 泄漏 | ⚠ | 语言层别名环已排除；自环图仍泄漏；JIT 单模块边界 |
| 陷阱 | ✅/⚠ | 带原因 + 位置 + 调用栈，exit 70；**但终止整个进程**——一个 HTTP handler 的除零会带走整个服务 |
| 长命进程 | ⚠ | 6.3 有 10 万连接、p99 4.98 ms 的数据；但「连续运行 90 天内存走平」没有验证（阶段 6 出口） |
| 大输入 | ❌ | 5.28 MB JSON 16.9 s（Python 0.119 s）；1 GB CSV 127 s（Python 46.6 s，2.72×），**峰值 RSS 2054 MB vs 13 MB**（整文件进内存） |
| 启动 | ⚠ | 本机实测 `thesis run` 178–218 ms / `python -c` 125–155 ms（都含进程启动开销，只能说明同量级）。文档里 75–88 ms 是在更空闲的机器上测的 |
| 微基准 | ⚠ | stdlib 全套 39/75 项优于三语言中位数（records 优化后）；`map_set` 曾比 Python 慢 2.76× |

---

## 8. 生态与治理

| 项 | 现状 |
|---|---|
| 外部包 | **0**。仓库里没有一个真实 git 依赖的 `thesis.lock`；7.2 的脚本依赖测试用本地 `git init` 临时仓库 |
| 注册表 | **无**。`registry` 形态保留并报 `T0468`；服务端（阶段 6 出口）未开始 |
| 外部用户 | **0**。三个 300 行工具、五个库都是作者写的，只在 Windows 跑过 |
| 自举 | **无**。编译器 1.27 万行 C++ |
| 治理 | 无。提案流程（5.2）有了模板与状态机，但没有第二个人 |
| 资金/归属 | 个人项目 |
| 许可证 | MIT ✅ |
| 文档站 | `web/` 静态站三页；`thesis-website/` 另有站点，两份并存 |

---

## 9. 三个战场的「最后一公里」

| 战场 | 已经能做的 | 差的最后一公里 |
|---|---|---|
| **命令行/自动化**（阶段 2） | 文件流式 I/O、正则、子进程、`tools/build.ths` 真跑通、启动同量级 | CLI 解析库、JSON 进标准库、`thesis new`、`build` 不依赖外部 clang、stdin 过滤、跨平台验证 |
| **网络服务**（阶段 6） | HTTP/1.1 + TLS 服务端、handler 是普通值、连接池、限流式读、10 万连接数据、通道 | **per-request 失败隔离**（现在陷阱杀进程）、HTTP/2、非 Windows 的 I/O 多路复用验证、注册表服务端、90 天实跑、数据库驱动、可观测性对接 |
| **脚本/数据**（阶段 7） | 秒开 JIT、`#!dep` 单文件、`thesis workbench` 43 ms 增量、Decimal/BigInt/CSV、1 GB 数据 | JSON/CSV 流式（现在整文件进内存）、Parquet/Arrow（被 4.1 白名单挡住）、启动再压一半、REPL 之外的学习曲线 |

---

## 10. 优先级

判定标准：**修完这一项，还有多少项跟着不再卡**。规模是相对估计，不是排期。

### P0 —— 不修，其它所有说法都是断言（周级）

| # | 事项 | 为什么排这 | 落点 |
|---|---|---|---|
| 1 | ~~**CI 真绿**~~ **已完成(2026-11-29)**：`cc45aa4` 三平台 73/73；Linux 全量 ctest 只剩 `net_http` 在 WSL 上偶发挂起 | 「三平台」是 §1.2 判据和 2.7 的出口 | `.github/workflows/`、`cpp/tests/` |
| 2 | **文档与实现对齐**：`stdlib2.md` 正则/TLS、`ROADMAP` 4.5/6.1/6.2/2.8、`LANGUAGE.md` §9 的 4 条陈旧项；把「已实现/未实现」变成 CI 门（`docs_blocks` 已能跑代码块） | 卖点是「读文档就够」，文档错一次就废 | `cpp/docs/`、`ROADMAP.md`、`LANGUAGE.md` |
| 3 | **`derive Json` + JSON 进标准库**：678 行示例升级成内建派生与库 | 日常清单第一项；每个项目都在 vendor | `parser/derive/emit` |
| 4 | ~~**调试信息**~~ **已完成(2026-11-29)**：行号 `DILocation` + 本地 `DILocalVariable`/`dbg.declare` | lldb 实测断点停在 `.ths` 行、`frame variable` 读出值；Windows PDB 有行表与 `S_LOCAL`。只剩 VS 侧未验 | 4.6 |

**P0 只剩 1 项**:Visual Studio 侧断点未验(PDB 内容已用 `llvm-pdbutil` 核对,
lldb 侧已实测停住并读出变量)。`net_http` 的偶发挂起已定位并修好。

### P1 —— 决定「能不能写库、能不能被用」（月级）

| # | 事项 | 理由 |
|---|---|---|
| 5 | 泛型 `impl`、trait 对象、元组 | 库抽象三件套；缺了就只剩复制粘贴。**2026-11-29：泛型 `impl` 完成**（`impl<T> Trait for List<T>`，含约束；具体 impl 优先；重叠报错；`T0493` 禁止在泛型 impl 里写 example）。**2026-11-30：元组完成**（字面量、`(A, B)` 类型、`let (a, b)` 解构、逐字段相等与打印；不能作 Map 键）。trait 对象仍未做 |
| 6 | 模块系统：`../` 导入、`namespace` | 包布局刚需（`tools/` 看不见 `examples/` 就是活例） |
| 7 | **服务可靠性**：per-request 陷阱隔离，或明确写成「进程级快速失败 + 外部 supervisor」的部署契约 | 长命服务的底线 |
| 8 | 包注册表 + 版本求解 | 生态 0→1 的唯一通道 |
| 9 | 标准库日常补齐：CLI 解析、日期解析/时区、数学函数、位运算与定宽整数、base64/hex、随机 | 让「随便写个工具」不需要 vendor。**2026-11-30：数学函数完成**（11 个 `float_*`，见 `examples/math.ths`）、**位运算完成**（6 个 `int_*`，无运算符，见 `examples/bitops.ths`）、**日期/随机/编解码/命令行解析以库的形式补齐**（`examples/lib/`）。**2026-12-01：定宽类型完成**（`I8`/`U8`/`I32`/`U32`/`I64`/`U64`/`F32`，显式转换 + 宽度内回绕 + 符号正确的比较，见 `examples/sized.ths`）。**2026-12-02：时区完成**（`format_time` 增加可选第四参 `offset_seconds`，秒级偏移、东正西负，`0` 保持原语义；不认 IANA 名字，理由见 `cpp/docs/stdlib2.md` §3）。**2026-12-02：流式 CSV 完成**（`csv_stream_reader`，逐行、内存 O(单行)，与 `csv_parse` 共用扫描器）。**2026-12-03：数据库驱动落地**（内存表引擎 + `ForeignHandle` 游标），顺带修掉 `extern fn -> Text` 的返回值转换与「`pub` 会改写 `extern fn` 名字」两个缺陷。**2026-12-03：流式 JSON 完成**（JSONL，逐行、内存 O(单行)，解析复用 `json_parse`）。P1 #9 全部落地 |
| 10 | 大输入路径：流式 JSON/CSV、启动时间 | 数据战场的验收数字 |

### P2 —— 广度和可持续（季级）

wasm 目标、C ABI 导出、交叉编译、自举、治理结构、一致性测试集、HTTP/2 与 UDP。

---

## 11. 有意不补的（不是缺口）

写在这里，免得下一轮盘点又把它们当缺口：

- **异常、`?`、宏、继承、方法链、隐式转换、多种正确写法** —— 六条原则的直接代价。
- **GC、所有权/生命周期、引用、指针、锁、原子** —— 内存模型的地基。
- **内核、驱动、无运行时嵌入式** —— 永久不进入。
- **与 Python 互通** —— 3.x 裁决不做。
- **`if`/`return`/`switch`/`null`/`try`** —— 词法层拒绝并给替代写法。
- **迭代器组合子** —— 1.9 删除，「推进状态用循环」。
- **异步函数颜色** —— 4.4 硬约束：不分成两种函数。

它们的代价已经在 §3 逐条写明（例如：没有 `?` → 连续失败要 `match` 嵌套；没有锁 → 可变状态只能单所有者 + 通道）。

---

## 12. 建议的下一步（三选一，按性价比）

1. **先修可信**（P0-1/2）：一周内让「三平台绿 + 文档可信」，然后把阶段 2 的三个工具拿到 Linux 上跑一遍。这是唯一能把判据 4 从 2/5 抬上去的动作。
2. **先补库抽象**（P1-5/6/3）：把 `derive Json`、泛型 `impl`、元组、模块路径一次做完，然后**用 thesis 自己重写 `thesis docs` 或 `thesis audit`**——这是判据 2「自足」的第一次真实检验。
3. **先找用户**（判据 1）：把三个工具做成别人能 `thesis run` 的一行命令，配 release 二进制，投到「用 Python/shell 写小工具」的人群里。技术债不会因此变少，但会知道该还哪一笔。

---

## 附：复现

```bash
cd cpp
./build/bin/thesis.exe check --error-format=short ../.scratch/gap-probe/p01_tuple.ths   # 元组
./build/bin/thesis.exe check --error-format=short ../.scratch/gap-probe/p06_genericimpl.ths
./build/bin/thesis.exe check --error-format=short ../.scratch/gap-probe/p26_retclosure.ths
./build/bin/thesis.exe run   ../.scratch/gap-probe/p28_trap_task.ths                    # 任务内陷阱 → 整进程退出
./build/bin/thesis.exe run   ../.scratch/gap-probe/p27_deeprun.ths                      # 10 万层 → 栈溢出陷阱
./build/bin/thesis.exe test ../examples                                                 # 1878 条全过
./build/bin/thesis.exe codes | wc -l                                                     # 105 条诊断码
```

CI 资产：

```bash
curl -sIL -o /dev/null -w '%{http_code}\n' \
  https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.5/clang+llvm-23.1.5-x86_64-linux-gnu-ubuntu-24.04.tar.xz
# 404 —— automation.yml 第一格
curl -sIL -o /dev/null -w '%{http_code}\n' \
  https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.5/LLVM-23.1.5-Linux-X64.tar.xz
# 200 —— cli-release.yml 用的名字
```
