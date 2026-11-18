# thesis 路线图 · 细则

> [ROADMAP.md](ROADMAP.md) 说顺序和出口，这份说每个工作包**写出来长什么样**（语法）和**怎么算做完**（测试标准）。
> 编号与 ROADMAP 一致：阶段 N 的第 M 个工作包写作 N.M。
>
> 基线是提交 `ec397c6`（2026-11-11）。**本文件保留的是提出各工作包时的语法与验收设计**；
> 实时状态见 [ROADMAP.md](ROADMAP.md) §1.1 与 [specs/STATUS.md](specs/STATUS.md)。
> 文中的代码块分两种：
>
> - ` ```thesis `：**现行**语法，今天的编译器能通过 `thesis check`，里面的 example 也通过（本文件里的这类代码块提交前都跑过）。
> - ` ```thesis-sketch `：**拟定**的写法或行为：今天要么编不过，要么编得过但 example 不通过（1.2 那一块就是后者）。
>   它是方向，定稿以各自的设计稿为准。
>
> 新诊断只给名字不给编号：编号在实现时取码表里的下一个，定了就不再改。

---

## 0. 怎么读

每个工作包四栏：

| 栏 | 内容 |
|---|---|
| 语法 | 现在怎么写、做完之后怎么写 |
| 规则 | 编译器新增或改变的判断，以及对应的诊断 |
| 测试标准 | 可以跑出来的验收条件；每条要么是一个夹具、一个 example，要么是一个数字 |
| 待定 | 还没定的点。带 ⚠ 的是我在这份文件里**新做的决定**，汇总在 §11，需要你确认 |

---

## 1. 测试标准总则

### 1.1 测试的层

| 层 | 是什么 | 今天（`ec397c6`） | 从哪个工作包起 |
|---|---|---|---|
| L1 单元 | 每个模块的内部契约，`tests/unit.cpp` | 108 条 | — |
| L2 命令行集成 | 跑真正的可执行文件，断言退出码和输出，`tests/cli.cpp` | 有 | — |
| L3 诊断快照 | `fixtures/` 下样本的 `check` 输出逐字节比对，另记诊断码 | 28 条 | — |
| L4 特性回归 | `phase3` 131、`generic` 65、`iterator` 45、`module` 69、`formatter` 9104 项检查、`collections_runtime` | 有 | — |
| L5 规则夹具 | `fixtures/phaseN/`：每条规则的反例，断言诊断码、JSON 形状、`check` 与 `test` 结论一致 | 11 个 | 0.5 |
| L6 示例 | `examples/` 下的 `.ths`，`thesis test` | **50 个文件、1089 条**（2026-11-19，阶段 6 合入后） | — |
| L7 文档代码块 | 文档里每个 ` ```thesis ` 块跑 `thesis check` | 没有 | 1.13 |
| L8 性能预算 | 固定样本的耗时上限，超了就红 | 没有 | 2.9 |
| L9 内存 | 每个测试结束时活对象数回到基线；压力样例 RSS 走平 | `live_baseline`（130 例）+ `release_scale`（11 例）进 CTest（6.3） | 1.4 |
| L10 检查器 | 地址检查（ASan）、未定义行为检查（UBSan）、线程检查（TSan） | 只有运行时的 ASan 目标；**TSan 未做**（MSVC 无） | 1.4、6.1 |
| L11 模糊测试 | 任意字节喂给词法、语法、格式化器，不许崩溃 | 没有 | 1.11 |
| L12 平台矩阵 | 同一套测试在三个平台上跑 | Windows 本机 + `windows.yml` / `automation.yml` 两套 CI；ubuntu / macOS 本机没跑过 | 1.0、2.7 |
| L13 一致性 | 规格的每条规则对应的 example 合集 | 没有 | 9.3 |

### 1.2 每个工作包的完成定义

七条全满足才算做完：

1. L1–L6 全绿，数量**只增不减**（删特性时相应的测试随特性一起删，并在提交说明里写明删了多少）。
2. 这个工作包新增的每条规则至少**一正一反**：正例是一条通过的 example，反例是 `fixtures/phaseN/` 里的一个夹具。
3. 每个反例断言四件事：`check` 拒绝它；`--error-format=json` 输出合法 JSON 且带预期的码；`short` 格式带同一个码；`test` 同样拒绝它。
4. 改了诊断文案就重刷快照并逐条看 diff；诊断码不换含义。
5. 每个新诊断有 `thesis explain` 的正文，说明为什么有这条、怎么改。
6. [ROADMAP.md](ROADMAP.md) §6 里对应的发现改成「已修」，状态表更新。
7. 结束时工作区干净，文档里涉及的写法同步改完。

### 1.3 定 2.9 预算时的性能基线（`ec397c6`）

本机实测（Release 构建，取中位数）。这张表是**历史快照**，是 2.9 预算的由来：

| 样本 | 耗时 |
|---|---|
| `thesis check`，一个 40 函数的文件 | 57 ms |
| `thesis test`，同一个文件（含 `clang` 链接） | 343 ms |
| `thesis check examples/`（29 个文件） | 108 ms |
| `thesis test examples/`（195 条） | **24.4 s** |

最后一行是当时的问题：每个文件单独编译、链接、起进程，平均 0.84 秒一个文件。它不挡任何出口，但会随示例数线性变慢，记在 2.9。

**2026-11-19 复测**（7.1 的编译缓存 + 进程内 JIT 落地后）：`thesis test examples` **44 个文件 / 1025 条**，
冷缓存 **24.6 s**、热缓存 **0.9 s**（阶段 6 合入后为 50 个文件 / 1089 条，热缓存 1.1 s）；`thesis run examples/main.ths` **75–88 ms**（AOT 基线 3.96 s）。
示例数涨到 5 倍，冷缓存时间没变——线性变慢的问题已经消掉。

---

## 2. 1.0 版的目标文法

现行文法（`parser.h` 的注释只写到 v0.6，没有泛型和 trait）加上本路线图的改动。★ 是新增或改变，括号里是工作包。

```text
program    := (import | decl)*
import     := 'import' path ('(' IDENT (',' IDENT)* ')')? ('as' IDENT)? NEWLINE
decl       := 'pub'? (fnDecl | enumDecl | constDecl | traitDecl) | implDecl | externDecl★(4.1)

fnDecl     := 'fn' IDENT typeParams? '(' params ')' '->' type NEWLINE      ★ 返回类型必填(1.10)
              INDENT body DEDENT
typeParams := '<' typeParam (',' typeParam)* '>'
typeParam  := IDENT (':' path ('+' path)*)?
params     := (IDENT ':' type ('=' expr)?) (',' …)*
body       := intent example* stmt* clause+
intent     := 'intent' STRING NEWLINE
example    := 'example' expr '=>' expr NEWLINE
clause     := 'when' expr arrow expr NEWLINE | 'otherwise' arrow expr NEWLINE
arrow      := '→' | '->'                                                   ★ 接受 ->(1.10)

stmt       := 'let' IDENT (':' type)? '=' expr NEWLINE
            | 'const' IDENT (':' type)? '=' expr NEWLINE
            | IDENT '=' expr NEWLINE
            | 'while' expr NEWLINE INDENT stmt* DEDENT
            | 'for' IDENT (',' IDENT)? 'in' expr ('..' expr)? NEWLINE      ★ 两个名字遍历 Map(1.8)
              INDENT stmt* DEDENT
            | 'break' NEWLINE | 'continue' NEWLINE
            | expr NEWLINE                                                 只允许 Unit 类型的调用

constDecl  := 'const' IDENT (':' type)? '=' expr NEWLINE
enumDecl   := 'enum' IDENT typeParams? NEWLINE INDENT variant+ DEDENT
variant    := IDENT ('(' params ')')? NEWLINE
traitDecl  := 'trait' IDENT NEWLINE INDENT signature+ DEDENT               冻结到 4.3
implDecl   := 'impl' path 'for' type NEWLINE INDENT fnDecl+ DEDENT         冻结到 4.3

type       := path ('<' type (',' type)* '>')?
            | 'Fn' '<' type (',' type)* '>' '->' type
path       := IDENT ('.' IDENT)*

expr       := 一元 - not；二元 + - * / % == != < <= > >= and or；调用；E.V；x.f
primary    := INT | FLOAT★(1.7) | STRING | 'true' | 'false'
            | '[' (expr (',' expr)*)? ']' | '(' expr? ')'
            | '|' (IDENT ':' type (',' …)*)? '|' arrow expr                闭包
            | 'match' expr NEWLINE INDENT arm+ DEDENT
            | 'when' expr arrow expr ('when' expr arrow expr)* 'otherwise' arrow expr
            | path typeArgs?
            | 'spawn' call                                                 ★(4.4)
arm        := (pattern | 'otherwise') arrow expr NEWLINE
pattern    := path ('(' (IDENT | '_') (',' …)* ')')?
typeArgs   := '::' '<' type (',' type)* '>'
```

三种箭头各管一件事，定稿后不再增加：`->` 写在类型里（也可以写在分支里，格式化器会改成 `→`），`→` 是分支，`=>` 是例子。

---

## 3. 阶段 1：兑现核心

### 1.0 拆文件、最小 CI、许可证

**进度（2026-11-11）：本地完成，待远端 CI 验收。** `src/thesis/` 全部源文件不超过 1000 行；29 份 example 的 emit 原始字节完全一致；9/9 CTest 与 195/195 example 全过。Windows workflow、主分支徽章及 MIT LICENSE 已加，workflow 通过 actionlint。远端 job 尚未运行，不计为全项验收完成。[验收记录](specs/verifications/PHASE-1.0.md)。

| | |
|---|---|
| 语法 | 无 |
| 规则 | 无 |
| 测试标准 | ① `src/thesis/` 下没有超过 1000 行的源文件（今天 `emit.cpp` 2502 行、`types.cpp` 2216 行）；② 拆分前后，全部 example 的 `thesis emit` 输出逐字节相同；③ GitHub Actions 上 Windows 构建、9 个 CTest 目标、`thesis test examples` 全绿，主分支有状态徽章；④ 仓库根目录有 LICENSE |
| 待定 | 许可证选哪个（ROADMAP §9 第 8 条） |

### 1.2 结构相等

**完成（2026-11-11）**：现有可比类型及复合 Map/Set 已落地；9/9 CTest、223/223 example、22 个反例三种格式的 check/test、十万元素列表 AOT/JIT 与原生 ASan 全过。[验收记录](specs/verifications/PHASE-1.2.md)。Float、递归类型在 1.7、1.6 新增时扩展同一套规则，当前不提前放行递归值图。

语法不变，仍是 `==` 和 `!=`。变的是它对哪些类型有定义、比的是什么。

```thesis
enum Shape
  Circle(radius: Int)
  Rect(w: Int, h: Int)

