# 1.0 冻结记录：ROADMAP §10 的十二条

> 状态：**已定稿（2026-11-20，工作包 5.1 ③）**。
>
> 本文件是 **1.0 的冻结记录**：ROADMAP.md §10「现在不定、以后改不动的事」那十二条，
> 每条一个写下来的决定。**之后修改本文件本身要走提案流程**——模板与规则由工作包
> 5.2 落地，落在 `specs/proposal-process.md`（该文件目前还不存在，所以本节只写
> 「提案流程」这个名字，不预先创建它）。
>
> 每条回答四件事：
>
> - **决定**：冻结成什么；
> - **理由**：指向已经存在的设计稿 / 规格，不在这里重新论证；
> - **现状**：`已定 + 已实现` / `已定 + 实现待做` / `已定 + 部分实现`；
> - **什么会重开它**：不是「以后可能改」这种空话，而是一个**可触发**的条件。
>   触发之后按提案流程走，并用 [compatibility.md](compatibility.md) 给出兼容 / 破坏判定。

---

## 一览

| # | 问题 | 决定落点 | 现状 |
|---:|---|---|---|
| 1 | 文本的表示 | `Text` 带长度 UTF-8 + `Bytes`，转换返回 `Result` | 已定 + 已实现（2.3 / 2.4） |
| 2 | 数的种类 | 只有 `Int` / `Float` 两种基础数；`Decimal` / `BigInt` / `FloatArray` 是内建具名类型；无隐式转换 | 已定 + 已实现（1.7 / 7.4） |
| 3 | 没有宏，派生怎么办 | 编译器内建**固定几样**派生，不开放自定义 | 已定 + 实现待做（6.4） |
| 4 | 包怎么命名 | 带来源的全名，不做全局短名 | 已定 + 已实现（4.2） |
| 5 | 能力的粒度 | 少而粗的七种：`Console` / `Fs` / `Env` / `Clock` / `Net` / `Process` / `Foreign` | 已定 + 部分实现（`Net` 未实现） |
| 6 | 语言怎么演进 | `thesis.toml` 从 4.2 起带 `edition`，当前唯一取值 `"2027"` | 已定 + 已实现（4.2） |
| 7 | 关键字 | 27 真关键字 + 14 外来写法 + 5 为将来保留；内建名不是关键字 | 已定 + 已实现（5.1 ②） |
| 8 | example 的形态 | 只有「调用 ⇒ 期望值」；数据准备用顶层 `const` + 假能力；不做表格、不做 `forall` | 已定 + 语法已实现，文档补条待 5.4 |
| 9 | 错误的上下文 | 原因用变体字段携带；调用栈只在运行时输出，不进类型 | 已定 + **实现待做**（4.6） |
| 10 | 编译单元 | 以包为单元；接口 = 签名 + `intent` + `example`；接口格式按 4.2 | 已定 + 增量编译待 6.8 |
| 11 | 并发模型 | 结构化并发；函数不分两种颜色；内存按 §2.3 的三态计数 | 已定（4.4 设计稿）+ 实现待 6.1 |
| 12 | 泛型约束的范围 | 静态 trait 分发；不做关联类型 / 泛型 impl；派生是编译器内建 | 已定 + 已实现（4.3） |

---

## 1. 文本的表示

**决定**：`Text` 是**带长度的 UTF-8**，可以含 NUL；`Bytes` 是独立的类型，装任意字节；
两者之间只有显式转换 `text_bytes` / `text_from_bytes`，后者对非法 UTF-8 返回 `Result`。
`Text` 的尾部仍然补一个 NUL（给调试器和 `%s` 打印用），但**读**一律按长度，不按
`strcmp` / `strlen`。

**理由**：[specs/io-design.md](io-design.md) §1（`Bytes` 最小切片）与 §2（裁定二：`Text`
必须能含 NUL）。2.3 的实测发现读路径还在走 NUL 结尾，2.4 把它统一到长度上；
[compatibility.md](compatibility.md) §7 把它记为「修正」（旧行为是 bug，且当时没有文档
规定它，所以按 S2 不算破坏）。运行期表示见 `specs/runtime-abi-1.4.md` 的固定 heap ID。

**现状**：**已定 + 已实现**（2.3 / 2.4）。`text_from_bytes` 的非法 UTF-8 路径有 example
与运行时单测；`Text` 可含 NUL 是 2.3 标准③的硬前置。

**什么会重开它**：需要「不校验的 `Text`」或「可变的文本缓冲区」时——例如一个库被
`text_from_bytes` 的 `Result` 卡住，且无法用 `Bytes` 绕开。重开要回答：非法 UTF-8 的
`Text` 在比较、打印、`Map` 键上各自是什么行为；任何一条与今天不同都是 B2。

---

## 2. 数的种类

**决定**：

- 基础数只有两种：**`Int`**（64 位有符号，溢出**静默回绕**）与 **`Float`**（binary64）。
- 没有隐式提升 / 隐式截断；转换只有显式函数（`int_from_float`、`float_from_int`、
  `text_to_int`…）。
- 定宽整数（`i8` / `u32` / `usize` 之类）**不进语言**，只在调 C 库的边界上出现。
- 精确十进制、任意精度整数、连续 `double` 数组以**内建具名类型**提供：
  `Decimal`（scale 固定 4）、`BigInt`、`FloatArray`（7.4）。

**理由**：ROADMAP §9 第 6 条（`Int` 回绕，加检查溢出的库函数而不是改语义）与第 7 条
（只有显式转换）；[specs/numeric-design.md](numeric-design.md) §1 把 7.4 的动机写成
「算得对不对」，§2.1 / §3.1 / §4.1 分别定了三个类型名，§2.5 再确认「没有隐式转换」。
`compatibility.md` S6 / S9 把这两条升级成承诺。

**现状**：**已定 + 已实现**。`Int` / `Float` 在 1.x；三个新类型在 7.4，验收见
`specs/verifications/PHASE-7.4.md`。

**什么会重开它**：出现一个**无法用库函数**表达的数值需求，例如「必须与 C 的 `size_t`
逐位相同」的 FFI 接口，或「固定 2 位小数的金额」要求独立类型。重开的最小动作是加一个
内建具名类型（§5.3 的兼容路径），**不是**改 `Int` 的宽度或让溢出变成陷阱（那是 S6 的
破坏）。

---

## 3. 没有宏，派生怎么办

**决定**：**不做宏，也不开放自定义派生。** 编译器内建一组**固定**的派生：
相等（结构相等）、打印、JSON 编解码。语法是 `derive Eq, Show` 这样的列表；
`derive` 是关键字（6.4 从保留词升格，`specs/reserved-words.md` §2.2）。派生由编译器实现，
用户不能注册新的派生名，也不能写宏来展开代码。

**理由**：ROADMAP-DETAIL §4.3 的规则行写着「派生是编译器内建的固定几样（相等、打印、
JSON 编解码），不开放自定义」；[LANGUAGE.md](../LANGUAGE.md) §3.5.11 是 6.4 之后的正式条目。
`ROADMAP.md` §10 第 3 条的倾向也是「不解决的话每个库都要手写编解码」——固定集合正好
覆盖这三个高频场景。

**现状**：**已定 + 已实现**（6.4）。`enum T derive Eq, Show, Json` 由编译器校验并合成
`trait Eq` / `Show` / `Json` 的 `impl`；`Eq` 与 `==` 走同一个结构相等 helper，`Show` 与 `example`
报告走同一个渲染器，`Json.encode` 出确定字节，解码走内建
`json_decode::<T>(text) -> Result<T, JsonDecodeError>`（2026-11-28）。只支持非泛型具名枚举；
任意 JSON 值仍由 [examples/json.ths](../examples/json.ths) 的用户级库处理。详见
[derive-design.md](derive-design.md) 与 [verifications/PHASE-6.4.md](verifications/PHASE-6.4.md)。

**什么会重开它**：出现**三个以上**的库各自手写同一种编解码，而它不是相等 / 打印 / JSON
之一；或者内建派生无法表达某个必需语义（例如自定义字段名映射）。重开只允许「往固定
集合里加一项」，不允许开放用户自定义（那会把编译时间变得不可预测，命中原则 03）。

---

## 4. 包怎么命名