fn same(a: Shape, b: Shape) -> Bool

  intent "两个形状相等，当且仅当是同一支而且每个字段都相等。"
  example same(Shape.Circle(1), Shape.Circle(1)) => true
  example same(Shape.Circle(1), Shape.Circle(2)) => false
  example same(Shape.Circle(1), Shape.Rect(1, 1)) => false

  otherwise → a == b
```

| | |
|---|---|
| 规则 | 能比：`Int`、`Bool`、`Text`、`Float`、枚举（含带字段的）、`Option`、`Result`、`List`、`Map`、`Set`，以及由它们组成的类型。不能比：闭包、能力、资源（`T0411`，提示写明是哪一个成分不能比）。`<` `<=` `>` `>=` 仍只对 `Int`、`Float`、`Text` 有定义 |
| 测试标准 | ① 上面那个文件的三条 example 通过（今天第二条得到 `true`）；② 嵌套各一条：`List<Option<Text>>`、`Result<List<Int>, E>`、`Map<Text, List<Int>>`；③ `Map` 和 `Set` 的相等与插入顺序无关；④ 自反、对称各一条 example；⑤ 反例夹具：比两个闭包、比两个含闭包的列表；⑥ 一个 10 万元素的列表比较在线性时间内完成、不爆栈 |

### 1.3 `example` 带类型比较

**完成（2026-11-11）**：T0455 类型检查、T0456 有限常量限制、产物内结构相等、独立结果文件、具名结构显示与 intent 失败报告已落地。10个 CTest 目标全过，232条官方 example 全过，30个反例的 check/test 三种格式与60份真实 JSON 解析通过；协议破损、输出伪造、枚举换序、Unit、泛型、ASan、JIT 均有验证。[验收记录](specs/verifications/PHASE-1.3.md)，[现行规则](cpp/docs/examples.md)。Float 的精确比较在 1.7 新增类型时接入。

语法不变。变的是期望值的检查方式和输出。

| | 今天 | 做完之后 |
|---|---|---|
| 期望值的类型 | 不检查。返回 `Int` 的函数写 `=> "1"` 通过 | 按返回类型检查；不符是编译错误（新诊断 `ExampleTypeMismatch`） |
| 怎么比 | 把两边打印成文本再比 | 在编译出来的程序里用 1.2 的相等比 |
| 结果怎么传回来 | 程序的 stdout，按行解析 | 独立通道（单独的文件描述符或临时文件）；函数自己的输出不再混进去 |
| 变体怎么显示 | 编号：`Err(1)` | 名字：`Err(DivError.Negative)`、`Shape.Circle(2)` |
| 失败时 | 期望、实际 | 期望、实际、**这个函数的 `intent`** |

失败输出的形状：

```text
  fn half
    FAIL  half(3)
          intent  把整数除以二；奇数返回错误，不做四舍五入。
          期望    Err(DivideError.Odd)
          实际    Ok(1)
```

| | |
|---|---|
| 规则 | 期望值是一个编译期可求值的表达式，类型必须与返回类型相容（`Ok(1)` 这类半成品按返回类型补全）；浮点按位精确比较（见 1.7 的待定） |
| 测试标准 | ① 反例夹具：`Int` 函数期望 `Text`、`Text` 函数期望 `Int`、`Result<Int, E>` 函数期望 `Err(7)`（不存在的变体）；② 调换枚举里两个变体的声明顺序，所有 example 结果不变（今天会变）；③ 函数体里有 `println` 时 example 仍然通过，被打印的内容原样出现在测试报告的「输出」一栏；④ 一条故意失败的 example，断言输出里有 `intent` 那一行；⑤ 195 条现有 example 的通过情况不变 |
| 待定 | `example` 的其他形态（表格、性质）——ROADMAP §10 第 8 条，3.5 之前定 |

### 1.4 按类型释放，统一对象头

**完成（2026-11-11）**：8字节统一头、0永久、值/heap描述符与访问胶水、迭代释放队列、完整临时/字段/闭包/Iterator所有权已实现。12个CTest全过，232例逐例leak-check与普通输出字节不变；百万轮500万分配/500采样在前1%后RSS恒定4362240字节；ASan/UBSan、十万深链、JIT15例、十万元素比较及greet/scalar IR指标均过。[完整验收](specs/verifications/PHASE-1.4.md)，[ABI契约](specs/runtime-abi-1.4.md)。真实alias RC环与registry删除仍归1.8，JIT当前限单闭合执行域。

| | |
|---|---|
| 语法 | 无 |
| 规则 | 无用户可见的变化。实现见 [concurrency-memory-design.md](concurrency-memory-design.md) §5 和 §12 第 1 步 |
| 测试标准 | ① 全部 example 的输出逐字节不变；② **活对象基线**：运行时导出活对象计数，每条 example 跑完后回到它开始前的值——在 `thesis test --leak-check` 下 195 条全部满足；③ 压力样例：循环一百万轮，每轮拼接文本、造列表、装进 `Option` 和 `Result`、造闭包再丢弃，进程的常驻内存在前 1% 之后不再增长（允许 ±5%）；④ 运行时测试目标在 ASan 和 UBSan 下无报告；⑤ `greet` 这类纯标量函数的 IR 里计数调用的条数不增加；⑥ 对象头是 8 字节，`Text` 字面量的计数字段是 `0` |

### 1.5 记录类型

**完成（2026-11-12）**：12 项 CTest、112 条单测通过；10 个记录例子逐例内存检查通过，6 个反例覆盖 36 项诊断矩阵。见[验收记录](specs/verifications/PHASE-1.5.md)。

只有一个变体的枚举允许取字段。不加新关键字。

```thesis-sketch
enum User
  User(name: Text, age: Int)

fn label(u: User) -> Text

  intent "名字后面跟上年龄。"
  example label(User.User("alice", 30)) => "alice (30)"

  otherwise → "{u.name} ({text_from_int(u.age)})"
```

| | |
|---|---|
| 规则 | `x.f` 合法当且仅当 `x` 的枚举只有一个变体、且 `f` 是它的字段名；多变体的枚举仍然只能在 `match` 里拆（`T0438`，文案里加上「这个枚举有 N 个变体」）。记录是值：没有字段赋值，改一个字段就是造一个新的 |
| 测试标准 | ① 上面的 example 通过；② 嵌套取字段 `order.buyer.name`；③ 记录作为 `List` 元素、`Map` 的值、`Result` 的成功支；④ 反例夹具：对两个变体的枚举取字段、取不存在的字段、给字段赋值 |
| 待定 | 构造写作 `User.User(...)`，重复了一遍名字。是否给记录一个更短的写法，等阶段 2 写完三个工具再看实际有多碍事 |

### 1.6 递归类型

**完成（2026-11-12）**：自动装盒、互递归、具体泛型和有限构造基底检查（T0457）已落地；12 个 CTest、119 条单测、253 个官方例子逐例 leak-check 通过，十万节点释放与生成代码检查器通过。[验收记录](specs/verifications/PHASE-1.6.md)，[现行规则](cpp/docs/recursive-types.md)。语法不变，下面代码现已可执行。

```thesis
enum Expr
  Num(value: Int)
  Add(left: Expr, right: Expr)
  Neg(inner: Expr)

fn eval(e: Expr) -> Int

  intent "求值一棵算术表达式树。"
  example eval(Expr.Add(Expr.Num(1), Expr.Neg(Expr.Num(2)))) => -1

  otherwise → match e
    Expr.Num(value)       → value
    Expr.Add(left, right) → eval(left) + eval(right)
    Expr.Neg(inner)       → 0 - eval(inner)
```

| | |
|---|---|
| 规则 | 字段的类型直接或间接包含所在的枚举时，那个字段自动放到堆上并计数；程序里看不出差别。必须存在有限构造基底，否则报 `T0457 TypeHasNoBase`。基底按可构造性而不是类型名是否出现自己判断：None、空列表/集合以及 Result 的有限分支可终止递归。互相递归的两个枚举同样处理 |
| 测试标准 | ① 上面的 example；② 互相递归的两个枚举；③ 递归类型装在 `List`、`Option`、`Map` 里；④ 用循环造一条 10 万节点的链再丢弃：不爆栈（释放是迭代的），活对象数回到基线；⑤ 反例夹具：没有基础变体的类型；⑥ 结构相等和打印对递归类型有效 |

### 1.7 浮点数

**完成（2026-11-12）**：IEEE binary64、字面量、精确运算/比较和四个显式转换已实现。12项CTest、125条单测、282个官方例子逐例leak通过，1万有限位模式文本往返、NaN/inf/负零/子正规边界、11反例66项矩阵、JIT17例及生成代码检查器均过。[验收记录](specs/verifications/PHASE-1.7.md)，[现行规则](cpp/docs/floats.md)。范围错误字面量使用T0458，不能表示的上溢/下溢统一拒绝；text解析同类范围错误返回None。Map键和Set元素中的Float限制也递归作用于复合类型。

```thesis
fn mean(total: Float, count: Int) -> Float

  intent "总和除以个数；个数为零时结果是 0.0。"
  example mean(3.0, 2) => 1.5
  example mean(1.0, 0) => 0.0

  when count == 0 → 0.0
  otherwise       → total / float_from_int(count)