**决定**：包名**带来源**，从第一天就是全名（例如 `github.com/kxpw/textkit`）；
**不做全局短名抢注**。本地路径依赖继续接受（`shared = "../shared"`），
导入时用 `as` 给本地别名。包的身份与内容哈希绑定，不跟版本号求解。

**理由**：[specs/package-manager-design.md](package-manager-design.md) §5.1
（全名，不做全局短名）与 §5.2（和现有 `package.cpp` 的兼容）；
ROADMAP-DETAIL §4.2 的规则行把这条写成 4.2 的第一条。`compatibility.md` §5 的 I11
把「模块怎么展开」列为实现细节，但**包名**是接口，不在 I 清单里。

**现状**：**已定 + 已实现**（4.2）。`thesis.toml` 的 `name` 字段、`thesis.lock` 的键、
`thesis docs` 的页面标题都用全名；验收见 `specs/verifications/PHASE-4.2.md`。

**什么会重开它**：出现一个真实的注册表，要求「短名 → 全名」的解析或改名；
或者跨来源的同名包必须在同一个依赖图里共存。重开要回答「短名归谁」和「改名后旧
lock 文件怎么办」，这两个都不是纯实现问题。

---

## 5. 能力的粒度

**决定**：能力**少而粗**，一共七种：`Console`（控制台）、`Fs`（文件与目录）、
`Env`（环境变量）、`Clock`（时间与睡眠）、`Net`（网络）、`Process`（子进程）、
`Foreign`（调 C 库的授权）。不再往下切（没有「只读文件」「只写标准错误」这种细分），
也不合成一个大的 `System`。能力只能从形参来、只能往下传、不能捕获 / 存储 / 返回。

**理由**：ROADMAP §10 第 5 条的倾向（太细签名变长，太粗没有审计价值）；
[specs/capability-design.md](capability-design.md) §1 的六种（2.1）加 4.1 的 `Foreign`，
§2 的三条规则，§3 说明为什么不做效果系统。`compatibility.md` S11 把「没有能力形参
就是纯的」升级成承诺。

**现状**：**已定 + 部分实现**。`Console` / `Fs` / `Env` / `Clock` / `Process` /
`Foreign` 可用；`Net` 只有类型名，写出来是「还没有实现」的带码错误，实现归 6.2
（`specs/STATUS.md` 阶段 6 全未开始）。

**什么会重开它**：6.2 / 6.3 发现粗粒度让某个真实服务无法表达审计边界（例如
「这个依赖能连网但不能监听端口」），或者 5.5 的 `thesis audit` 需要更细的能力清单
才能给出有用的升级提示。重开只允许**加一种粗能力**，不允许把一个已有能力拆细
（拆细会改所有旧签名，命中 L2 / B1）。

---

## 6. 语言怎么演进

**决定**：`thesis.toml` 从 4.2 起带 `edition` 字段，**当前唯一取值 `"2027"`**；
写别的值是硬错误（`T0468`）。缺省（没写）按 `"2027"` 算。加第二个取值要单独设计，
包括「同一个程序能不能混 edition」与「跨 edition 导入的规则」。破坏性变更的判定
不靠 `edition`，靠 [compatibility.md](compatibility.md) 的 B1–B3。

**理由**：[specs/package-manager-design.md](package-manager-design.md) §1.1
（为什么现在就要有）与 §8（多取值迁移是明确不做的）；
ROADMAP §10 第 6 条「从 4.2 起带 `edition`，哪怕当时只有一个取值」。

**现状**：**已定 + 已实现**（4.2）。`parseManifest` 缺省填 `"2027"`，别的值报
`T0468`；锁文件也记 `edition`。

**什么会重开它**：第一次需要「旧代码不改、新代码用新语法」的真实并存——也就是
compatibility.md 的提案流程挡不住的一次破坏。那时要同时定 `edition` 的迁移规则和
「一个包能不能依赖另一个 edition 的包」，并补 `api-diff` 的跨 edition 行为。

---

## 7. 关键字

**决定**：保留字表定稿为 **27 个真关键字 + 14 个为报错保留的外来写法 + 5 个为将来
保留**；`extern` / `library` / `symbol` 是真关键字（4.1）；`Some` / `None` / `Ok` /
`Err` **不是**关键字；内建类型名与能力名**不是**关键字，词法层是普通标识符。
逐词清单、每类的 G8 方向性、新增词的规则都在
[reserved-words.md](reserved-words.md)。**ROADMAP-DETAIL §9 的「24 个」已过时，
以该文件与 `lexer.cpp` 为准。**