```

| | |
|---|---|
| 语法 | 字面量：小数点两边都要有数字（`1.5`、`0.25`、`2.0`），可带指数（`1.5e9`）。`1.` 和 `.5` 不是字面量——这样 `0..n` 的范围写法没有歧义 |
| 规则 | 类型 `Float` 是 64 位 IEEE 754。`+ - * /` 和比较只在两边都是 `Float` 时成立；和 `Int` 混用是 `T0411`，没有隐式转换。转换是函数：`float_from_int(n) -> Float`、`int_from_float(x) -> Option<Int>`（不是有限值或超出范围时 `None`）、`text_from_float(x) -> Text`（最短的、能读回同一个值的写法）、`text_to_float(s) -> Option<Float>`。除以零按 IEEE 得到无穷大或 NaN，**不是陷阱** |
| 测试标准 | ① 四则运算与比较的 example；② `0.1 + 0.2 == 0.3` 为 `false`，并且有一条 example 钉住它；③ `text_from_float` 再 `text_to_float` 对 1 万个随机值读回同一个位模式；④ 反例夹具：`1 + 1.5`、`1.`、`.5`、把 `Float` 传给 `Int` 形参；⑤ `for i in 0..n` 的全部现有 example 不受影响 |
| 已落实 | `Float` 不能做 `Map` 的键和 `Set` 的元素，含Float的复合键也拒绝（NaN 不等于自己，会破坏集合）；example 里浮点**精确**比较，不提供「约等于」的写法——需要容差时显式计算容差判定或让函数返回舍入后的值 |

### 1.8 集合值语义

**完成（2026-11-12）**：写时复制、修改写成赋值、只留 `List`/`Map`/`Set`、插入序遍历、`for k, v in m`、无参空集合与可观测 copy 计数已落地；Stack/Queue/Deque/LinkedList/Tree/Graph 与运行时全局 `registry` 均已删除。12 项 CTest、125 条单测、273 个官方例子逐例 leak 通过，原生 ASan 与 JIT 通道通过。[验收记录](specs/verifications/PHASE-1.8.md)，[现行规则](cpp/docs/collections.md)。

**⚠ 这一节把修改写成赋值**，是对 ROADMAP §2 两条裁决的落实方式（§11 第 1 条）。

下面的「今天」一节保留写作时的原貌，用于解释这次语义切换的动机；现行写法以紧随其后的「做完之后」与[集合文档](cpp/docs/collections.md)为准。

今天：集合是共享的可变对象，修改是有副作用的调用，空集合靠「类型样本」。

```thesis-sketch
fn tally() -> Int

  intent "1.8 之前的写法：修改是有副作用的调用。"
  example tally() => 2

  let m = map_empty("", 0)
  map_put(m, "a", 1)
  map_put(m, "b", 2)
  otherwise → len(m)
```

做完之后：集合是值，每个操作**返回新的集合**，修改就是把结果赋回去。

```thesis-sketch
fn tally() -> Int

  intent "集合是值：操作返回新值，修改写成赋值。"
  example tally() => 2

  let m: Map<Text, Int> = map_new()
  m = map_put(m, "a", 1)
  m = map_put(m, "b", 2)
  otherwise → len(m)
```

这样做的三个后果，都不需要新规则：

- 「只有声明它的 `let` 能改」——赋值本来就只能改 `let` 建立的名字，形参、捕获、`const` 不能赋值（`T0427`、`T0429`）。
- 「修改只在语句位置」——赋值本来就是语句。`when map_put(m, k, v) == m → …` 里的 `map_put` 只是算出一个新值，不改任何东西。
- 「闭包捕获的是快照」——捕获的是那一刻的值，之后的赋值改的是名字，不是那个值。

**不慢**：`x = 操作(x, …)` 这个写法，编译器保证在 `x` 是唯一持有者时原地修改，不拷贝。所以循环里追加一百万次是线性时间。

操作表（只留三种集合）：

| 类型 | 构造 | 读 | 「修改」（返回新值） |
|---|---|---|---|
| `List<T>` | `[a, b]`、`[]` | `len(xs)`、`list_get(xs, i)` | `list_append(xs, v)`、`list_set(xs, i, v)` |
| `Map<K, V>` | `map_new()` | `len(m)`、`map_get(m, k)`、`map_has(m, k)` | `map_put(m, k, v)`、`map_remove(m, k)` |
| `Set<T>` | `set_new()` | `len(s)`、`set_has(s, v)` | `set_add(s, v)`、`set_remove(s, v)` |

遍历：

```thesis-sketch
for key, value in m
  total = total + value
```

| | |
|---|---|
| 规则 | 元素、键、值可以是任何能比较的类型（1.2）。`map_new()` / `set_new()` / `[]` 的类型从注解或上下文来，推不出来是 `T0403`。遍历 `Map` 和 `Set` 按**插入顺序**；遍历时被遍历的集合是进入循环那一刻的值，循环体里对同名变量的赋值不影响本次遍历。`Stack`、`Queue`、`Deque`、`LinkedList`、`Tree`、`Graph` 删除 |
| 测试标准 | ① 语义夹具各一条：`let b = a` 之后改 `a`，`b` 不变；闭包捕获集合之后改原名字，闭包看到的不变；被调函数拿到集合之后「改」它，调用者的不变；`const` 集合不能赋值；形参不能赋值；② ROADMAP §6 里三条相关的发现各有一条 example 证明已修；③ **原地性**：循环里 `xs = list_append(xs, i)` 一百万次，耗时与次数成正比（10 万次与 100 万次的耗时比在 8 到 12 之间），拷贝计数为 0；④ 别名时拷贝恰好一次：`let b = a` 后改 `a`，拷贝计数为 1；⑤ 遍历中修改：循环次数等于进入时的长度；⑥ 运行时里没有全局可变状态（符号表里没有非 `const` 的全局对象）；⑦ 被删的六种集合的示例和测试一并删除，提交说明里写明条数 |
| 已落实 | `Map` / `Set` 的遍历顺序定为**插入顺序**（和 Python、JavaScript 一样；Go 是随机的）。1.8 的 `map_put`/`map_remove`/`set_add`/`set_remove` 只允许作为赋值右侧、绑定初值或分支值，其它位置报 `T0459`；更新消费一个本地 `let` 的唯一所有权，共享时分离一次 |

### 1.9 去哨兵，删组合子

| 今天 | 做完之后 |
|---|---|
| `list_get(xs, i, fallback)` | `list_get(xs, i) -> Option<T>` |
| `map_get(m, k, fallback)` | `map_get(m, k) -> Option<V>` |
| `text_to_int(s, fallback)` | `text_to_int(s) -> Option<Int>` |
| `env_get(name, fallback)` | 移到 `Env` 能力（2.1），返回 `Option<Text>` |
| `iter` / `next` / `map` / `filter` / `fold` / `collect`、`Iterator<T>` | 删除；遍历用 `for` |

```thesis-sketch
fn first_or_zero(xs: List<Int>) -> Int

  intent "列表的第一个数；空列表是 0。"
  example first_or_zero([7, 8]) => 7
  example first_or_zero([]) => 0

  otherwise → match list_get(xs, 0)
    Option.Some(value) → value
    Option.None        → 0