**理由**：ROADMAP §10 第 7 条「把将来可能要用的词现在就保留下来」；
ROADMAP-DETAIL §1.10 与 §11 决定 8（为报错保留外来写法）；
[compatibility.md](compatibility.md) G8 的方向性与 G5 的边界都指向这份表。

**现状**：**已定 + 已实现**。`cpp/src/thesis/lexer.cpp` 的三个数组与文档逐词一致，
`ctest -R reserved` 做双向断言；`ctest -R grammar` 抽查保留词被拒。

**什么会重开它**：某个 §4 的保留词要落地成语法（这是设计内的移动，兼容，`extern` 是
先例）；或者需要占用一个**今天合法**的标识符（这是 G8 的破坏，必须走提案流程并说明
为什么不等到下一个 `edition`）。两种都改 `lexer.cpp` + `reserved-words.md` 两处。

---

## 8. example 的形态

**决定**：**保持一种形态**——`example 调用 => 期望值`，左边是对本函数的一次调用，
右边是期望值。三条具体裁定（来自 [specs/benchmark-design.md](benchmark-design.md) §7）：

1. **表格写法：不要**（§7.1）。它不增加表达能力，却让「例子到哪结束」变成缩进问题，
   格式化器 / LSP / 诊断都要多一个状态机。
2. **性质写法（`forall`）：不要**，本阶段也不在 1.0 之前（§7.2）。性质需要量化、生成器、
   收缩、反例最小化，会把 `thesis test` 从「执行 example」变成「随机测」。
3. **需要先准备数据的例子：要**，形态是「**顶层 `const` + 假能力构造器**」，**不**新增
   example 内的 `let`（§7.3）。`example` 必须永远可重放、无副作用；`const` 的初值
   必须是编译期常量，正好把准备数据限制在纯值上。

**理由**：以上三条就是 benchmark-design §7 的原文，§7.4 的一句话总结是
「例子保持一条调用 ⇒ 一个期望值；数据准备靠顶层 `const` + 假能力构造器；表格和
`forall` 都不做」。这也支撑 `compatibility.md` L7「example 是规格」的可判定性。

**现状**：**已定 + 语法已实现，文档补条待做**。编译器只认一种 `example` 形态；顶层
`const`、`fake_console` / `fake_fs` / `fake_fs_file` / `fake_clock` 等假能力构造器
都已可用。benchmark-design §8.1 记的「§7.3 的文档补条」还没落进
`docs/AGENT-ONE-PAGER.md`，归 5.4 文档包；**它不需要改编译器**。

**什么会重开它**：一个真实的规格**无法**用「一条调用 ⇒ 一个期望值 + 顶层 const」写出来，
而且不是排版问题（例如必须观察调用之间的交互顺序）。那时要先回答「example 还能不能
永远可重放」，再决定是否引入新的 example 语句——任何新增形态都按 G5 判兼容，
但会削弱 L7 的可判定性，必须过提案流程。

---

## 9. 错误的上下文

**决定**：

- 错误是**枚举**，没有异常、没有 `?` 运算符（`compatibility.md` S10）。
- 「在哪一层出的错」用**变体的字段**携带原因：`Config.Read(cause: IoError)`，
  外层枚举的变体里装内层错误值；不用错误码 + 全局表，也不用 trait 对象。
- **调用栈不进类型**：它由运行时在**陷阱**（退出码 70）与 `main` 返回 `Err`
  （退出码 1）时打印，格式按 1.12 的「消息 / 位置 / 调用链」三行。
- 取消是一个值：I/O 错误枚举里带 `Cancelled` 变体（4.4 设计稿 §3.2）。

**理由**：ROADMAP §10 第 9 条的倾向原文；`specs/entry-design.md` §1 的
`AppError.Io(cause: IoError)` 是这条约定的第一个真实样本；
`specs/concurrency-syntax-design.md` §3.1 / §3.2 把取消与错误传播写成完整例子；
ROADMAP-DETAIL §4.6 的测试标准要求「陷阱消息带完整调用链（1.12 的第三行）」。

**现状**：**已定 + 实现待做**。约定本身已经在 `entry-design.md` 与
`concurrency-syntax-design.md` 里定下，`compatibility.md` S10 把「传播只有 `match`」
写成承诺；但 **4.6 未做**：陷阱消息目前没有调用链第三行
（`specs/STATUS.md` 阶段 4 的 4.6 一栏：❌，两次派 agent 零产出）。
「每个陷阱和每个到达 `main` 的 `Err` 都有调用链」是 6.5 的验收项，依赖 4.6。

**什么会重开它**：需要**机器可消费**的错误链——例如编辑器要把 `cause` 展开成可跳转的
调用栈，或 CI 要按结构化栈帧匹配。那时要定的是栈帧的 JSON schema（属于 D6 的契约），
而不是把栈放进类型。另一个触发条件是「错误值需要携带源码位置」：目前位置只进诊断文本，
一旦进类型就会改所有错误枚举的签名（L2 / B1）。

---

## 10. 编译单元

**决定**：

- **编译单元是包**，不是文件。包入口由 `resolvePackage` 给出；依赖按拓扑序展开。
- **包的接口 = 签名 + `intent` + `example`**，这三样就是给人看的接口，不另写 IDL。
- 接口的**格式**在 4.2 定死：`signatureOf(FnDecl)` 渲染成一行稳定文本（函数名、形参类型、
  返回类型、能力形参、`pub`），`intent` 与 `example` **不进签名**但参与判定；
  `api-diff` 的输出有固定 JSON 字段与 `schema_version`（`compatibility.md` D6）。
- **模块展开方式不承诺**：当前所有模块展开进一个 LLVM 模块；改成按包编译是兼容的
  （`compatibility.md` I11）。

**理由**：[specs/package-manager-design.md](package-manager-design.md) §6.1
（「公开签名」是什么）、§6.2（为什么 `intent` / `example` 不进签名）、
§6.4（`api-diff` 的输出格式）、§7（包页面就是 `intent` + `example`）；
ROADMAP §10 第 10 条的倾向；`compatibility.md` T1 / T2 说明 `api-diff` 判得到哪一层。

**现状**：**已定 + 部分实现**。接口格式与 `api-diff` 在 4.2 已实现；**按包增量编译
未做**（6.8，`specs/STATUS.md` 阶段 6 未开始），今天仍是「所有模块展开成一个 LLVM
模块」。这是 I11 明确允许的实现细节，不影响接口承诺。

**什么会重开它**：6.8 落地时发现「包接口 = 签名 + intent + example」不足以判定增量
失效（例如宏式派生、跨包内联改变了可见行为）。重开只允许**加**接口成分并保持旧接口
可读；把 `intent` 或 `example` 移出接口、或改 `api-diff` 的 JSON schema，命中 D6 / L6。

---

## 11. 并发模型

**决定**：

- **结构化并发**：`spawn 调用` 是表达式，得到 `Task<T>`；任务在创建它的函数返回前
  一定结束；`join` 取结果。`join` / `join_until` / `channel` / `send` / `recv` /
  `close` 是内建函数，不是关键字；只有 `spawn` 是关键字（保留词，见
  [reserved-words.md](reserved-words.md) §4）。
- **函数不分两种颜色**：没有 `async fn`，没有 `.await`，没有 `Future` / `Promise`，
  没有 `Send` / `Sync`；同一个函数单独调用与 `spawn` 调用是同一个东西。
- **内存一侧按 ROADMAP §2.3**：引用计数分三态（`refs > 0` 线程本地 / `refs < 0` 共享 /
  `refs == 0` 永久），跨任务时才标共享；共享对象永不原地修改（写时复制判据
  `refs == 1`）；对象头与计数编码在 1.4 就统一了。
- **资源是二等值**：文件、连接、通道、任务句柄只能往下传，不能返回或存起来；
  寿命等于创建它的函数。取消是一个值（I/O 错误枚举的 `Cancelled` 变体）。