```

| | |
|---|---|
| 规则 | 标准库里没有任何带 fallback 参数的函数。越界、键不存在、解析失败都是 `None`，不是陷阱 |
| 测试标准 | ① 源码里搜不到 `fallback` 形参；② 每个改了签名的函数：有值、没有值各一条 example；③ 旧的三参数写法报参数个数错误，提示里写明新写法；④ `iterator` 测试目标（1.8 后 42 条）和 `examples/iterators.ths` 删除，`phase3` 里用到组合子的用例改写或删除，提交说明写明数量；⑤ 词法里 `map`、`filter` 等不再是特殊名字，用户可以自己定义同名函数 |
| 已落实 | `list_get`/`map_get`/`text_to_int`/`env_get` 去 fallback、统一返回 `Option`（旧三参数报 `T0413` 并提示新写法）；六个组合子与 `Iterator<T>` 删除，词法释放这些名字、用户可定义同名函数，遍历用 `for`。`iterator` 目标（42 例）与 `examples/iterators.ths` 删除，phase3 117→112。`env_get` 现返回 `Option<Text>`（空串是 `Some("")`），`Env` 能力收口归 2.1。11 项 CTest、132 条单测、277 个官方例子逐例 leak 通过，20 条去哨兵正夹具与 5 个反夹具三渲染断言全过。[验收记录](specs/verifications/PHASE-1.9.md) |

### 1.10 一种写法

| 今天 | 做完之后 |
|---|---|
| `None`、`none`、`None()`、`Option.None` 都通过 | 只有 `None`；`match` 的模式里仍写全名 `Option.None`。其余三种报错并给出改法 |
| 分支必须写 `→`，写 `->` 是 `T0202` | 两个都接受；`thesis format` 统一成 `→` |
| `fn f(n: Int)` 省略返回类型，得到 `Unit` | 必须写 `-> Unit`（新诊断 `MissingReturnType`） |
| `let x: Int = n + 1` 没有任何提示 | 警告「这个标注是多余的」，并给出删掉它的修复 |
| 局部名字与顶层 `const` 同名：`let` / `const` 报 `T0301`，形参静默遮蔽 | 三种都合法（内层优先），都给一条警告，写明顶层那个在第几行——与 [const-design.md](const-design.md) §4 一致 |

**习惯写法的专门报错。** 模型和人都会按别的语言的习惯写出下面这些词。把它们保留下来，各给一句能照着改的话——和已经做了的 `?` 同一个办法：

| 写了 | 报什么 |
|---|---|
| `if` / `else` | thesis 没有 if：从几个结果里挑一个，写 `when 条件 → 结果`，最后一行 `otherwise → …` |
| `return` | thesis 没有 return：函数的结果是命中的那条分支的值 |
| `null` / `nil` | thesis 没有空值：可能没有的值用 `Option<T>`，写 `None` |
| `try` / `catch` / `throw` | thesis 没有异常：失败是 `Result<T, E>`，在 `match` 里处理 |
| `var` / `mut` | `let` 建立的名字本来就可以赋值；不变的用 `const` |
| `class` / `struct` | 数据用 `enum` 声明；只有一个变体时可以直接取字段 |
| `async` / `await` | thesis 的函数不分同步和异步 |

| | |
|---|---|
| 测试标准 | ① 上表每一行一个反例夹具，断言报的是专门的那句话而不是「看不懂的 token」；② `->` 写的分支经 `thesis format` 之后是 `→`，再格式化一次不变；③ 仓库里全部 `.ths` 文件在新规则下通过，或者已经改写；④ 多余标注的警告在 JSON 里带结构化的修复（位置加替换文本），应用修复之后再 `check` 没有这条警告；⑤ 遮蔽的三种情况各一条夹具，断言是警告、不是错误，且警告里有行号 |
| 待定 | 同时保留将来要用的词（`spawn`、`extern`、`derive`、`select`、`type`、`where`），免得日后与用户的名字冲突——ROADMAP §10 第 7 条 |
| 已落实 | 表达式里只留 `None`（`none`/`None()`/`Option.None` 报 `T0460`，模式里仍写 `Option.None`）；分支位置接受 `->`、`thesis format` 统一成 `→`（签名/`Fn<…>` 的 `->` 不变）；返回类型必填（`T0204`）；多余标注与遮蔽（let/const/形参对顶层 const）各一条警告，多余标注带结构化修复；习惯写法报 `T0205`，保留词报 `T0206`。警告升级为结构化 `Warning`，`check --error-format=json` 逐条输出（含 `fix`）。17 个 `fn main()` 补 `-> Unit`，`examples/option.ths` 的空值改写为 `None`。11 项 CTest、137 条单测、277 例逐例 leak 通过；新增 15 个夹具。[验收记录](specs/verifications/PHASE-1.10.md) |

### 1.11 诊断质量

| | |
|---|---|
| 语法 | 无 |
| 规则 | `T0450`（intent 点名的变体没有处理）从错误降为警告；泛型和 trait 的报错改成中文、带行号和提示；`codes.h` 里描述早期语言的说明重写 |
| 测试标准 | ① ROADMAP §6 里那个被误拒的程序（intent 写「不处理 Shape.Rect」）通过 `check`，只有警告；② **每一条**诊断码至少有一个能触发它的夹具——码表与夹具清单由测试对照，漏一条就红；③ `thesis explain` 的每一段正文里提到的写法，抽出来确实触发或确实通过；④ 源码里没有英文的用户可见报错；⑤ 没有行号的语言诊断数量为 0；⑥ **模糊测试**：随机字节、随机删改现有 `.ths` 文件，各跑一百万个输入，`check` 和 `format` 不崩溃、不挂起，每个输入要么通过要么给出带码的诊断 |
| 已落实 | ①`T0450` 降为警告并带 `intent`（`ok-intent-warning.ths`）；②新增 43 个夹具（含 `T0444`/`T0442` 改为报专码），`golden.cpp` 的 `checkCodeCoverage` 对照码表与夹具清单（80/80，含警告）；③新增 `tests/explain.cpp`：18 条写法声明 + 每条说明必须有「改法：」；④泛型/trait/imports/call/emitter/parser 的英文报错转中文并补行号+hint；⑤曾抛在 line 0 的 21 处全部带上行号，单测 `language_diagnostics_always_carry_a_line` 守卫；⑥新增 `tests/fuzz.cpp`（`--iters 1000000 --mode check|format`），并给 `parseType`/`parseStmts` 补深度保护；实测 check/format 各 100 万输入零崩溃零挂起零无码异常。删除了两条无法触发的码（`T0453`/`T0454`）。[验收记录](specs/verifications/PHASE-1.11.md) |

### 1.12 陷阱

陷阱是程序缺陷，不是失败：它不进类型，不能被接住，发生时进程带着消息退出。

```text
thesis: 除以零
  位置  ledger.ths:42，函数 average
  调用  average ← summarize ← main
```

| | |
|---|---|
| 规则 | 1.9 之后会触发陷阱的只有四种：整数除以零（含 `%`）、内存耗尽、栈溢出（递归太深）、运行时内部错误。越界和键不存在不是陷阱（它们是 `None`）。整数溢出回绕，不是陷阱，文档写明。陷阱的退出码固定为 70，消息写到 stderr，格式如上 |
| 测试标准 | ① 四种陷阱各一个夹具：退出码是 70，stderr 第一行是固定的前缀加原因，「位置」一行的文件名和行号正确；② 触发陷阱的 example 在测试报告里显示为失败并带上陷阱消息，同一个文件里其余 example 的结果照常报告（今天一个陷阱会让整个文件的结果全丢）；③ 递归十万层：报栈溢出而不是无声崩溃 |
| 待定 | 「调用」那一行需要调试信息，可以推迟到 4.6；1.12 先保证前两行 |
| 已落实 | `thesis_trap(reason,file,line,fn)`（`runtime/trap.cpp`，静态库 `thesis_collections`，JIT 符号表同步注册）统一四类陷阱：退出码 70、stderr 固定前两行。除法：`emit_expr.cpp` 的 `div.zero` 冷分支带 `e.line` 与当前函数；栈溢出：直接递归的调用点发 `thesis_stack_check`；OOM：`THESIS_MEMORY_LIMIT` 预算触发；内部错误：运行时 `fail`/`reportFailure` 全部改走陷阱。example：runExamples 在退出码 70 时逐例重跑，撞上的那例带陷阱消息失败，其余照常报告。待定项仍待：栈溢出内部错误无源码位置，打印「位置 运行时内部」。14 项 CTest（含新增 `traps`）、MSVC+clang 双通过。[验收记录](specs/verifications/PHASE-1.12.md) |

### 1.13 规格

| | |
|---|---|
| 语法 | 无新语法。文档里的代码块用两种标记：` ```thesis `（必须通过 `check`）和 ` ```thesis-sketch `（方向示意，不检查） |
| 规则 | [LANGUAGE.md](LANGUAGE.md) 重写成唯一规格：纳入泛型；招牌例子改成现行规则下能编译的样子；删掉「尚未落地」的写法或改成 sketch。被取代的设计稿（[memory-design.md](memory-design.md) §5、[design-rulings.md](design-rulings.md) §1 等）开头加状态标记。[INTERPRETER.md](INTERPRETER.md) §5 删除 |
| 测试标准 | ① 新增测试目标：抽出仓库里所有 `.md` 的 ` ```thesis ` 块，逐个 `thesis check`，全部通过；② [LANGUAGE.md](LANGUAGE.md) 里 sketch 块的数量为 0；③ 文档里出现的每个诊断码都在码表里，而且含义相符（由测试对照标题）；④ §2 的文法与解析器对照：文法里每条产生式至少被一个 example 用到；⑤ **阶段 1 的四条出口**（ROADMAP）全部满足 |
| 已落实 | ①新增 `cpp/tests/docs_blocks.cpp`（`docs_blocks` CTest）：扫仓内 `*.md`（排除 gitignore 的 `specs/archive`），抽出 **38** 个 ```thesis 块逐个跑 `check`，全过；②LANGUAGE.md 的 ```thesis-sketch 数量为 **0**（固有片段改为 ```text）；③新增 `docs_codes.cpp`（`docs_codes`）：现行文档 13 个文件 80 处诊断码全部在码表里；④新增 `grammar.cpp`（`grammar`）：ROADMAP-DETAIL §2 的 **25** 条产生式各有一个能解析的最小程序，`spawn`/`extern` 断言被保留词拦下；删除 T0453/T0454 的文档引用、修正 T0425→T0426 等含义漂移；⑤阶段 1 出口见 [PHASE-1.13.md](specs/verifications/PHASE-1.13.md)。 |

---

## 4. 阶段 2：第一个真实程序

### 2.1 能力参数

碰外部世界的函数在签名里带能力；没有能力参数的函数是纯的，由编译器保证。

```thesis-sketch
fn count_lines(fs: Fs, path: Text) -> Result<Int, IoError>

  intent "返回文件的行数；文件不存在是错误。"
  example count_lines(fake_fs_file(fake_fs(), "a.txt", "x\ny"), "a.txt") => Ok(2)
  example count_lines(fake_fs(), "missing.txt") => Err(IoError.NotFound("missing.txt"))

  otherwise → match fs_read(fs, path)
    Result.Err(e)    → Err(e)
    Result.Ok(text)  → Ok(len(text_lines(text)))
```

| 能力 | 管什么 | 假的怎么造（用在 example 里） |
|---|---|---|
| `Console` | 标准输出、标准错误、标准输入 | `fake_console()`、`fake_console_input(c, "一行输入")` |
| `Fs` | 文件与目录 | `fake_fs()`、`fake_fs_file(fs, 路径, 内容)` |
| `Env` | 环境变量 | `fake_env()`、`fake_env_var(e, 名字, 值)` |
| `Clock` | 现在几点、睡眠 | `fake_clock(起始时刻)` |
| `Net` | 网络（6.2） | 6.7 |
| `Process` | 子进程（7.6） | 7.6 |

| | |
|---|---|
| 规则 | 能力只能从形参来，只能往下传：不能被闭包捕获、不能存进集合或枚举、不能作为返回值（新诊断 `CapabilityEscapes`）。因此闭包一定是纯的。`println` 改成 `println(out, 文本)`，第一个参数是 `Console`。假能力只是输入：example 通过函数的**返回值**判断对错 |
| 测试标准 | ① 上面两条 example 通过；② 没有能力参数的函数里调用任何 I/O 内建是编译错误；③ 反例夹具：闭包捕获能力、把能力放进列表、返回能力；④ 同一个函数，example 里传假的、`thesis run` 里拿到真的，行为一致（用一个真实的临时文件对照）；⑤ ROADMAP §6「`println` 污染例子」那条发现的夹具通过；⑥ 设计稿先于实现合入，并过 ROADMAP §4 的两问 |
| 已落实 | 核心机制已落地：`Ty::Kind::Capability`（一个机器字，`null` = 真 OS 能力，非 null = 假能力句柄）；`T0461 CapabilityEscapes`（闭包捕获 / 容器与枚举字段 / 返回值三处挂点；顶层能力类型合法）；`T0462 ImpureCall`（`isIoBuiltinName` 分派，`println`/`fs_read` 都要对应能力形参）；`println(out, …)` 双形态（`console == null` 走原 printf 路径、字节不变；假 console 静默——这就是「`println` 污染例子」的修法）；`main` 真能力交付（入口按形参顺序递 `null`）；假能力构造器 `fake_console`/`fake_fs`/`fake_fs_file`/`fake_env`/`fake_clock`。**按设计稿 §7.1 自带最小 I/O 切片**：`IoError`（按需注入，见 [设计](specs/capability-design.md) §7.4）、`fs_read`、`text_lines`、假 `Fs`（运行期宿主表）。标准①–⑥ 全部满足（⑥ 见设计稿 §6），证据与回归见设计稿 §8：`ctest` 17/17、`thesis test examples` 279 条、golden 88 条快照（新增 4 个夹具）。未落地：`Env`/`Clock`/`Net`/`Process` 四种能力只是占位名，`fake_env_var`/`fake_clock` 的真行为随 2.3/2.4/6.2/7.6 补齐 |
| 待定 ⚠ | `println` 归 `Console`（ROADMAP §9 第 2 条，建议归）；能力的粒度先定上表这六个（ROADMAP §10 第 5 条）；**怎么断言一个函数写出了什么**（比如它往假的 `Fs` 里写了哪个文件）还没有写法——第一版靠「让函数把要写的内容作为返回值，由 `main` 去写」（实现时又确认了一次：假能力只是输入，读不回来，见设计稿 §5） |

### 2.2 程序入口

```thesis-sketch
enum AppError
  Usage
  Io(cause: IoError)