**理由**：[specs/concurrency-syntax-design.md](concurrency-syntax-design.md) §1
（形状与七个名字）、§2（为什么没有第二种函数，含四样前提）、§3（取消 / 超时 /
错误的三个完整例子）；[specs/concurrency-memory-design.md](concurrency-memory-design.md)
定的三态计数与 §9 的资源规则；ROADMAP §2.3 是内存一侧的摘要，§10 第 11 条的硬约束是
「函数不分两种颜色」。

**现状**：**已定（设计稿）+ 实现待做**。4.4 只交付设计稿；`spawn` 仍是保留词，
实现归 6.1（A 期）与 6.3（B 期），`specs/STATUS.md` 把 6.1 标为「数月的工作」。
内存一侧 1.4 / 1.8 已落地三态编码与「唯一持有者」判定，负数状态当前单线程 fail-fast。

**什么会重开它**：6.1 实现时发现「任务有自己的栈」在目标平台不可行（A 期是一个系统
线程），或 6.3 的 M:N 调度需要把「跨任务」写进类型才能保证安全。任何把函数分成两种
颜色的方案直接违反 ROADMAP §10 第 11 条，**不是重开，是否决**；真正的重开条件是
「不分颜色」与「10 万连接」无法同时成立，那时要重新设计调度器而不是加类型标记。

---

## 12. 泛型约束的范围

**决定**：

- 泛型约束只有**静态 trait**：`fn f<T: Trait>(x: T)`，`impl Trait for 具体类型`；
  调用点在编译期选定实现（无 vtable、无动态派发）。
- **不做**：关联类型、泛型 `impl`（`impl<T> Trait for T`）、兜底 `impl`、trait 继承 /
  超 trait、默认方法体、trait 对象。`derive` 自动生成是 6.4 的编译器内建，不开放
  用户自定义，也不属于 4.3 的 trait 特性。
- 范围只做到「够写集合和派生」；直到有库被它卡住才重审。

**理由**：ROADMAP §10 第 12 条的倾向；ROADMAP-DETAIL §4.3 的规则行；
[LANGUAGE.md](../LANGUAGE.md) §3.5.4 把「明确不做」逐条列出，并写明泛型 `impl`
会立刻要求约束求解（重叠判定），那是另一门语言的中心问题；
`derive` 的固定集合与边界见 §3.5.11。

**现状**：**已定 + 已实现**（4.3）。trait / impl 进 `LANGUAGE.md`，静态分发与
「明确不做」的硬错误由 `ctest -R trait_dispatch` 钉住；`derive` 已由 6.4 落地
（`Eq` / `Show` 可用，`Json` 仅设计）。

**什么会重开它**：一个真实库被「没有关联类型」或「没有泛型 impl」卡住，且无法用
具体类型的 impl 展开（例如集合库要为所有 `T: Eq` 写 `Set<T>` 的相等）。重开的最小
动作是**只加被卡住的那一项**，并给出它与现有 impl 的重叠判定规则；开放宏式派生
不在重开范围内（见第 3 条）。

---

## 附：这份文件与其它文件的关系

| 文件 | 关系 |
|---|---|
| [compatibility.md](compatibility.md) | 十二条里的每一条，一旦改动，用 B1–B3 判是否破坏；G8 / S6 / S9 / S10 / S11 / L6 / L7 / I11 是直接引用 |
| [reserved-words.md](reserved-words.md) | 第 7 条的全量展开；第 11 条的 `spawn`、第 3 / 12 条的 `derive` 都在那张表里 |
| [benchmark-design.md](benchmark-design.md) §7 | 第 8 条的三条裁定原文 |
| [package-manager-design.md](package-manager-design.md) §5 / §6 | 第 4 条与第 10 条 |
| [capability-design.md](capability-design.md) §1–§3 | 第 5 条 |
| [concurrency-syntax-design.md](concurrency-syntax-design.md) / [concurrency-memory-design.md](concurrency-memory-design.md) | 第 11 条 |
| [numeric-design.md](numeric-design.md) | 第 2 条 |
| `specs/proposal-process.md`（5.2 落地，**尚不存在**） | 修改本文件的入口 |

**没做到的**（如实记账）：第 3 条（派生）、第 9 条（错误上下文）、第 10 条的增量编译、
第 11 条的并发实现都还是「实现待做」；第 8 条的文档补条归 5.4。本文件冻结的是
**决定**，不是「已经全部跑起来」。