fn main(out: Console, fs: Fs, args: List<Text>) -> Result<Unit, AppError>

  intent "打印参数里那个文件的行数。"

  otherwise → match list_get(args, 0)
    Option.None       → Err(AppError.Usage)
    Option.Some(path) → match count_lines(fs, path)
      Result.Err(e) → Err(AppError.Io(e))
      Result.Ok(n)  → Ok(println(out, text_from_int(n)))
```

| | |
|---|---|
| 规则 | `main` 的形参只能是能力和 `args: List<Text>`；运行时按**类型**把真的能力交给它，顺序随意。一个程序能碰什么，看 `main` 的签名就知道。返回类型是 `Unit` 或 `Result<Unit, E>`：`Ok` 时退出码 0；`Err` 时把错误值打印到 stderr，退出码 1。**细则**：`List<Text>` 至多一个（它就是 `args`，不含程序名）；能力形参一律拿 `null`（2.1 定的「`null` 就是真的 OS 能力」，每个能力都是同一个值，所以位置无关）；返回 `Unit` 或 `Result<Unit, E>` 之外的、形参既不是能力也不是 `List<Text>` 的、以及两个 `List<Text>` 的，都报新诊断 `T0463 MainSignature`，带改法。只有**入口函数**受这套约束：`program.entryFunction` 才是入口（`imports.cpp` 钉的），库里叫 `main` 的普通函数不管。运行时陷阱是**第三个数** 70（1.12 定的），和 0 / 1 互不相同 |
| 测试标准 | ① 上面的程序：给存在的文件输出行数、退出码 0；不给参数退出码 1、stderr 是 `AppError.Usage`；给不存在的文件退出码 1、stderr 是 `AppError.Io(IoError.NotFound("…"))`；② `main` 里写一个不是能力的形参是编译错误；③ 陷阱的退出码（70）与 `Err` 的退出码（1）不同；④ `thesis run <文件> [程序参数…]` 把文件之后的位置参数原样转发给程序——没有它，标准①根本没东西可测 |
| 已落实 | 签名校验在类型检查层（`types_check.cpp` 的 `checkEntrySignature`）：形参不是能力 / 有两个 `List<Text>` / 返回类型不合规三处挂点，都走 `T0463 MainSignature` 并带 hint。入口包装（`emit_test.cpp` 的 `emitCFunctions`）改成 `i32 @main(i32 %argc, ptr %argv)`，逐个形参看**类型**递值——能力 `ConstantPointerNull`，`List<Text>` 调 `thesis_args_list(Text 的 heap type, argc, argv)`；返回值 `void` → `ret i32 0`，`Result` → 取 tag（1 = Ok）分支：`Ok` → 0，`Err` → 先 `thesis_print_value_stderr(E 的描述符, err 地址)` 再 `ret i32 1`（打印只借用，所有权仍归入口，所以先释放再返回）。运行期两个新原语在 `runtime/capability.cpp`：`thesis_args_list`（argv → `List<Text>`，UTF-8，不含 `argv[0]`，返回持有一份引用的列表）、`thesis_print_value_stderr`（复用 `valuePrinterFor`，不另写一套渲染）。`thesis run <文件> [程序参数…]`：`cmdRun` 把文件之后的位置参数原样交给 `inheritProcess`。JIT 契约跟到新签名（`MainFn = int (*)(int32_t, const char *const *)`，测试路径递 `(0, nullptr)`，`arg_size() != 2` 就报模块 ABI 无效），`unit.cpp` 的 `define i32 @main(` 断言同步。`__thesis_test` 作目标时仍一律 `ret i32 0`：例子过没过由报告文件说，不由退出码说。反例夹具 `fixtures/err-main-non-capability.ths`、`fixtures/err-main-bad-return.ths`；端到端 `cli_tests` 的 `entry_point_arguments_and_exit_codes` 把三个数钉在一起（成功 0、`Err` 1、除以零 70，并断言 `Err` 不会落成 70）。设计稿见 [entry-design.md](specs/entry-design.md) |
| 待定 ⚠ | 程序参数里以 `--` 开头的位置参数会被 `stripFlags` 当成 `thesis` 自己的选项拦下，第一版接受这个限制（`thesis run f.ths -- --weird` 留给需要时再定，见设计稿 §6）；2.2 只做 `args`，`Env` / `Clock` 的真交付仍随 2.3 / 2.4 |

### 2.3 文件与流

```thesis
enum IoError
  NotFound(path: Text)
  Denied(path: Text)
  Invalid(path: Text)
  Other(message: Text)
```

| 函数 | 签名 |
|---|---|
| `fs_read` | `(fs: Fs, path: Text) -> Result<Text, IoError>` |
| `fs_read_bytes` | `(fs: Fs, path: Text) -> Result<Bytes, IoError>` |
| `fs_write` | `(fs: Fs, path: Text, text: Text) -> Result<Unit, IoError>` |
| `fs_append` | `(fs: Fs, path: Text, text: Text) -> Result<Unit, IoError>` |
| `fs_list` | `(fs: Fs, dir: Text) -> Result<List<Text>, IoError>` |
| `fs_exists` | `(fs: Fs, path: Text) -> Bool` |
| `read_line` | `(in: Console) -> Option<Text>`（输入结束是 `None`） |
| `println` / `eprintln` | `(out: Console, text: Text) -> Unit` |

| | |
|---|---|
| 规则 | 第一版只有整文件操作，没有「打开的文件」这种需要关闭的东西。`fs_read` 遇到不是合法 UTF-8 的内容返回 `Invalid`；要读任意字节用 `fs_read_bytes`。`Text` 是带长度的 UTF-8，可以含 NUL（ROADMAP §10 第 1 条） |
| 测试标准 | ① 每个函数成功与每种错误变体各一条 example（用假的 `Fs`）；② 同一批用例对真实文件系统再跑一遍，三个平台的结果相同（路径分隔符统一成 `/`）；③ 含 NUL 的文本、非 UTF-8 的文件、空文件、1 GB 的文件各一个用例；④ 写入之后进程被杀：文件要么是旧内容要么是新内容，不会是半截（写临时文件再改名） |
| 待定 | 逐行读大文件、打开的文件句柄——等「资源是二等值」（[设计](concurrency-memory-design.md) §9）的设计稿 |
| 已落实 | 九个内建全部落地（`fs_read` 2.1 已有，本包补其余八个）。**设计稿**：[io-design.md](specs/io-design.md)。三个 ROADMAP 内部矛盾的裁定：①`fs_read_bytes` 返回的 `Bytes` 本是 2.4 的交付物 → 2.3 自带最小切片（`Ty::Kind::Bytes`、运行期 `runtime/bytes.cpp`、逐字节相等、十六进制打印，不做转换）；②标准③要求「含 NUL 的文本」但 `Text` 的读取还在走 `strcmp`/`strlen` → 2.3 把读路径统一到字节长度（`thesis_text_equal`/`compare`/`len`/`slice`/`contains`）；③标准②要求三平台结果相同 → 路径输入接受 `/` 和 `\`，输出只用 `/`，目录列举按**字节序**排。实现要点：`fs_write` 原子（临时文件 + `MoveFileExW(REPLACE_EXISTING)`，失败删临时文件）；`fs_append` 不存在时创建；`fs_list` 只返回文件名；`fs_exists` 是唯一一个不返回 `Result` 的（「存在吗」本身不失败）；`read_line` 的输入结束是 `None`、空行是 `Some("")`；`eprintln` 走 `stderr`，复用 `println` 的双形态（假 `Console` 静默）；`fs_read` 对**非法 UTF-8** 报 `Invalid`（新加校验），要读任意字节用 `fs_read_bytes`；假 `Fs` 变成可写（write/append/list/exists 都作用于宿主表）。丢失真能力交付 / 入口 / 迁移 见 2.1、2.2。回归：`ctest` **18/18**、`thesis test examples` **288** 条、golden **92** 条快照、`docs_blocks` 全过。[验收记录](specs/verifications/PHASE-2.3.md) |

### 2.4 文本

| 函数 | 签名 |
|---|---|
| `text_split` | `(s: Text, sep: Text) -> List<Text>` |
| `text_lines` | `(s: Text) -> List<Text>`（认 `\n` 和 `\r\n`，末尾的换行不产生空行） |
| `text_join` | `(parts: List<Text>, sep: Text) -> Text` |
| `text_trim` | `(s: Text) -> Text` |
| `text_starts_with` / `text_ends_with` | `(s: Text, part: Text) -> Bool` |
| `text_find` | `(s: Text, part: Text) -> Option<Int>` |
| `text_replace` | `(s: Text, from: Text, to: Text) -> Text` |
| `text_upper` / `text_lower` | `(s: Text) -> Text` |
| `text_chars` | `(s: Text) -> List<Text>`（按码点） |
| `text_bytes` / `text_from_bytes` | `(s: Text) -> Bytes` / `(b: Bytes) -> Result<Text, TextError>` |

| | |
|---|---|
| 规则 | 下标和长度按**码点**算，文档写明这不是字节也不是用户看到的「字」。拼接不再是每次整份拷贝 |
| 测试标准 | ① 每个函数至少五条 example，包括空文本、非 ASCII、分隔符在开头和结尾；② 往返性质各一条：`text_join(text_split(s, sep), sep) == s`；`text_from_bytes(text_bytes(s)) == Ok(s)`；③ 循环里拼接 10 万次是线性时间；④ 用三种自然语言的文本各跑一遍大小写与查找 |
| 已落实 | 十二个内建全落地（`text_lines` 2.1 已有）；运行期算法在 `runtime/text_ops.cpp`，表示与追加在 `runtime/text.cpp`。**三条边界**写进 `cpp/docs/stdlib-stage2.md`：码点 ≠ 字节 ≠ 用户眼里的「一个字」；字节只在 `text_bytes`/`text_from_bytes` 出现；非法 UTF-8 按一个 U+FFFD 计，"text_from_bytes" 报 `TextError.InvalidUtf8(at)`（`TextError` 按需注入，同 `IoError`）。**拼接**三条路：插值走 `thesis_concat`；`a + b` 也是一次拷贝；`s = s + x` 把槽所有权**移交**给 `thesis_text_append_take`，容量够就地追加、不够按几何级数另分配 —— 新增堆类型 `THESIS_HEAP_TEXTBUF`（载荷 `[i64 长度][i64 容量][字节][NUL]`），字面量仍是 type 1、只读、容量等于长度。判据只有一条：引用计数是不是 1。回归：`ctest` **18/18**、`thesis test examples` **361** 例（新增 [examples/text_ops.ths](examples/text_ops.ths) 73 条）、`tests/text_runtime.cpp` 按步骤比内存基线、10 万次追加新增分配 **< 64** 次。[验收记录](specs/verifications/PHASE-2.4.md) |

### 2.5 列表与映射

| 函数 | 签名 |
|---|---|
| `list_slice` | `(xs: List<T>, from: Int, to: Int) -> List<T>`（越界夹紧） |
| `list_concat` | `(a: List<T>, b: List<T>) -> List<T>` |
| `list_reverse` | `(xs: List<T>) -> List<T>` |
| `list_sort` | `(xs: List<T>) -> List<T>`（`T` 是 `Int`、`Float`、`Text`） |
| `list_sort_by` | `(xs: List<T>, key: Fn<T> -> K) -> List<T>`（稳定排序） |
| `list_has` | `(xs: List<T>, v: T) -> Bool` |
| `map_keys` / `map_values` | `(m: Map<K, V>) -> List<K>` / `List<V>`（插入顺序） |

| | |
|---|---|
| 测试标准 | ① 每个函数的边界 example（空、单元素、越界）；② `list_sort` 对 10 万个随机数的结果与参考实现一致，稳定排序有专门的 example；③ `xs = list_append(xs, v)` 摊销 O(1)（1.8 的原地性测试）；④ 100 万个键的 `Map`：插入、查找各自的每次操作耗时不随规模明显增长 |
| 已落实 | 八个读侧内建落地，运行期在 `runtime/list_ops.cpp`：`list_slice`（越界夹紧）、`list_concat`（一次分配装两段）、`list_reverse`、`list_sort`（`Int`/`Float`/`Text`，稳定归并；NaN 排在所有数之前是**决定**）、`list_sort_by`（键同样是这三种，稳定）、`list_has`（复用结构相等）、`map_keys`/`map_values`（插入顺序）。排序把元素整块搬运，**不动引用计数**——它是置换所有权，不是复制值。`list_has` 的相等函数与 `list_sort_by` 的比较函数由发射器生成薄壳（只有编译器知道按 `T` 的 ABI 怎么把元素摆进闭包调用），算法留在运行期。撞到一个真实陷阱：`thesis_list_alloc(heap, 0, …)` 返回**只读的永久空列表**，往它的 `count` 写会直接崩——`allocate` 现在只在 `count > 0` 时写。回归：`ctest` **18/18**、`thesis test examples` **416** 例（新增 [examples/list_ops.ths](examples/list_ops.ths) 55 条）、`tests/list_runtime.cpp` 把 10 万随机整数与 `std::stable_sort` 逐项比对、2 万个键的 `list_sort_by` 稳定性。标准④的耗时上限归 2.9 的性能预算（CI 上计时不可信，这里只钉正确性）。[验收记录](specs/verifications/PHASE-2.5.md) |

### 2.6 JSON，用 thesis 自己写

它是递归类型、记录、`Result`、`Map`、`Float` 的第一个真实用户，放在标准库里，源码就是示例。

```thesis-sketch
pub enum Json
  Null
  Boolean(value: Bool)
  Number(value: Float)
  String(value: Text)
  Array(items: List<Json>)
  Object(fields: Map<Text, Json>)

pub enum JsonError
  UnexpectedEnd
  UnexpectedChar(at: Int, found: Text)
  BadNumber(at: Int)
  BadEscape(at: Int)
  TooDeep(limit: Int)

pub fn json_parse(source: Text) -> Result<Json, JsonError>
pub fn json_text(value: Json) -> Text
```

| | |
|---|---|
| 测试标准 | ① 通过公开的 JSON 解析一致性测试集（JSONTestSuite）里全部「必须接受」和「必须拒绝」的用例；② `json_parse(json_text(v)) == Ok(v)` 对随机生成的 1 万个值成立；③ 嵌套一千层的输入返回 `TooDeep`，不是栈溢出；④ 解析 10 MB 文件的耗时不超过 Python 标准库 `json` 的 3 倍；⑤ 这个库的每个函数都有 `intent` 和 example，没有用到任何编译器内建的 JSON 支持 |
| 已落实 | 前置（`bytes_at`/`bytes_slice`/`len(Bytes)`/`text_from_codepoint`/`Bytes` 类型名）与库本体都落地：[examples/json.ths](examples/json.ths) 142 条 example，单文件交付（库文件形态撞到一个编译器缺陷，见验收记录）。**标准①部分**：接受/拒绝各写了一组手写用例（前导零、`1.`、`1e`、未闭合串、非法转义、`tru`、`[`、`[1,]`、`\{\"a\":\}` 等），没有把完整 JSONTestSuite 接进来。**②部分**：代表性往返（`null`/`true`/数字/字符串/数组/对象）通过，1 万个随机值没有做。**③通过**：1500 层嵌套返回 `TooDeep`。**④未过**：5.28 MB 输入 16.9 秒，Python 0.119 秒 —— 根因不在库：`list_append(acc, …)` 的 `acc` 是形参（共享），每次追加都写时复制，大数组 O(n²)；2.4 的槽所有权移交只覆盖 `x = x + …`。**⑤通过**：每个函数都有 `intent` 与 example，没有用编译器内建的 JSON 支持。[验收记录](specs/verifications/PHASE-2.6.md) |

### 2.7 平台

| | |
|---|---|
| 语法 | 无 |
| 测试标准 | ① CI 矩阵：Windows x64、Linux x64、macOS arm64，三个平台上 L1–L9 全绿；② 同一份 example 在三个平台上的测试报告逐字节相同（路径、换行、浮点打印都不许有差别）；③ 构建脚本里没有写死的本机路径（今天 `build.cmd` 里有四处）；④ 换一台没装过任何东西的机器，照 README 从零构建成功 |

### 2.8 安装

| | |
|---|---|
| 语法 | 命令：`thesis new <名字>` 生成一个带 `thesis.toml`、`src/main.ths` 和一条通过的 example 的项目 |
| 测试标准 | ① 干净的虚拟机上（没有编译器、没有 LLVM）：下载一个压缩包，解压，`thesis new hello`，`thesis run hello` 打印出结果——全程不需要安装别的东西，从下载完成到看见输出不超过 60 秒；② 发行包不超过 100 MB（今天单是 `thesis.exe` 就是 63 MB，还不含链接器）；③ `thesis --version` 报告版本和提交号；④ 卸载就是删掉那个目录 |
| 待定 | 链接器随包发行（ROADMAP §9 第 4 条，建议带 `lld`） |

### 2.9 性能预算

| 预算 | 上限 | 今天 |
|---|---|---|
| `check` 一个 40 函数的文件 | 150 ms | 57 ms |
| `test` 一个 40 函数的文件（含链接） | 500 ms | 343 ms |
| `check` 整个 `examples/` | 300 ms | 108 ms |
| `test` 整个 `examples/` | 8 s | **24.4 s** |
| `check` 一个 1 万行的文件 | 2 s | 没测 |

| | |
|---|---|
| 测试标准 | ① 上表进 CI：每项跑 5 次取中位数，超过上限就红；② 第四行要从 24 秒降到 8 秒以内——多个文件并行编译，或者一次链接；③ 预算的数字只能在说明理由的提交里放宽 |

**阶段 2 的出口**：三个各 300 行以上的命令行工具（行与词的统计和查找、JSON 的查询与格式化、CSV 汇总），
每个函数都有通过的 example，三个平台都能装、能跑；其中「三步都可能失败」的函数读起来可以接受（ROADMAP §2.2）。

---

## 5. 阶段 3：验证卖点

### 3.1 机器接口

```text
thesis check --format=json <路径>
thesis test  --format=json <路径>
```

每行一个 JSON 对象。测试结果的形状：

```json
{"kind":"example","file":"half.ths","fn":"half","line":7,"call":"half(3)",
 "status":"fail","expected":"Err(DivideError.Odd)","actual":"Ok(1)",
 "intent":"把整数除以二；奇数返回错误，不做四舍五入。"}
```

诊断里带结构化的修复：

```json
{"kind":"diagnostic","level":"error","code":"T0202","file":"a.ths","line":4,"col":13,
 "message":"…","hint":"…",
 "fix":{"line":4,"col":13,"end_col":15,"replacement":"→"}}
```

| | |
|---|---|
| 测试标准 | ① 一份公开的 JSON Schema，CI 用它校验每一行输出；② 能自动修的诊断都带 `fix`，应用之后那条诊断消失——逐条有测试；③ schema 带版本号，加字段不算破坏，删字段和改含义算 |

### 3.2 一页说明

| | |
|---|---|
| 测试标准 | ① 不超过 4000 个词元；② 里面每个代码块通过 `check`（L7）；③ **冷启动实验**：一个没见过 thesis 的模型只拿到这一页和报错信息，完成 20 个固定的小任务，一次通过率和三轮之内的通过率记录在案，作为 3.5 的预实验 |

### 3.3 语言服务器

| | |
|---|---|
| 语法 | 无 |
| 测试标准 | ① 协议一致性：用脚本驱动的客户端跑诊断、悬停、跳转、格式化、补全五项；② 悬停在函数名上显示它的 `intent` 和全部 example；③ 在 1 万行的文件里改一个字符，新诊断在 200 ms 内出现；④ 敲到一半的输入不让服务器崩溃（复用 1.11 的模糊测试语料） |

### 3.4 格式化器

```thesis-sketch
  when n < 0   → Sign.Negative
  when n == 0  → Sign.Zero
  otherwise    → Sign.Positive
```

| | |
|---|---|
| 规则 | 连续的分支行把箭头对齐成一列；`->` 写的分支改成 `→`；`intent` 和字符串内容一个字节都不动 |
| 测试标准 | ① 不动点：格式化两次与一次相同（已有 9104 项检查，继续保持）；② 格式化前后 `thesis emit` 的输出逐字节相同；③ 仓库里全部 `.ths` 文件已经是格式化后的样子，CI 用 `format --check` 把关 |
| 已落实 | 对齐做在**两遍**里：主体循环仍是逐行流式（定缩进、把分支位置的 `->` 换成 `→`、去行尾空白），然后切回行、按「同缩进 + 连续以 `when `/`otherwise` 开头」分组、组内把 `→` 前的空白补到最宽条件的宽度。列按**码点**算，所以中文条件不会算歪；第二遍自己扫行内引号与 `#`，落在字符串或注释里的箭头一律跳过，`intent` 与字符串内容一个字节都不动。`examples/` 39 个文件全部重新格式化，之后 `thesis test examples` 仍是 **585 例**、`ctest` **18/18**；`formatter_tests` **25723 条检查**通过。新增 `everyExampleIsFormatted()` 进 `formatter` 这个 CTest 目标 —— 故意打乱一个文件会让它失败（已验证），这就是标准③的 CI 把关点。[验收记录](specs/verifications/PHASE-3.4.md) |

### 3.5 基准设计

先写下来、公开，再跑。

| 项 | 内容 |
|---|---|
| 任务 | 不少于 60 个命令行与数据处理任务，每个有自然语言需求和**隐藏**的测试 |
| 对照组 | thesis；Python；Go；**带类型标注和 doctest 的 Python**（强对照——它最接近 thesis 的主张） |
| 模型 | 至少两家、每家至少两个档次 |
| 指标 | 一次通过率；到通过为止的修复轮数；人审：给审查者一份可能有错的实现，测他判断对错的**正确率**和**用时** |
| 预先写明 | 什么结果算「thesis 更好」，什么结果算「没有差别」，什么结果算「更差」，以及各自对应的下一步 |

| | |
|---|---|
| 测试标准 | ① 任务集、脚本、判分规则在跑之前提交进仓库并打标签；② 任何人照着 README 能在一天内重跑出同一组数字；③ 每个指标报告置信区间，不只报均值 |

### 3.6 跑并公开

**阶段 3 的出口**：公开那组数字。thesis 没有更好就回头改设计，不进阶段 4。

---

## 6. 阶段 4：生态

### 4.1 调 C 库

```thesis-sketch
extern fn crc32(ffi: Foreign, seed: Int, data: Bytes, length: Int) -> Int
  library "z"
  symbol "crc32"
```

| | |
|---|---|
| 规则 | 外部函数的第一个形参必须是 `Foreign` 能力——调 C 库是「什么都可能发生」的口子，签名上要看得见。能跨过去的类型只有 `Int`、`Float`、`Bool`、`Bytes`、`Text`；C 一侧拿到的指针只在调用期间有效 |
| 测试标准 | ① 用它包一个真实的库（zlib）并通过那个库自己的测试向量；② 在 ASan 下跑完全部外部调用的测试；③ 外部函数里崩溃时，报告里写明是哪个外部函数；④ 没有 `Foreign` 形参的函数里调外部函数是编译错误 |

### 4.2 包管理

```toml
[package]
name = "github.com/kxpw/textkit"
edition = "2027"

[dependencies]
json = { git = "https://github.com/kxpw/thesis-json", rev = "3f2a…", hash = "sha256:9c1e…" }
```

```text
thesis add <git 地址>     解析到一个提交，算哈希，写进 thesis.toml 和锁文件
thesis fetch              按锁文件取依赖，逐个核对哈希
thesis api-diff <旧> <新>  比较两个版本的公开签名与 example
```

| | |
|---|---|
| 规则 | 包名带来源，不做全局短名（ROADMAP §10 第 4 条）。没有版本求解：依赖钉在提交上。`edition` 从第一天就有（§10 第 6 条）。**破坏性变更由工具判定**：公开函数的签名变了，或者旧版本的某条 example 在新版本上不通过，就是破坏性的 |
| 测试标准 | ① 同一份锁文件在三个平台上取到逐字节相同的源码；② 改动依赖里的一个字节，`fetch` 拒绝；③ 断网时用缓存能构建；④ `api-diff` 对一组构造出来的版本对（只加函数、改签名、改行为但签名不变）给出正确结论；⑤ 包页面由导出函数的 `intent` 和 example 生成，不需要另写文档 |

### 4.3 解冻 trait

现行写法（今天就能跑）：

```thesis
trait Measure
  fn measure(self: Self) -> Int

impl Measure for Int
  fn measure(self: Int) -> Int
    intent "整数的度量就是它自己。"
    example measure(41) => 41
    otherwise → self

fn measured<T: Measure>(value: T) -> Int

  intent "调用 T 的那个实现。"
  example measured(41) => 41

  otherwise → Measure.measure(value)
```

| | |
|---|---|
| 规则 | 范围只放开到「够写集合和派生」：不做关联类型、不做泛型 impl，直到有库被它卡住（ROADMAP §10 第 12 条）。派生是编译器内建的固定几样（相等、打印、JSON 编解码），不开放自定义 |
| 测试标准 | ① trait 进 [LANGUAGE.md](LANGUAGE.md)，代码块过 L7；② trait 相关的报错全部中文、带行号（今天是英文）；③ 派生出来的 JSON 编解码与 2.6 手写的结果一致 |

### 4.4 并发设计稿

形状已经在 [concurrency-memory-design.md](concurrency-memory-design.md) §8 定下，这里是写法的方向：

```thesis-sketch
fn fetch_both(net: Net, a: Text, b: Text) -> Result<List<Text>, NetError>

  intent "同时取两个地址；任何一个失败，整体失败。"

  let left = spawn fetch(net, a)
  let right = spawn fetch(net, b)

  otherwise → match join(left)
    Result.Err(e) → Err(e)
    Result.Ok(x)  → match join(right)
      Result.Err(e2) → Err(e2)
      Result.Ok(y)   → Ok([x, y])
```

```thesis-sketch
let jobs: Channel<Text> = channel(16)
send(jobs, "first")
let next = recv(jobs)
```

| 写法 | 含义 |
|---|---|
| `spawn 调用` | 启动一个任务，得到 `Task<T>`；这个任务在当前函数返回前一定结束 |
| `join(task)` | 等它结束，取结果 |
| `channel(容量)` | 有界通道；类型从注解来 |
| `send(ch, v)` | 满了就等；通道关了返回 `false` |
| `recv(ch)` | 空了就等；关闭且取空返回 `None` |
| `close(ch)` | 关闭 |

| | |
|---|---|
| 测试标准 | 设计稿阶段：① 过 ROADMAP §4 的两问；② 取消、超时、错误怎么传各有一个完整的例子；③ 用它把阶段 2 的一个工具改成并行版本，写出来给人读，确认比顺序版本多出来的东西都是必要的 |

### 4.5、4.6

| 工作包 | 测试标准 |
|---|---|
| 4.5 标准库第二层 | HTTP 客户端、时间、子进程、正则各自：每个公开函数有 `intent` 和 example；example 用假能力，不碰真实网络；对一个本地起的真实服务再跑一遍对照 |
| 4.6 调试 | 陷阱消息带完整调用链（1.12 的第三行）；主流调试器里能按 `.ths` 的行号下断点、看局部变量 |

**阶段 4 的出口**：有外人用它写出并发布了一个包。

---

## 7. 阶段 5：1.0

| 工作包 | 测试标准 |
|---|---|
| 5.1 规格冻结 | ① 兼容承诺写成条文：语法、语义、诊断码、标准库各算什么是破坏；② 保留字表定稿；③ ROADMAP §10 的十二条各有写下来的决定；④ **回归语料**：收集到那时为止所有公开的 thesis 代码，之后每个版本都必须能编译它们 |
| 5.2 提案流程 | 一份模板；用它走完至少一个真实的提案 |
| 5.3 性能基线 | ① 一组固定的基准与 Go、Python 并排公布，每个版本重跑；② 「唯一所有者免计」之后纯标量函数的 IR 里没有计数调用；③ 任何一项基准比上一个版本慢 5% 以上要有解释 |
| 5.4 文档 | 教程里每个代码块过 L7；每个标准库函数的参考页由它的 `intent` 和 example 生成 |
| 5.5 供应链 | `thesis audit` 列出每个依赖用到的能力；一个依赖新增了能力（比如开始用 `Net`）时，升级命令明确提示 |

**阶段 5 的出口**：阶段 2 的三个工具不改一行通过 1.0 的编译器；规格里没有 sketch 块。

---

## 8. 阶段 6–9

这四个阶段的语法在 4.4 之后才定得下来，这里只列测试标准。

### 阶段 6：网络服务

| 工作包 | 测试标准 |
|---|---|
| 6.1 并发 A 期 | ① 不开任务的程序里原子指令的执行次数为 0（运行时计数器）；② 全部并发测试在线程检查器（TSan）下无报告；③ 并发的 example 在确定性调度器下重复 1000 次结果相同；④ 父函数返回时没有存活的子任务——由运行时断言；⑤ 取消之后活对象数回到基线 |
| 6.2 网络 | ① HTTP/1.1 的一致性用例；TLS 用现成的库并通过它的测试向量；② example 用假的 `Net`；③ 能连哪些主机、监听哪个端口，从 `main` 的签名和调用点能列出来 |
| 6.3 并发 B 期 | ① 10 万个空闲连接：每个连接的内存不超过 16 KB；② 1 万并发请求下 99 分位延迟有上限并进 CI；③ 换调度器前后，6.1 的全部测试结果不变；④ 工作线程数从 1 到 16，吞吐接近线性增长到物理核数 |
| 6.4 派生 | 见 4.3 |
| 6.5 可观测 | 每个陷阱和每个到达 `main` 的 `Err` 都有调用链；日志、指标、追踪在 example 里用假能力断言 |
| 6.6 部署 | 静态链接的单个可执行文件在空白容器里运行；从 Windows 交叉编译出的 Linux 产物通过全部测试 |
| 6.7 录制重放 | 录一次真实的 HTTP 交互，作为 example 的输入重放，结果确定；换种子遍历任务的交错顺序，能重现一个已知的顺序相关错误 |
| 6.8 增量编译 | 改一个包里的一个函数体，只重新编译那个包；增量构建与全量构建的产物逐字节相同 |

**出口**：包注册表的服务端用 thesis 写，对外连续运行 90 天，内存曲线是平的。

### 阶段 7：脚本与数据

| 工作包 | 测试标准 |
|---|---|
| 7.1 秒开 | 改一行到看见结果：中位数不超过 100 ms；JIT 运行与编译运行在全部 example 上结果相同 |
| 7.2 单文件脚本 | 一个带依赖声明的 `.ths` 文件在干净的机器上一条命令跑起来；第二次运行不联网 |
| 7.3 交互 | 改函数体后相关的 example 在 200 ms 内重跑；试出来的调用一键存成 example，存下来的文件通过 `check` |
| 7.4 数值 | 十进制定点数的四则运算与一组金融用例逐位一致；大整数对照参考实现；矩阵运算对照 BLAS 的测试集 |
| 7.5 表格数据 | 读写 CSV 和 Parquet 的往返一致；一个 1 GB 文件的分组汇总，耗时与一个主流数据帧库在同一量级 |
| 7.6 自动化 | 把仓库自己的 `build.cmd` 用 thesis 重写并在三个平台上用起来 |

**出口**：一组数据处理任务上，没装过 thesis 的人从零到跑出结果的时间不比 Python 长；有作者之外的人用它换掉了一个在用的脚本。

### 阶段 8：平台广度

| 工作包 | 测试标准 |
|---|---|
| 8.1 WebAssembly | 全部纯函数的 example 在 wasm 运行时里通过；能力映射到 WASI，没给权限的操作返回 `Denied` |
| 8.2 被嵌入 | 从 C 和 Python 各调一个 thesis 导出的函数，在 ASan 下通过 |
| 8.3 交叉编译 | 任一平台编出其余所有平台的产物，各自通过全部测试 |
| 8.4 浏览器里的工具链 | 官网的例子能改、能跑；编译器的 wasm 版与原生版对全部 example 给出相同的诊断 |

**出口**：同一份程序不改一行，跑在三个桌面平台和 WebAssembly 上。

### 阶段 9：可持续

| 工作包 | 测试标准 |
|---|---|
| 9.1 治理 | 决策流程公开；最近 10 个语言层面的决定都有记录 |
| 9.2 自举 | 用 thesis 写的前端对全部测试给出与 C++ 版本逐字节相同的诊断和 IR；用它编译它自己，两轮产物相同 |
| 9.3 一致性测试集 | 规格的每条规则至少对应一条 example；第二个独立的实现通过它 |
| 9.4 版本节奏 | 连续四次按期发版；用旧 `edition` 写的包不改就能和新 `edition` 的包一起编译 |
| 9.5 安全 | 有公开的漏洞报告渠道；演练一次从报告到发布修复的全过程 |
| 9.6 学习材料 | 一本书，其中的代码块全部过 L7 |
| 9.7 资金与归属 | 项目属于一个中立的实体 |

**出口**：ROADMAP §1.2 的五条判据全部成立。

---

## 9. 关键字

> **以 [specs/reserved-words.md](specs/reserved-words.md) 为准**（5.1 定稿，`ctest -R reserved` 双向断言）。
> 下表是它的一行摘要；词表改动必须同时改 `lexer.cpp` 与那张表。

| | 词 |
|---|---|
| 现有（**29** 个真关键字） | `fn` `intent` `example` `when` `otherwise` `enum` `true` `false` `and` `or` `let` `const` `match` `not` `import` `as` `while` `for` `in` `break` `continue` `pub` `trait` `impl` `extern` `library` `symbol` `spawn`（6.1）`derive`（6.4） |
| 为将来保留（3 个） | `select`、`type`、`where` |
| 保留下来只为了报错（14 个，1.10） | `if` `else` `return` `null` `nil` `try` `catch` `throw` `var` `mut` `class` `struct` `async` `await` |
| 内建的类型名与能力名（19 + 7） | `Unit` `Int` `Float` `Bool` `Text` `Path` `Bytes` `Result` `Option` `List` `Map` `Set` `Fn` `Decimal` `BigInt` `FloatArray` `Task` `Listener` `Connection`，以及能力 `Console` `Fs` `Env` `Clock` `Net` `Process` `Foreign` |

构造名 `Some`、`None`、`Ok`、`Err` 不是关键字。

---

## 10. 语法变化一览

| 工作包 | 今天 | 做完之后 | 性质 |
|---|---|---|---|
| 已做 | `value?` | 删除；用 `match` | 破坏 |
| 已做 | `Result<Int, Int>` | 错误类型必须是 enum | 破坏 |
| 1.5 | `u.name` 报错 | 单变体枚举可以取字段 | 新增 |
| 1.6 | 递归枚举报错 | 通过 | 新增 |
| 1.7 | 没有 `Float` | `1.5`、`Float` | 新增 |
| 1.8 | `map_put(m, k, v)` 是有副作用的调用 | `m = map_put(m, k, v)` | **破坏** |
| 1.8 | `map_empty("", 0)` | `let m: Map<Text, Int> = map_new()` | **破坏** |
| 1.8 | 六种多余的集合 | 删除 | **破坏** |
| 1.8 | 只能 `for x in 列表` | 还能 `for k, v in m`、`for x in s` | 新增 |
| 1.9 | `list_get(xs, i, fallback)` 等 | 返回 `Option` | **破坏** |
| 1.9 | `iter` / `map` / `filter` / `fold` | 删除 | **破坏** |
| 1.10 | `none`、`None()` | 只有 `None` | 破坏 |
| 1.10 | 分支只能写 `→` | 也接受 `->` | 新增 |
| 1.10 | 返回类型可省 | 必填 | 破坏 |
| 2.1 | `println("x")` | `println(out, "x")` | **破坏** |
| 2.2 | `fn main() -> Unit` | `fn main(out: Console, …)` | 破坏 |
| 2.3 | 没有读写的写法 | `fs_read` / `fs_write` / `fs_list` / `read_line` 等九个内建 | 新增 |
| 2.3 | `Text` 遇到 NUL 会被截断 | `Text` 是带长度的 UTF-8，可含 NUL | 修正 |
| 4.1 | — | `extern fn` | 新增 |
| 4.4 | — | `spawn`、`join`、`channel` | 新增 |

破坏性的改动全部集中在阶段 1 和阶段 2 的开头——在有外部用户之前做完。1.0 之后这张表只能加「新增」。

---

## 11. 这份文件里新做的决定

写细则的时候必须把几件事定下来才能写出语法和测试。它们都可以改，请过目：

| # | 决定 | 在哪 | 为什么这么定 | 另一个选择 |
|---|---|---|---|---|
| 1 | 集合的修改写成赋值：`m = map_put(m, k, v)`，操作本身是纯函数 | 1.8 | 「只有自己的 `let` 能改」和「修改只在语句位置」直接从现有的赋值规则得到，不用加规则；`List` 的追加今天已经是这个风格，三种集合统一 | 保留 `map_put(m, k, v)` 当语句，另加规则限制它出现的位置和对象。写起来短，但规则多一套 |
| 2 | `Map` / `Set` 按插入顺序遍历 | 1.8 | 确定，而且和 Python、JavaScript 一致，模型和人的预期都是这个 | 按键排序（今天的实现）；要求键可排序 |
| 3 | `Float` 不能做 `Map` 的键和 `Set` 的元素；example 里浮点精确比较 | 1.7 | NaN 不等于自己；容差比较会让「例子是规格」变模糊 | 提供「约等于」的例子写法 |
| 4 | 浮点除以零不是陷阱 | 1.7 | IEEE 的通行行为；整数除以零仍是陷阱 | 一律陷阱 |
| 5 | 陷阱的退出码是 70 | 1.12 | 要和 `main` 返回 `Err` 的 1 区分开 | 任何别的固定值 |
| 6 | 能力不能被闭包捕获、不能存起来、不能返回 | 2.1 | 这样「没有能力参数就是纯的」对闭包也成立 | 允许捕获，但函数类型上要标出来——签名变长 |
| 7 | `main` 按类型拿能力，形参顺序随意 | 2.2 | 一个程序能碰什么，看 `main` 的签名 | 一个总的 `System` 参数，再从里面取 |
| 8 | 把 `if`、`return`、`null` 等别的语言的词保留下来，专门报错 | 1.10 | 模型会按习惯写出它们；一句对的提示比一句「看不懂的 token」省一轮修复 | 不保留，它们是普通标识符 |
| 9 | 第一版的文件操作只有整文件读写 | 2.3 | 不需要「打开的文件」这种要关闭的东西，三个工具够用 | 一开始就做文件句柄 |
| 10 | 记录的构造暂时写 `User.User(...)` | 1.5 | 不加关键字；等写完三个工具看实际有多碍事 | 现在就加更短的写法 |
