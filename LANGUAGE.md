# thesis — 语言核心与设计思想

> 写代码时先说意图，再给例子，最后才是实现。

**状态**：草案 0.1 · 立场先行，实现是它的子集。这份文档不是语法手册，是**依据**——每一条语法存在的理由，以及我们刻意不做的事。

已经落地的：`fn` / `intent` / `example` / `when` / `otherwise` / `enum`（含带字段的变体）/ `Result`（`Ok`、`Err`，独立类型）/ 默认参数 / 三引号 `intent` / 能力参数（`Console`、`Fs` 等，2.1）/ `main` 入口与退出码（2.2）。
本文的示例都按**当前实现**写：每段 ```thesis 代码块都由 `check` 验证（1.13 起进 CI）。§3.5 列出实现现状；还没做的特性（`match` 分支条件、远程 registry 与版本求解、JIT 的 IPC 边界）集中在 §3.5.16，正文只描述当前能跑的写法。

---

## 1. 核心：六条原则

### 1.1 意图优先

**主张**　每个函数先说清它要做什么，再用代码实现。

**语法落点**　`intent` 是函数体的第一个块，必填。内容是自然语言（任意字符、任意语言），不参与类型检查；缺失或为空是编译错误。

**理由**　读代码的人第一件想知道的事是「这个函数负责什么」，不是「它怎么做的」。注释会被放过期，`intent` 不会——它和函数签名一起被审查、一起被改动。

### 1.2 示例即规格

**主张**　例子既是文档，也是可执行的测试用例。

**语法落点**　`example 调用 => 期望值` 参与编译与测试。签名一改、例子对不上，编译失败。

**理由**　例子是唯一能同时被机器和人读懂的东西。写不出例子，通常说明这个函数还没想清楚。

### 1.3 类型明确，但不啰嗦

**主张**　签名保留完整类型；实现内部不再重复标注。

**语法落点**　参数、返回值、错误类型全部写在签名上；函数体内的局部绑定一律推断，重复标注是警告而不是风格选择。

**理由**　类型是契约的一部分，必须一眼可见；实现细节不需要第二遍。

### 1.4 错误是值

**主张**　用 `Result` 显式表达成功与失败，不用异常、不靠隐式约定。

**语法落点**　`Result<T, E>` 是唯一的失败通道；`E` 必须是具名类型，不允许 `String` 当错误。函数签名里没有 `throws`，也没有隐藏的控制流。

**理由**　异常把可能的失败藏进调用栈里；`Result` 把它写进类型，让调用方在签名上就看见「这里会失败，以及为什么」。

### 1.5 控制流是一张表

**主张**　用 `when … → …` 统一「条件 → 结果」；需要逐轮推进时用 `while` / `for` 写语句。

**语法落点**　函数体是「先语句、后分支表」：语句在前，末尾必须有一个 `otherwise`。分支按书写顺序匹配。循环是**语句**，不产生值；`break` / `continue` 只管最近的一层，`break` 不带值。

**理由**　比 `if-else if-else` 短，又比纯表达式好读。扫读时视线是竖着往下走的，不是在括号里找配对。而「算很多轮、每轮改一个累加量」用分支表写不清 —— 那本质上是状态推进，不是从若干结果里挑一个。所以这里分两件事：**选结果用表，推进状态用循环**。循环写成语句而不是表达式，是因为一个循环不产生「那个值」；它产生的是被它改过的名字。

### 1.6 人类阅读优先

**主张**　语法服务于「人能快速看懂」，不追求最短字符数，也不追求纯形式化。

**语法落点**　缩进即块；无分号；无三元嵌套；`when` 超过三条时按列对齐。

**理由**　代码被读的次数是写的一百倍。为写的人省下的那几次按键，代价是读的人每次都要多花一秒。

| # | 原则 | 一句话 | 编译器在哪一层管它 |
|---|---|---|---|
| 01 | 意图优先 | 先说做什么 | `intent` 必填、非空 |
| 02 | 示例即规格 | 例子就是测试 | `example` 参与编译与 CI |
| 03 | 类型明确不啰嗦 | 签名全写，体内不写 | 体内重复标注 → 警告 |
| 04 | 错误是值 | 没有异常 | 签名必须带 `Result`，`E` 具名 |
| 05 | when → / 循环 | 选结果用表，推进状态用循环 | `otherwise` 必填；循环是语句，不产生值 |
| 06 | 阅读优先 | 为读懂设计 | 格式化器只做对齐，不重排语义 |

---

## 2. 设计思想：为什么是这六条

### 2.1 阅读是主要活动

一个函数被写一次，被读一百次；被改十次，被误解五十次。语言设计里几乎所有取舍，都可以用「这一次改动让读的人变快还是变慢」来裁决。

这就是为什么要有 `intent`（省掉读的人自己总结的时间），为什么 `when →` 要对齐（省掉扫读时找配对的时间），为什么不在函数体内重复类型（省掉重复扫描的时间）。

### 2.2 意图必须可执行

如果 `intent` 只是一段放在注释里的自由文本，它迟早会和实现脱节。

thesis 的做法是：**把 `intent` 放在编译器读取的位置**。它不是文档生成器的输入，而是函数体的一部分。改动实现时，审查者会先看这句话还成不成立。

意图不参与类型检查——自然语言无法被证明。但它参与**存在性检查**和**变更审查**，这就足够让它比注释活得久。

### 2.3 规格存在于例子中

规格文档会过期，类型只能描述形状，测试只能证明「我测过的部分」。

例子放在中间：它比类型具体（`Ok([s1, s2])` 告诉了顺序），比文档权威（跑不过就是错），比测试便宜（写在函数旁边，不用另起文件）。

所以 `example` 不是「测试的补充」，它就是**规格本身**——测试框架只是执行它的工具。

### 2.4 失败是正常返回值

成功是少数情况，失败是常态：网络断、参数错、权限不够、数据不合法。

把失败建模成值，意味着：

- 调用方必须处理，或明确地向上传递；
- 失败原因是一个具体类型，而不是一段字符串；
- 组合子是普通的函数（`map_err`、`collect`），不需要 `try/catch` 这套控制流。

---

## 3. 语法速览

文件后缀 `.ths`。一个完整的函数：

```thesis
enum SessionError
  InvalidLimit(value: Int)
  UserSuspended(user: Text)

fn active_sessions(user: Text, limit: Int = 20) -> Result<List<Text>, SessionError>
  intent """
    返回该用户当前有效的会话，按最近活动时间倒序，最多 limit 条。
    过期会话视为无效，不返回。
  """
  example active_sessions("alice", 2) => Ok(["s1", "s2"])
  example active_sessions("alice", 0) => Err(SessionError.InvalidLimit(0))
  when limit < 1 → Err(SessionError.InvalidLimit(limit))
  otherwise → Ok(["s1", "s2"])
```

拆开看：

- **`fn` 行**：名字、参数、默认值、返回类型。`->` 后面是完整的 `Result`，没有隐藏的异常。
- **`intent` 块**：三引号多行字符串，写给人看。它必须存在，可以很长。
- **`example` 行**：调用与期望并排写。它们是规格，也是测试用例。
- **`let` 行**：给一个中间结果起名字。只能写在分支之前（见下）。
- **`when` 行**：条件与结果之间用 `→`，按序匹配，命中即返回。
- **`otherwise`**：兜底的最后一行为。没有 `when` 时，它就是函数体本身。

**`let` 为什么只能在分支之前。** 函数体是一张「条件 → 结果」的表，每一条分支读到的名字必须一样。
如果把绑定放进某一条分支里，「这个名字在这里有没有定义」就变成了一件要看控制流才知道的事——
而这正是这张表想消除的东西。`let` 的名字从声明处活到函数体结束，和形参共用一个命名空间，
所以同一作用域里重名是编译错误（`T0301`）。跨作用域同名是**遮蔽**：内层优先；局部名字遮蔽顶层 `const` 时给一条警告（写明顶层那个在第几行），不拒绝编译。

**`let` 绑定的值可以改。** 分支之前除了 `let`，还可以直接给已有的名字赋新值：

```thesis
fn accumulate(n: Int) -> Int

  intent "起步是 n，然后按顺序改两次。"
  example accumulate(3) => 14

  let total = n
  total = total + 4
  total = total * 2
  otherwise → total
```

三条规矩，每一条都对应一种「读者会误以为自己在做什么」的情况：

- **只改已经存在的 `let` 名字**（`T0425`）。名字打错时如果当成「新建一个变量」，
  拼写错误就变成一次静默的空操作——那是最难查的一类 bug。
- **类型不能变**（`T0426`）。名字一旦定下类型就不再变，否则「这个名字是什么类型」
  要看你执行到了哪一行，而阅读时看到的是源码，不是执行轨迹。
- **形参和闭包捕获的值不能改**（`T0427`）。它们是别人给的：形参是调用者传进来的，
  捕获值是闭包创建那一刻拍下的快照。

赋值和 `let` 可以交错，按书写顺序执行。赋值的值是 `Unit`——它是一句话，不是一个结果，
所以不能写在分支体里（`when x → y = 1` 读成「分支结果是赋值」，类型对不上）。

**`const` 是「一次绑定」的名字。** 它和 `let` 写在同一个位置（分支之前），形状也几乎一样，
区别只有一句：`const` 定的名字不能赋值（`T0429`）。顶层也能写，整份文件可见：

```thesis
const MAX: Int = 10
const DOUBLE = MAX * 2

fn total(n: Int) -> Int

  intent "上限定死，再用它算一个本地常量。"
  example total(3) => 26

  const cap = DOUBLE + 3
  when n > MAX → cap
  otherwise → n + cap
```

三个决定：

- **注解可选。** 推断才是权威，注解只是写给读者看的那一行。写了就得对（`T0426`）。
- **声明顺序就是求值顺序。** `const a = b` 写在 `const b = 1` 前面会报「没有定义的名字」，
  和 `let` 一致——不让读者去追「这个常量什么时候才算得出来」。
- **初值必须是编译期常量。** 初值在程序跑起来之前就确定，否则它就是一个只赋值一次的 `let`。
  所以 `const N = f()` 不合法。

`const` 和 `let` 的分工是一句话：**`let` 是「后面可能改的中间结果」，`const` 是「一次绑定」**。
两种意图都有写法，不必再引入 `var` / `let mut` 这类显式可变标记。

**遮蔽**：内层同名优先。函数体里的 `const MAX` 会盖住顶层的 `MAX`，只看缩进就能判断。
同一作用域里重名仍然是错误（`T0301`）——那不是遮蔽，是同张表里两个名字。

```thesis
fn total(n: Int) -> Int

  intent "绑一个中间结果，再让两条分支都用它。"
  example total(3) => 12

  let square = n * n
  when n > 0 → square + n
  otherwise  → square + n
```

一个更小的例子，展示「没有 `when` 时」的写法：

```thesis
fn greet(name: Text) -> Text

  intent "返回一行问候。"
  example greet("world") => "hello, world"

  otherwise → "hello, " + name
```

**闭包：把没给全参数的算法当值用。** `|参数: 类型| → 表达式` 是一个值，
可以绑给 `let`、也能被调用。它捡起身外那些名字的**当时的值**（按值捕获），
所以同一个函数里可以做两个行为不同的闭包。参数只写名字和类型 —— 匿名函数没有签名，
默认值无处可存，写了是编译错误（`T0422`）。

```thesis
fn two_adders() -> Int

  intent "一个加 1，一个加 100，各自扣住自己的数。"
  example two_adders() => 103

  let plus1 = |a: Int| → a + 1
  let plus100 = |a: Int| → a + 100
  otherwise → plus1(2) + plus100(0)
```

闭包是一个普通的值，所以它当然也能出现在形参位置上，这时类型写成
`Fn<参数类型…> -> 返回类型`（`T0423`：至少要一个参数和一个返回类型）。

```text
fn apply(f: Fn<Int> -> Int, n: Int) -> Int
```

**返回值也是值，所以返回值也能接着被调用。** 返回闭包的函数因此一样写得出例子：
`example adder(1)(2) => 3` —— 左边从被测函数的一次调用开始，后面接的是对返回值的
继续使用，规则和函数体里 `f(1)(2)` 完全一样。

```thesis
fn make_adder(n: Int) -> Fn<Int> -> Int
  intent "返回一个给 x 加 n 的函数，n 被扣在闭包的环境里。"
  example make_adder(1)(2) => 3
  otherwise → |x: Int| → x + n
```

**`match`：把带字段的变体拆开。** 带字段的变体只能**造**（`Shape.Circle(2)`），
不能猜（`s.radius` 是编译错误 `T0440`）—— 你凭什么知道手里那个是圆的还是方的？
要取字段就得在一张表里把每一种可能都写出来：

```thesis
enum Shape
  Circle(radius: Int)
  Rect(w: Int, h: Int)

fn area(s: Shape) -> Int

  intent "圆的面积按 3 倍半径平方算，方的按长乘宽。"
  example area(Shape.Circle(2)) => 12
  example area(Shape.Rect(3, 4)) => 12

  otherwise → match s
    Shape.Circle(radius) → radius * radius * 3
    Shape.Rect(w, h)     → w * h
```

四条规矩：

- **每一支写全名** `Shape.Circle(...)`，不是 `Circle(...)`。同一个变体名可能属于
  好几个枚举，省略枚举名会让「这是哪一个」变成一件要查签名才知道的事。
- **`otherwise` 可以省**，前提是每一支都点名了。漏一支就是 `T0431`
  （`MatchNotExhaustive`）；省了 `otherwise` 又漏了，报的是同一条。
- **同一个变体不能写两次**（`T0432`）。第二支永远走不到，那是打字打多了。
- **绑定名的个数要和字段对得上**（`T0433`）。占位用 `_`：它是「这个字段我不要」，
  不是「随便起个名字」。

**`when` 也是一个表达式。** 它和函数体里那张表是同一种东西，只是能写在值的位置上：

```thesis
fn label(n: Int) -> Text

  intent "正数、零、负数各一句话。"
  example label(3) => "positive"
  example label(0) => "zero"

  otherwise → when n > 0 → "positive" when n == 0 → "zero" otherwise → "negative"
```

写成一行是因为它短；换行写也一样。条件必须是 `Bool`（`T0406` `WhenNotBool`），
每一支的体必须是同一个类型（`T0445` `BranchTypeMismatch`）。

**字符串插值：`{名字}`。** 不用 `+` 拼接，也不用调函数：

```thesis
fn shout(name: Text) -> Text

  intent "把名字塞进一句话里。"
  example shout("world") => "hello, world!"

  otherwise → "hello, {name}!"
```

三个决定：

- **插值里只放 `Text`**（`T0437` `InterpNotText`）。不做隐式 `toString`：
  枚举该打名字还是打编号是一个语义选择，把它藏在拼接里等于替读者做了这个选择。
  数字先用 `let` 转成文本。
- **花括号本身用 `\{` / `\}` 转义。** 别的字符都不用转。
- **三引号字符串不插值。** 那是写给人看的多行文本（`intent` 就在用），
  里面的 `{}` 可能到处都是，插值反而添乱。

插值和字符串字面量是两种东西：`"{x}"` 的类型是 `Text`，`(x)` 的类型是 `x` 的类型。
所以 `("{name}")` 和 `(name)` 不会互相顶替。

**跨行表达式：`(` 和 `[` 里换行是空白。** 一个表达式写不完就换行，
只要换行发生在括号里面：

```thesis
fn total(a: Int, b: Int) -> Int

  intent "两数之和，写成跨行的样子。"
  example total(1, 2) => 3

  otherwise → (a
    + b
    + 0)
```

这是词法层的规矩，不是语法层的：`(` 和 `[` 把缩进计数关掉，`)` `/`]` 关掉它再打开。
所以括号里的换行既不产生 `NEWLINE` 也不产生 `INDENT`，表达式接着写就行。
括号不配对（`(` 没关）报 `T0109` `UnclosedParen`，而不是在文件末尾给一句看不懂的
「应该是 NEWLINE」。

**列表：`[1, 2, 3]`。** 元素必须同构；`len` 读取长度，`list_get(xs, index)` 返回 `Option<T>`，负数或越界索引给 `None`（1.9 去哨兵，用 `match` 拆开），`list_append(xs, value)` 返回新列表且不改变原列表。列表也可以用 `for item in items` 按顺序遍历：

```thesis
fn sum_items(xs: List<Int>) -> Int
  intent "遍历列表并累加元素。"
  example sum_items([2, 3, 5]) => 10
  example sum_items([]) => 0
  let total = 0
  for item in xs
    total = total + item
  otherwise → total
```

- 元素类型由**第一个元素**定下来，后面的每个都得相容，否则 `T0436`
  （`ListElementMismatch`）。
- `[]` 是空列表，元素类型推不出来时留成 `List<?>`，在需要具体类型的
  位置（形参、返回、`let` 注解）由上下文填上。
- 元素个数不是类型的一部分：`List<Int>` 装 0 个和 3 个是同一个类型。

**模块：`import`。** 一个文件可以导入同目录下的另一个 `.ths`：

```thesis
import lib/math

fn scaled(n: Int) -> Int

  intent "导入进来的函数和常量，和本文件里写的没有区别。"
  example scaled(9) => 40

  otherwise → half(n) * SCALE
```

三条规矩：

- **路径是字面量、相对于当前文件。** `import lib/math` 读的是 `lib/math.ths`。
  没有搜索路径；本地包依赖由 `thesis.toml` 显式声明，读到哪一份文件只取决于写在哪，不取决于环境。
- **`..` 可以向上，但只能在工作区根内部。** 包内 `src/main.ths` 写
  `import ../lib/util` 读的是 `<包根>/lib/util.ths`；跨出包根（`../../outside`）报
  `T0440` 家族的「导入路径越界」。独立脚本（往上找不到 `thesis.toml`）没有工作区，
  `..` 一律越界。规范路径不能经符号链接越界。
- **可见性按文件确定。** 文件中出现任意 `pub fn`、`pub enum` 或 `pub const`，就只导出带 `pub` 的声明；其余声明私有。没有任何 `pub` 的旧模块保留全导出，包括未加 alias 的传递导入。显式导出模块不自动转导入的名字。
- **选择导入只限制可见名字。** `import lib/math (gcd)` 只绑定 `gcd`，仍保留它依赖的私有函数、类型和常量。不同模块的内部声明身份不同，不会因同名 helper 冲突。未加 alias 的可见名字冲突报 `T0301`。
- **alias 建立模块命名空间。** `import lib/math as m` 支持 `m.gcd()`、`m.SCALE`、类型注解 `m.Kind`、变体 `m.Kind.One` 和 match 模式。`import lib/math (gcd) as m` 只开放 `m.gcd`。形参、局部绑定、闭包参数、循环变量和 match 绑定按作用域解析，不会被文本替换。
- **缓存不跳过名字校验。** 同一模块可多次选择导入或使用不同 alias；每次都检查选择列表，声明只展开一次。本地包入口保留原有隐式导入约定，也遵循 `pub` 可见性。
- **环是错误**（`T0443` `ImportCycle`）。菱形导入（A 导入 B 和 C，B、C 都导入 D）
  是合法的：D 只展开一次。

**程序入口：`main`。** 一个程序从 `main` 开始。它的形参只有两类：**能力**（`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`），或者 `args: List<Text>`（至多一个）。顺序随意——运行时按**类型**把真实能力递进来，不按位置数（`count_lines` 的定义见 §3.5.7）：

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

五条规矩：

- **`args` 不含程序名。** `list_get(args, 0)` 就是用户给的第一个参数；程序名不是这个程序的输入。
- **返回类型只有两种**：`Unit`，或者 `Result<Unit, E>`（`E` 任意）。形参既不是能力也不是 `List<Text>`、或者返回类型是别的，报 `T0463` `MainSignature`。
- **退出码是三个互不相同的数**：`Unit` 或 `Ok` → **0**；`Err(e)` → 把 `e` 渲染到 stderr（就是那个值本身，和测试报告用的是同一套结构渲染，`AppError.Io(IoError.NotFound("x"))` 原样出现），接着打印 thesis 函数栈（`调用` 一行 + 每帧的文件:行与函数名），进程以 **1** 退出；运行时陷阱 → **70**（§3.5.6）。
- **程序的外部界面全在签名里**：能碰什么看能力形参，会怎么失败看 `E`，shell 拿到哪个数看返回类型。
- **只有入口函数受这套规则约束。** 库里叫 `main` 的普通函数照旧是普通函数。

`thesis run 文件.ths a.txt b` 把文件之后的参数原样交给 `args`（以 `--` 开头的参数仍会被 `thesis` 自己的选项拦下，第一版接受这个限制）；`thesis build` 出来的可执行文件，参数由 shell 直接给。

---

## 3.5 实现现状（1.13、2.1、2.2）

这一节是「现在到底能写什么」的唯一清单。每条都用一段能被 `check` 验证的代码给出。

### 3.5.1 泛型函数与泛型枚举

类型参数由实参推出来，也可以写成 `::<类型…>` 显式给出。

```thesis
fn identity<T>(x: T) -> T
  intent "泛型函数：类型参数由实参推出来。"
  example identity(1) => 1
  example identity::<Text>("a") => "a"
  otherwise → x

enum Box<T>
  Value(value: T)
  Empty
```

### 3.5.2 记录、递归类型、Float

单变体枚举就是记录，可以直接取字段；递归字段自动装箱；`Float` 是 IEEE binary64，和 `Int` 之间只有显式转换。

```thesis
enum Point
  Make(x: Int, y: Int)

enum Tree
  Leaf(value: Int)
  Branch(left: Tree, right: Tree)

fn sum(t: Tree) -> Int
  intent "递归枚举：递归字段自动装箱，释放沿拥有边迭代进行。"
  example sum(Tree.Leaf(2)) => 2
  otherwise → match t
    Tree.Leaf(value) → value
    Tree.Branch(left, right) → sum(left) + sum(right)

fn origin() -> Int
  intent "单变体枚举可以像记录一样取字段。"
  example origin() => 0
  let p = Point.Make(0, 0)
  otherwise → p.x

fn half(x: Float) -> Float
  intent "Float 与 Int 之间不做隐式转换。"
  example half(3.0) => 1.5
  otherwise → x / 2.0
```

### 3.5.3 集合是值

`List` / `Map` / `Set` 每次更新都返回新的值；只有声明它的 `let` 能改它；`Map` 按插入顺序遍历。

```thesis
fn add(xs: List<Int>, n: Int) -> List<Int>
  intent "集合是值：更新返回新值。"
  example add([1], 2) => [1, 2]
  otherwise → list_append(xs, n)

fn total(m: Map<Text, Int>) -> Int
  intent "Map 按插入顺序遍历，循环里改的是本轮的名字。"
  let s = 0
  for k, v in m
    s = s + v
  otherwise → s
```

### 3.5.4 trait 与 impl（4.3 解冻）

**解冻于工作包 4.3**（此前按 §2 冻结）。本节是它的规格；范围见文末「明确不做」。

```thesis
trait Size
  fn size(self: Self) -> Int

impl Size for Int
  fn size(self: Int) -> Int
    intent "整数的大小就是它自己。"
    example size(4) => 4
    otherwise → self

fn measure<T: Size>(x: T) -> Int
  intent "约束要求实参类型实现 trait。"
  example measure(7) => 7
  otherwise → Size.size(x)
```

**静态分发，没有运行期查表。** 泛型函数 `measure<T: Size>` 在实例化时
就确定了调哪一份 `impl`；生成的目标码里没有 vtable、没有类型标签、没有
间接跳转。这就是「零成本」的含义，也是 `spawn` 之外本项目不加动态派发
的原因。

**分发点是接收者，不是 trait 名字。** 调用写成 `Trait.method(接收者, 其余
实参…)`。第一实参的**静态类型**决定选哪一份 `impl`；它必须正是某个
`impl Trait for X` 里的 `X`，不做子类型上溯，也没有隐式转换。

**`Self` 只能出现在 trait 声明里。** trait 里第一个形参必须写成
`self: Self`——这是分发点的锚；其余形参和返回类型照常写具体类型。
`impl` 里则必须把 `Self` 换成目标类型（`self: Int`），写 `self: Self`
是错误。

**约束只约束得住声明过实现的目标。** `fn f<T: Size>(x: T)` 的每次调用，
实参的静态类型都必须在同一文件里有一份 `impl Size for …`。没有就是编译
错误，且报错要指名缺的是哪份 `impl`：

```
d4.ths:7:1: 类型 Reading 没有实现 Measure
  hint: 给 Reading 写一份 impl Measure；约束只约束得住声明过实现的目标
```

**泛型 `impl`（1.0 后新增，v1.0.0 → 下一版）。** 类型参数可以写在
`impl` 后面，一份实现覆盖所有实例：

```thesis
trait Size
  fn size(self: Self) -> Int

trait Tag
  fn tag(self: Self) -> Text

impl<T> Size for List<T>
  fn size(self: List<T>) -> Int
    intent "所有元素类型的列表都能数。"
    otherwise → len(self)

impl<T: Size> Tag for List<T>
  fn tag(self: List<T>) -> Text
    intent "元素能满足约束，列表就满足。"
    otherwise → "list"
```

规则四条：

1. **类型参数必须出现在目标类型里**（`impl<T> Size for List<T>` 可以，
   `impl<T> Size for List<Int>` 不行——`T` 推不出来，报 `T0414`）。
2. **实例化按需**：`Size.size(xs)` 里 `xs` 的静态类型定下来时，才为那个
   类型生成一份方法体。`List<Int>` 与 `List<Text>` 各一份，符号名与手写
   具体 `impl` 完全一样。
3. **同类型的具体 `impl` 优先**：`impl Size for List<Int>` 先被选中，
   泛型 `impl` 不会被实例化。
4. **重叠报错**：两条泛型 `impl` 同时匹配一个具体类型时报 `DuplicateName`，
   不按声明顺序悄悄取第一条。

泛型 `impl` 的方法**不能写 `example`**（`T0493`）：例子必须钉住一个具体
类型才能跑。把例子写到调用它的具体函数上，或者给关心类型再写一份具体
`impl`。

**兜底 `impl<T> Trait for T` 仍然拒绝。** 它会让「这个类型到底实现了什么」
依赖于文件里所有 `impl` 的集合，报错也就没法局部读；4.3 的这条结论不变。

**一个 trait 里方法名不能重复；`impl` 里也不能漏或多。** trait 声明与
`impl` 的方法集合必须逐一对上，签名（形参类型、返回类型）也必须一致。

**明确不做**（4.3 重审范围的结论）：兜底 `impl`、trait 继承/超 trait、
关联类型、默认方法体、trait 对象与动态派发。泛型 `impl` 已在 1.0 之后
补上（见上）。
编译器内建的固定派生（`derive Eq, Show`）是 6.4 加的另一种东西：
它不改 `impl` 的写法，只替你把实现写出来，见 §3.5.11。

### 3.5.5 一种写法（1.10）

空值只写 `None`；分支箭头 `→` 与 `->` 都接受，格式化器统一成 `→`；返回类型必填，没有返回值就写 `-> Unit`。

```thesis
fn pick(x: Int) -> Option<Int>
  intent "空值只有 None 一种写法；分支箭头 -> 也接受。"
  example pick(0) => None
  otherwise -> when x > 0 -> Some(x) otherwise -> None
```

### 3.5.6 诊断与陷阱（1.11、1.12、2.2）

- `intent` 点名的变体没在 `match` 里单独写，是**警告** `T0450`，不拒绝编译。
- 所有语言诊断都带行号；源码里没有英文的用户可见报错。
- 陷阱是程序缺陷，不是失败：整数除以零、内存耗尽、栈溢出、运行时内部错误，进程以 **70** 退出，stderr 前两行为 `thesis: <原因>` 与 `位置 <file>:<line>，函数 <name>`；有 thesis 函数帧时第三段是调用链：`调用 <内层> ← … ← <外层>`，随后每帧一行 `在 <file>:<line>，函数 <name>`（行号是调用点；最内层是缺陷本身；最多保留 64 帧，更多时写 `……外层还有 N 层未显示`）。调用链由运行时维护的帧表给出，不依赖调试信息，Release 下同样可用；它不进类型。
- **失败与缺陷分开，退出码也分开**：`main` 返回 `Unit` 或 `Ok` → **0**；返回 `Err(e)` → `e` 的值渲染到 stderr，进程以 **1** 退出（规则见 §3「程序入口」）；陷阱 → **70**。三个数互不相同，调用这个程序的脚本能分辨「正常」「它说不成功」「它写错了」。
- 越界和键不存在**不是**陷阱（它们是 `None`）；整数溢出回绕，不是陷阱。
- **唯一的例外是 HTTP 服务的 handler**：带源码位置的陷阱（除以零、越界访问、栈溢出）只废掉**这一次请求**——客户端收到 500，服务继续服务下一个连接，进程不退出。运行时内部错误与内存耗尽仍然退出 70：它们可能发生在持锁或半写入的结构里，继续跑等于假装没事。被丢弃的栈帧持有的对象不会再被释放，每次隔离都会把泄漏量打到 stderr。见 [规范](specs/http-service-design.md)。

### 3.5.7 能力参数与程序入口（2.1、2.2）

碰外部世界的函数在签名里带能力参数；没有能力形参的函数是纯的，由编译器保证。

```thesis
fn count_lines(fs: Fs, path: Text) -> Result<Int, IoError>
  intent "返回文件的行数；文件不存在是错误。"
  example count_lines(fake_fs_file(fake_fs(), "a.txt", "x\ny"), "a.txt") => Ok(2)
  example count_lines(fake_fs(), "missing.txt") => Err(IoError.NotFound("missing.txt"))
  otherwise → match fs_read(fs, path)
    Result.Err(e) → Err(e)
    Result.Ok(text) → Ok(len(text_lines(text)))

fn main(out: Console) -> Unit
  intent "入口拿真的 Console；example 里的函数拿到的是假的。"
  otherwise → println(out, "capabilities ready")
```

- **基础能力**：`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`。`Net` 的 TCP 与 `Process` 的子进程操作已实现；调 C 库的 `Foreign` 见下一节。
- **能力只能从形参来，只能往下传。** 捕获进闭包、存进集合、放进枚举字段、作为返回值，都是 `T0461` `CapabilityEscapes`。
- **闭包也可以显式接收能力形参。** `Fn<Fs> -> Result<Text, IoError>` 描述调用契约，不保存一份 `Fs`；调用时必须传入能力，闭包体按自己的形参检查 I/O。这样的闭包及其纯环境可以存进列表，能力值本身仍不能被捕获或返回。
- **调用边界检查授权。** 调用用户函数或闭包时，被调用者每个直接能力形参也必须出现在调用者的签名中；`fake_foreign()` 等构造器不能替代这个要求。纯函数可以构造、返回或保存带能力参数的闭包，但执行它必须显式拥有对应能力。
- **纯函数调 I/O 内建是编译错误**（`T0462` `ImpureCall`）：`println(out, …)`、`fs_read` 这类只能在带了对应能力的函数里调。
- **例子里传假的，`main` 拿真的**：`fake_console()` / `fake_fs()` / `fake_fs_file(fs, 路径, 内容)` / `fake_env()` / `fake_clock(时刻)` 造假能力，运行时在入口处把真能力交给 `main`。
- **`main` 一般没有 `example`**：它拿的是真能力，返回值只是成败，没有可比较的东西；`check` 只给一条「没有 example」的提示。
- **入口签名与退出码见 §3「程序入口」**；违规报 `T0463` `MainSignature`。

网络资源 `Listener` / `Connection` 的创建表达式默认由本次求值作用域关闭；
实际 `let` 初值交出的资源（包括 `when` / `match` 的资源结果）提升到绑定的词法作用域，
该作用域退出时自动关闭，显式 `net_close` 仍然幂等。借用形参和别名不接管关闭责任。
资源绑定不能重新赋值（`T0475`），包括 `FileReader` / `FileWriter` 及成功支含资源的
`Result`；普通 `Result<Bytes, E>` 仍可赋值。细节与取消边界见
[资源与传输设计](specs/service-transport-design.md)。`ForeignHandle` 的 C 侧释放规则不变。

### 3.5.8 调 C 库：`extern fn`（4.1）

外部函数声明写在**程序顶层**，和 `fn` / `enum` / `const` 同级。它声明一个 C 库里的函数，
没有函数体：签名照 `fn` 写，另外带 `library`（可选，变成链接参数）和 `symbol`
（可选，缺省就是函数名）两条子句。

```thesis
extern fn strlen_len(ffi: Foreign, s: Text) -> Int
  library "msvcrt"
  symbol "strlen"

fn length_of(ffi: Foreign, s: Text) -> Int
  intent "返回字符串的字节长度；走 C 标准库的 strlen。"
  example length_of(fake_foreign(), "hello, world") => 12
  example length_of(fake_foreign(), "") => 0
  otherwise → strlen_len(ffi, s)
```

四条规矩：

- **第一个形参必须是 `Foreign` 能力**（`T0464` `ForeignFirstParam`）。调 C 库是
  「什么都可能发生」的口子，签名上要看得见。`Foreign` 和 `Fs` / `Console` 同一层：
  只能从形参来、只能往下传，捕获进闭包、存进集合、放进枚举字段、作为返回值都是
  `T0461` `CapabilityEscapes`。
- **能跨过去的类型只有 `Int`、`Float`、`Bool`、`Bytes`、`Text`**（`T0465`
  `ForeignTypeNotAllowed`）。这五种各有唯一、无歧义的 C 表示；枚举、集合、`Result`、
  `Option`、闭包、能力都不能跨界。
- **没有 `Foreign` 形参的函数里调外部函数是编译错误**（`T0466`
  `ForeignCallWithoutCapability`）。和 `println` 要 `Console` 是同一条思路：
  没有能力形参的函数是纯的，它的例子一定可重放。
- **`library` 子句找不到对应的库时报 `T0467`** `ForeignLibraryNotFound`，
  并点名缺的是哪个库。

`Foreign` 形参**不传给 C**——C 函数不认识能力，它只是授权标记。`Text` / `Bytes` 跨过去
是 `const char*`（指向托管值的字节，只在调用期间有效）；要长度就在 thesis 侧把长度作为
单独的 `Int` 形参传。完整的类型映射与边界见 [cpp/docs/ffi.md](cpp/docs/ffi.md)。

#### 3.5.8.1 不透明句柄：`ForeignHandle`

C 库经常交给你一个不透明指针（`FILE*`、`sqlite3*`、`gzFile`）。`ForeignHandle` 就是它：
一个机器字的不透明值，**thesis 侧不能解引用、不能比较、不能打印**，只能拿住并原样传回 C。

```thesis
extern fn fh_dup(ffi: Foreign, s: Text) -> ForeignHandle
  library "msvcrt"
  symbol "_strdup"

extern fn fh_strlen(ffi: Foreign, h: ForeignHandle) -> Int
  library "msvcrt"
  symbol "strlen"

extern fn fh_free(ffi: Foreign, h: ForeignHandle) -> Unit
  library "msvcrt"
  symbol "free"

fn handle_round_trip(ffi: Foreign, s: Text) -> Int
  intent "把 C 侧分配的字符串句柄传回去量长度，再释放；返回字节长度。"
  example handle_round_trip(fake_foreign(), "hello") => 5
  let h = fh_dup(ffi, s)
  let n = fh_strlen(ffi, h)
  fh_free(ffi, h)
  otherwise → n
```

四条规矩：

- **只能裸着出现**：`let` 绑定、普通函数的最外层形参/返回类型、`extern fn` 的实参或返回。
  放进 `List` / `Map` / `Set`、`Option` / `Result`、枚举/记录字段、闭包捕获、顶层
  `const`、泛型实参都是 `T0480` `ForeignHandleMisplaced`。
- **签名里有句柄就必须有 `Foreign` 形参**（`T0479` `ForeignHandleNeedsForeign`），
  和调外部函数的规则一致：碰 C 对象的函数不是纯函数。
- **释放由 C 侧负责**：用 `extern fn` 调 `free` / `destroy`，签名写成返回 `Unit`；
  不写就是泄漏，语言不自动释放、也不检测。句柄不参与引用计数。
- **比较报 `T0411`，打印报 `T0481`**：身份不是 thesis 的值；要判断「是不是同一个
  对象」，让 C 侧返回 `Int` 编号或 `Bool`。设计稿见
  [specs/foreign-handle-design.md](specs/foreign-handle-design.md)。


### 3.5.9 数值：`Decimal`、`BigInt`、`FloatArray`（7.4）

`Int` 是 64 位、溢出回绕；`Float` 是 IEEE binary64；在这之上有三个更专的类型：

- **`Decimal`**：scale 固定 4 位的十进制小数。`0.1 + 0.2` 正好是 `0.3`，
  `19.99 * 3` 正好是 `59.97`。**没有字面量**，用 `decimal_from_text` 构造；
  **没有隐式转换**（和 `Int` / `Float` 混用是 `T0411`）；除法**向零截断**，
  四舍五入是显式的 `decimal_round`。表示唯一 ⇒ 能做 `Map` 的键。
- **`BigInt`**：任意精度整数，永不溢出。四则是**函数**（`bigint_add` 等）
  不是运算符 —— 分配和可能的失败要看得见；除零是**值**
  （`Err(BigIntError.DivideByZero)`），不是陷阱。
- **`FloatArray`**：连续的裸 `double`，值语义（`xs = floatarray_set(xs, i, v)`）。
  元素是 `Float`，所以**不能**做 `Map` 的键。

```thesis
enum BigIntError
  DivideByZero

fn decimal_exact() -> Bool
  intent "Decimal 的加法是精确的：0.1 加 0.2 正好是 0.3。"
  example decimal_exact() => true
  let tenth = decimal_from_text("0.1")
  let fifth = decimal_from_text("0.2")
  let third = decimal_from_text("0.3")
  otherwise → decimal_sum_is(tenth, fifth, third)

fn decimal_sum_is(left: Option<Decimal>, right: Option<Decimal>, expected: Option<Decimal>) -> Bool
  intent "把三个 Option 都解开再比。"
  example decimal_sum_is(decimal_from_text("1"), decimal_from_text("2"), decimal_from_text("3")) => true
  otherwise → match left
    Option.Some(first) → match right
      Option.Some(second) → match expected
        Option.Some(want) → first + second == want
        Option.None → false
      Option.None → false
    Option.None → false

fn big_power(exponent: Int) -> Text
  intent "2 的幂超过 64 位之后 Int 会回绕，BigInt 不会。"
  example big_power(100) => "1267650600228229401496703205376"
  let value = bigint_from_int(1)
  let two = bigint_from_int(2)
  let step = 0
  while step < exponent
    value = bigint_mul(value, two)
    step = step + 1
  otherwise → text_from_bigint(value)

fn array_sum() -> Float
  intent "FloatArray 是连续的 double，求和不经过引用计数。"
  example array_sum() => 3.5
  let values = floatarray_from_list([1.0, 2.5])
  otherwise → floatarray_sum(values)
```

现行规则见[数值文档](cpp/docs/numeric.md)。

矩阵运算目前只有**纯 thesis 的参考实现**（[examples/matrix.ths](examples/matrix.ths)）。
4.1 的 `extern fn` 已经合入，所以接 BLAS 只剩两件事：一台装了 BLAS 的机器，
以及一个把 `FloatArray` 的布局和 `cblas_dgemm` 的列主序缓冲区对上的适配层
（形状与接入计划见[数值设计稿](specs/numeric-design.md) §5）。

### 3.5.10 单文件脚本：`#!dep`（7.2）

一个 `.ths` 文件可以直接跑，依赖写在**文件头部的注释**里：

```thesis-sketch
#!dep https://github.com/kxpw/thesis-textkit rev=3f2a1c0e5b7d9f2a4c6e8b0d2f4a6c8e0b2d4f6a hash=sha256:08bc0fa5e0fe299794f35c5f726f326e34bbb7c1174c982162c8c82f9a312042

fn main(out: Console) -> Unit
  intent "算一下：half(9) + triple(4)。"
  otherwise → println(out, text_from_int(half(9) + triple(4)))
```

```
$ thesis run tool.ths
16
```

- **`#!dep` 是注释，不是新语法。** 词法层对 `#` 的处理就是「吃到行尾」，
  所以这门语言的文法一个字节都没改 —— 脚本仍然是「`main` 加函数」，
  没有顶层语句，也没有第二种程序形态。
- **形状是定死的**：`#!dep <git 地址> rev=<40 位小写十六进制> hash=sha256:<64 位小写十六进制> [as <键名>]`。
  `rev` 和 `hash` 都必填（包有 `thesis add` 回写，脚本头没有生成器）。
- **它只在「头部区」里有效**：从第一行起、到第一个不是注释也不是空行的行为止。
  写在 `fn` 之后报 `T0473` —— 依赖清单得能一眼看完。
- **依赖的公开名字直接可用**，不需要为它写 `import`。这和 `thesis.toml` 项目的
  本地依赖是同一条规则；`as` 只用来区分撞名的键，不是导入别名。
- **第二次运行不联网**：依赖按内容哈希存在 `.thesis/packages/<hash>/` 里
  （和包管理同一套），命中时重新算一遍哈希核对。`--offline` 的语义与
  `thesis fetch --offline` 一致：没命中就报 `T0471`，不偷偷联网。

现行规则见[脚本文档](cpp/docs/scripts.md)；理由在
[设计稿](specs/single-file-script-design.md)。这一版**不做** shebang 执行、
多文件脚本、版本求解。

### 3.5.11 派生：`enum T derive Eq, Show, Json`（6.4）

枚举声明行的末尾可以写 `derive`，让编译器按结构把实现写出来：

```thesis
enum Point derive Eq, Show, Json
  Make(x: Int, y: Int)

fn same(a: Point, b: Point) -> Bool
  intent "派生的 Eq 与 == 逐项相同。"
  example same(Point.Make(1, 2), Point.Make(1, 2)) => true
  example same(Point.Make(1, 2), Point.Make(1, 3)) => false
  otherwise → Eq.equal(a, b)

fn point_json(p: Point) -> Text
  intent "派生 Json 编码：变体名是键，字段按声明顺序、无空格。"
  example point_json(Point.Make(1, 2)) => "\{\"Make\":\{\"x\":1,\"y\":2\}\}"
  otherwise → Json.encode(p)

fn point_from_json(t: Text) -> Result<Point, JsonDecodeError>
  intent "派生 Json 解码：变体键、字段名和字段类型都要严格匹配。"
  example point_from_json("\{ \"Make\": \{ \"x\": 1, \"y\": 2 \} \}") => Ok(Point.Make(1, 2))
  otherwise → json_decode::<Point>(t)
```

- **语法位置**：`enum 名字 [类型参数] derive Eq, Show, Json`，整句在同一行；`derive`
  列表按书写顺序、大小写敏感。块里只列变体，写在那儿会报 `T0478`。
- **只有编译器内建的固定几样**：`Eq`（结构相等）、`Show`（显示文本）、`Json`
  （JSON 编解码）。没有自定义派生，也没有字段级配置。`Json` 生成普通 trait 方法
  `Json.encode(self) -> Text`；解码没有接收者，走内建
  `json_decode::<T>(text) -> Result<T, JsonDecodeError>`。两者都只支持**非泛型具名枚举**；
  任意 JSON 值（`Json.Null` / `Json.Object` 这类）仍由
  [examples/json.ths](examples/json.ths) 的用户级库处理。
- **生成的是普通 trait 实现**：编译器补上 `trait Eq { fn equal(self: Self,
  other: Self) -> Bool }` 与对应 `impl`，`Show` / `Json` 同理（`show(self: Self) ->
  Text`、`encode(self: Self) -> Text`）。分发规则和手写 `impl` 完全一样，是静态分发；
  `fn f<T: Eq>` 这种约束也认派生出来的实现。手写同名 `trait Eq` / `Show` / `Json`
  与派生冲突（保留名）。
- **语义借用现成路径**：`Eq.equal` 走 `==` 用的同一个结构相等 helper；
  `Show.show` 走 `example` 报告用的同一个渲染器，所以结果和报告里的值逐字相同；
  `Json.encode` 的格式固定（不输出空格、按声明顺序），编码结果是确定的，可以写进
  `example`。解码失败是 `Result.Err(JsonDecodeError.…)`，不是陷阱。
- **前提**：只能派生非泛型枚举；每个变体的每个字段都要满足该派生——`Eq`
  要求字段可比较（闭包、`FloatArray` 不行），`Show` 要求字段可显示（能力不行），
  `Json` 要求字段可编码（`FloatArray`、闭包、能力不行）。递归枚举可以派生，
  自引用字段按结构递归比较/打印/编码。违反时是 `T0478`，诊断点名
  `变体.字段 -> 原因` 并给改法。

### 3.5.12 元组（1.0 之后新增）

```thesis
fn divmod(a: Int, b: Int) -> (Int, Int)
  intent "一次返回商和余数。"
  example divmod(7, 2) => (3, 1)
  otherwise → (a / b, a % b)

fn remainder(a: Int, b: Int) -> Int
  intent "只要余数：解构之后丢掉商。"
  example remainder(7, 2) => 1
  let (_, r) = divmod(a, b)
  otherwise → r
```

四条规则：

1. **`(a, b)` 是元组，`(a)` 只是括号，`()` 是 `Unit`。** 语法层就能分开：
   只有出现逗号才是元组。所以没有「一元组」这种形状。
2. **类型写成 `(Int, Text)`**，位置就是语义。要字段名就声明一个单变体枚举
   （记录，§3.5.2），不要用元组装两三个以上的字段。
3. **`let (a, b) = 值` 按位置解构**，写在函数体的分支之前（和别的 `let`
   一样）。名字可以写 `_` 表示不用；右边的静态类型必须是字段数相同的元组，
   对不上报 `T0414`。
4. **相等按字段逐个比**。含闭包、资源句柄、C 句柄的元组不能比较（`T0411`）。
   `Float` 字段沿用 `Float` 自己的精确比较，所以 `(Float, Int)` 是**可以**比的。

元组暂不能作为 `Map` 的键或 `Set` 的元素（`T0411`，还没有逐字段哈希）：
换成一个单变体枚举，或者拆成两个独立的键。

### 3.5.13 位运算（1.0 之后新增）

```thesis
fn low_byte(value: Int) -> Int
  intent "取最低的 8 位。"
  example low_byte(4660) => 52
  otherwise → int_and(value, 255)
```

六个内建，**没有运算符**：`int_and`、`int_or`、`int_xor`、`int_not`、`int_shl`、`int_shr`。
加 `& | ^ << >>` 要动优先级表和兼容条文，而位运算在库里几乎总是固定形状，
写成函数反而不必记优先级。

| 名字 | 语义 |
|---|---|
| `int_and` / `int_or` / `int_xor` | i64 按位 |
| `int_not` | 按位取反 |
| `int_shl(a, n)` | 左移；`n` 不在 0..63 给 **0** |
| `int_shr(a, n)` | **算术**右移（符号位跟着走）；越界给移光的结果 |

移位数越界**不是未定义、不陷阱**：`int_shl(1, 64)` 是 0，`int_shr(-8, 64)` 是 -1。
按位扫的时候 `n` 走到 64 是常态。

**内建名不是保留字**：用户可以定义同名的 `fn int_or(...)`，那时用户那个优先。

### 3.5.14 定宽类型（1.0 之后新增）

`I8` `U8` `I32` `U32` `I64` `U64` `F32`。`Int`（i64）与 `Float`（binary64）保留原名，
所以 `I64` 与 `Int` **不是**同一个类型，值域相同而已。

```thesis
fn wrap() -> Int
  intent "200 + 100 在 U8 里回绕成 44。"
  example wrap() => 44
  otherwise → match u8_from_int(200)
    Option.None → -1
    Option.Some(a) → match u8_from_int(100)
      Option.None → -1
      Option.Some(b) → int_from_u8(a + b)
```

三条规则：

1. **没有隐式转换。** 每个类型有 `X_from_int` / `int_from_x`（`F32` 是
   `f32_from_float` / `float_from_f32`）。**收窄会查范围**，越界给 `None`：
   `u8_from_int(300)` 是 `None`，不截断。`I64`、`F32` 这种同宽或扩展方向直接给值。
   `int_from_u64` 也返回 `Option<Int>` —— `U64` 的最大值放不进 `Int`。
2. **运算在宽度内回绕。** `U8` 的 `200 + 100` 是 `44`；`I8` 的 `-(-128)` 是 `-128`。
   和 `Int` 的 wrapping 语义一致：溢出不是错误，也不是陷阱。发射器先把两侧扩到
   `i64`、算完再截回去，所以加减乘除只有一条实现。
3. **比较按类型的符号性**：`U8` 的 `200 > 100` 为真（有符号会被当成负数）。
   `F32` 的算术与比较同 `Float`；除以零仍然是陷阱。

两个类型之间**不能**直接运算（`U8 + I32` 报 T0411）：先显式转到同一个类型。

### 3.5.15 命名实参（1.0 之后新增）

```thesis
fn box(w: Int, h: Int, label: Text) -> Text
  intent "宽高和标签；顺序容易记反时用命名实参。"
  example box(h: 3, w: 2, label: "b") => "b 2x3"
  otherwise → label + " " + text_from_int(w) + "x" + text_from_int(h)
```

三条规则：

1. **位置实参在前，命名实参在后**。`f(1, 2, name: 3)` 合法；`f(name: 3, 1)` 由
   语法层拒绝（`T0202`）。
2. **名字必须和声明一字不差，同一个参数不能给两次**（位置一次、命名一次也算）。
   名字不存在或漏了必填参数都报 `T0413`。
3. **只能省略末尾那几个有默认值的参数**。中间空着不行 —— 默认值可能引用前面的
   参数（`fn f(a: Int, b: Int = a)`），跳过中间那个就没法在调用处补出来。

**只对本文件声明的函数成立**：内建函数与 `extern fn` 只按位置传参，它们的参数名
在 C 侧，没有「名字」这一层契约。

### 3.5.16 还没做

### 3.5.15 命名实参（1.0 之后新增）

```thesis
fn box(w: Int, h: Int, label: Text) -> Text
  intent "宽高和标签；顺序容易记反时用命名实参。"
  example box(h: 3, w: 2, label: "b") => "b 2x3"
  otherwise → label + " " + text_from_int(w) + "x" + text_from_int(h)
```

三条规则：

1. **位置实参在前，命名实参在后**。`f(1, 2, name: 3)` 合法；`f(name: 3, 1)` 由
   语法层拒绝（`T0202`）。
2. **名字必须和声明一字不差，同一个参数不能给两次**（位置一次、命名一次也算）。
   名字不存在或漏了必填参数都报 `T0413`。
3. **只能省略末尾那几个有默认值的参数**。中间空着不行 —— 默认值可能引用前面的
   参数（`fn f(a: Int, b: Int = a)`），跳过中间那个就没法在调用处补出来。

**只对本文件声明的函数成立**：内建函数与 `extern fn` 只按位置传参，它们的参数名
在 C 侧，没有「名字」这一层契约。

### 3.5.16 还没做

这些写法**不在当前语法里**，但写出来不会得到「看不懂的 token」——诊断会写出码和替代写法：

| 写法 | 码 | 替代写法 |
|---|---|---|
| `if` / `else` | `T0205` | `when 条件 → 结果`，末尾 `otherwise → …` |
| `return` | `T0205` | 把值写在命中分支的 `→` 后面 |
| `null` / `nil` | `T0205` | `Option<T>`，`Some(值)` / `None` |
| `try` / `catch` / `throw` | `T0205` | `Result<T, E>`，用 `match` 拆 |
| `var` / `mut` | `T0205` | `let`（本来就可赋值）或 `const` |
| `class` / `struct` | `T0205` | 单变体 `enum` 当记录 |
| `async` / `await` | `T0205` | 直接调用；并发在路线图里 |
| `select` / `type` / `where` | `T0206` | 换一个名字，这些词留给后面的语法 |
| `match` 条件支（`Shape.Circle(r) when r > 10 → …`） | `T0202` | 条件写在分支体里：`Shape.Circle(r) → when r > 10 → …` |

`match` 条件支为什么不做：带条件的支**不算覆盖**那个变体，穷尽性检查只能降级成
「可能漏支」——「漏支必报」是这门语言的第一条保证，换一个排版偏好不划算。

循环也不产生值（`let x = for …` 报 `T0446`）：找到就返回要写成「先 `let` 存住，
跳出后读」，或者用递归。`return` 同样不在语法里。

### 3.5.17 `namespace` 声明

模块给自己起名，导入方不必再写 `as`：

```thesis
namespace acme.math

pub fn half(n: Int) -> Int
  intent "把整数折半，向下取整。"
  example half(9) => 4
  otherwise → n / 2
```

导入 `lib/math` 之后，调用处写 `math.half(9)`——前缀来自模块自己，不来自导入方。

| 导入方写法 | 名字怎么进作用域 |
|---|---|
| `import lib/math` | 前缀 `math`（模块声明的最后一段） |
| `import lib/math as m` | `as` 优先：`m.half(9)` |
| `import lib/math (half)` | 选择导入一律平铺：`half(9)` |

三条位置规则：只能出现在文件顶层；写在所有 `fn` / `enum` / `const` / `extern fn` /
`trait` / `impl` 之前（`import` 可以在它上面）；一个文件最多一条。违反报 `T0494`。
两个被导入模块的最后一段同名时报 `T0442`，提示给其中一个加 `as`。

完整理由（为什么取最后一段、为什么不自动按目录推导、为什么选择导入不套前缀）
见 [specs/namespace-design.md](specs/namespace-design.md)。

## 4. 类型与错误

### 4.1 签名是全的

参数、返回值、错误类型一个都不能省。默认值写在参数上，推断只发生在函数体内。

```text
fn parse_age(input: Text) -> Result<Int, ParseError>
```

### 4.2 错误是具名类型

错误不能是字符串，不能是整数，必须是一个有名字的类型——通常是枚举：

```text
enum QueryError
  InvalidLimit(value: Int)
  UserSuspended(user: UserId)
  Db(cause: DbError)
```

具名错误带来两件事：调用方可以对**具体分支**做处理；编译器可以在 `when` 里检查你漏了哪个分支。

变体可以带字段，字段就是它携带的数据：

```thesis
enum Request
  Get(path: Text)
  Put(path: Text)
  Stop
```

不带字段的变体在机器码里就是一个编号；带字段的是「编号 + 字段」。这也是语言里第一个需要内存布局的类型——`Request.Get("/")` 和 `Request.Stop` 在同一个形参位置上是同宽的值。

文档历史状态说明：早期 v0.1 没有 `match`；现在带字段的变体可以在匹配分支中解构。### 3.5.15 命名实参（1.0 之后新增）

```thesis
fn box(w: Int, h: Int, label: Text) -> Text
  intent "宽高和标签；顺序容易记反时用命名实参。"
  example box(h: 3, w: 2, label: "b") => "b 2x3"
  otherwise → label + " " + text_from_int(w) + "x" + text_from_int(h)
```

三条规则：

1. **位置实参在前，命名实参在后**。`f(1, 2, name: 3)` 合法；`f(name: 3, 1)` 由
   语法层拒绝（`T0202`）。
2. **名字必须和声明一字不差，同一个参数不能给两次**（位置一次、命名一次也算）。
   名字不存在或漏了必填参数都报 `T0413`。
3. **只能省略末尾那几个有默认值的参数**。中间空着不行 —— 默认值可能引用前面的
   参数（`fn f(a: Int, b: Int = a)`），跳过中间那个就没法在调用处补出来。

**只对本文件声明的函数成立**：内建函数与 `extern fn` 只按位置传参，它们的参数名
在 C 侧，没有「名字」这一层契约。

### 3.5.16 还没做常驻 ORC JIT 的 IPC 身份校验与输出契约未完成，CLI 已禁用宿主入口。

### 4.3 没有异常

没有 `throw`，没有 `try/catch`，没有「可能抛出」的隐藏标注。一个函数会不会失败，只看它的返回类型。

### 4.4 传播是显式的

**语言没有 `?`。** 失败怎么传，是 `match` 里写出来的一支：

```thesis
enum Failure
  Missing

fn checked(n: Int) -> Result<Int, Failure>

  intent "正数原样返回，其余是失败。"
  example checked(3) => Ok(3)

  when n > 0 → Ok(n)
  otherwise  → Err(Failure.Missing)

fn sum(a: Int, b: Int) -> Result<Int, Failure>

  intent "两步都可能失败；第二步在第一步的成功支里拆开。"
  example sum(1, 2) => Ok(3)
  example sum(0, 2) => Err(Failure.Missing)

  otherwise → match checked(a)
    Result.Err(e) → Err(e)
    Result.Ok(x)  → match checked(b)
      Result.Err(e2) → Err(e2)
      Result.Ok(y)   → Ok(x + y)
```

- `Result.Ok(v)` / `Result.Err(e)` 两支都要写（或者用 `otherwise` 收尾），漏了是 `T0431`。
  `Option` 同理：`Option.Some(v)` / `Option.None`。
- `match` 可以嵌套：分支的结果本身可以是另一个 `match`。两层以上就该把后半段抽成一个函数——
  那个函数有自己的 `intent` 和 `example`。
- `Result` 不能用 `==` 比（`T0411`），只能拆。
- 成功那一支可以是任何类型（`Result<List<Text>, QueryError>`、`Result<Option<Int>, E>`、`Result<Unit, E>`）；
  失败那一支必须是 `enum`（`T0402`），可以带字段——§4.2 的 `QueryError` 就是这么用的。
  可运行的样例见 [examples/result_payloads.ths](examples/result_payloads.ths)。

为什么不要 `?`：它从表达式中间返回，把一条失败出口藏在一个字符里；而且它是「同一件事的第二种写法」。
取舍与代价见 [ROADMAP.md](ROADMAP.md) §2.2。

读取的写法与上面一致，失败同样是值：

```thesis
enum LoadError
  InvalidLimit(value: Int)

fn load(user: Text, limit: Int) -> Result<List<Text>, LoadError>
  intent "读会话；底层错误统一折叠成 LoadError。"
  example load("alice", 0) => Err(LoadError.InvalidLimit(0))
  when limit < 1 → Err(LoadError.InvalidLimit(limit))
  otherwise → Ok(["s1"])
```

---

## 5. 控制流

### 5.1 一张表

```text
when 条件₁ → 结果₁
when 条件₂ → 结果₂
otherwise  → 兜底
```

- 顺序匹配，第一条命中的生效；
- `otherwise` 必填，编译器不推断「还有没有别的可能」；
- 每个 `→` 右侧是一个表达式，不是一个块。

### 5.2 对齐

三个以上 `when` 时，格式化器把 `→` 对齐成一列。视觉上它像一张表，读起来也像。

### 5.3 逐轮推进：`while` 与 `for`

选结果用表，推进状态用循环。循环是**语句**：它出现在 `otherwise` 之前的那一段里，不产生值。

```thesis
fn sum_to(n: Int) -> Int
  intent "从 1 一直加到 n。"
  example sum_to(3) => 6
  let total = 0
  let i = 1
  while i <= n
    total = total + i
    i = i + 1
  otherwise → total
```

```thesis
fn sum_range(n: Int) -> Int
  intent "0 加到 n-1。"
  example sum_range(4) => 6
  let total = 0
  for i in 0..n
    total = total + i
  otherwise → total
```

- **`while` 的条件必须是 `Bool`**（`T0448`）。数字不做真值：`while n` 是类型错，不是「非零即真」。
- **`for 名字 in 起点..终点`** 的两端必须是 `Int`（`T0449`）。**起点含、终点不含**：`for i in 0..n` 走 `0 … n-1`，和常见语言的 `0 ≤ i < n` 一致。
- 起点和终点**在进循环前只求值一次**：在体里改 `n` 不会让循环多走一轮。
- **`for item in items`** 按列表顺序遍历，元素类型必须已知；空列表参数不执行循环体，裸 `for item in []` 无法推断元素类型。
- 循环体是一层新的作用域：体里 `let` 的名字出了这一层就消失，每轮重新绑定。
- **循环变量不可赋值**：改它不会让循环多走一轮，只会让体里的下标和实际位置对不上。要跟着变就另起一个 `let` 下标。

#### `break` 与 `continue`

- 两者都只作用于**最近的一层**循环；嵌套时内层的 `break` 不影响外层。
- `break` **不带值**：循环不是表达式，没有「跳出并返回 X」这回事。
- `continue` 跳过本轮剩下的语句，直接进入下一轮。`for` 里它跳到「加一」那一步，而不是跳到条件 —— 否则循环变量永远不动，变成死循环。
- `break` / `continue` 之后同一层的语句是死码，不报错（和分支里已经结束的那一支一样）。
- 写在循环外面 → `T0447`。

#### 循环不能当值用

`let x = while … …` 是语法错（`T0446`）。循环只把名字往前推，不给一个结果：

```text
let total = 0
for i in 0..n
  total = total + i
otherwise → total
```

### 5.4 不做的事

没有 `if/else` 链，没有三元运算符，没有 `switch` 落空。要**从几个结果里挑一个**，就写表；要**逐轮推进一个状态**，就写循环。这两件事不要用同一种写法凑。

---

## 6. 工具链约束

语言的一半在编译器里，另一半在工具里。以下是硬性规则，不是建议：

| 规则 | 表现 |
|---|---|
| `intent` 必填且非空 | 缺失 → 编译错误，不是警告 |
| `example` 编译进测试 | `thesis test` 直接跑，不需要另写测试文件 |
| 签名变更 → 例子失效 | 改了类型或参数，旧例子编译不过，必须同步 |
| 体内重复标注 | 警告，并给出「删掉它」的修复建议 |
| 格式化器不重排 `intent` | 自然语言原样保留，包括换行 |
| 诊断信息引用 `intent` | 报错时把当前函数的那句话带出来，帮助定位语境 |
| 每条报错有稳定 ID | `error[T0101]`。文案可以重写，ID 不改——`thesis codes` 是清单，`thesis explain T0101` 就是那条规则的正文 |
| 错误分支检查 | `when` 未覆盖的 `Result` 分支 → 编译错误（`thesis check` 打开；`test`/`run` 为了兼容旧样例默认不查） |
| `const` 也能写在分支之前 | `const` 一次绑定、不能赋值（`T0429`）；写在分支之后报 `T0430`；初值必须是编译期常量，注解写了就得对（`T0426`）。顶层 `const` 整份文件可见，内层同名遮蔽 |
| `let` 只在分支之前 | 写在分支里 → 语法错误。名字整条函数体可见，不与形参重名（`T0301`），初值不能是 `Unit`（`T0421`） |
| 赋值只改已有名字 | 只能改 `let` 建立的名字（`T0425`），类型不能变（`T0426`），形参、捕获值和 `const` 不可赋值（`T0427` / `T0429`）。裸表达式不能独占一行（`T0428`） |
| 闭包按值捕获 | `\|a: Int\| → …` 捡起身外名字的当时的值，不是指针。参数不许和外层重名（`T0301`），不许写默认值（`T0422`），类型 `Fn<…> -> R` 必须写全（`T0423`） |

---

## 7. 非目标

明确不做，是为了让上面六条站得住：

- **不做宏系统** —— 语法一旦可编程，就没法保证「读一遍能懂」。
- **不做继承** —— 组合已经够用；继承会把「这个函数到底做了什么」藏到父类里。
- **不做隐式转换** —— 类型必须看得见。
- **不追求最短语法** —— 不为了少敲几个字符牺牲扫读。
- **不做多种「正确写法」** —— 一个函数体只有一种排列方式，减少争论。

---

## 8. 与 Rust / Python / Go 的关系

| 语言 | 借了什么 | 没借什么 |
|---|---|---|
| **Rust** | `Result`/`Ok`/`Err` 的错误建模、显式类型、无异常 | 所有权与生命周期——它们让签名变长，和「阅读优先」冲突。**注意**：thesis 不做 GC 并不需要它们，因为 thesis 没有引用（见 [memory-design.md](memory-design.md)） |
| **Python** | 可执行的例子（doctest 的传统）、自然语言的可读性 | 动态类型、异常作为主控制流 |
| **Go** | 显式错误返回、克制的语法、工具链统一 | 冗长的 `if err != nil`——用 `when` 表替代 |

一句话：**Rust 的错误模型，Python 的可读性，Go 的克制**，再加上一件它们都没有的东西——把意图写进语法。

这张表说的是**语言设计**借了什么，不是实现用什么写的。实现换过三次（JavaScript → Rust → C++），
每一次都由同一份诊断快照验收；取舍的理由在 [INTERPRETER.md](INTERPRETER.md) §3。

---

## 9. 未定问题

诚实列出来，这些还没有答案：

1. **`Option` 已实现；`?` 已删除。** Option 使用显式存在标签及带类型负载，`Some(value)` 构造值；`None`/`none` 从参数、返回、注解或另一分支推导类型。`match` 支持 `Option.Some(x)` / `Option.None` 和 `Result.Ok(v)` / `Result.Err(e)`，都要求穷尽。`?` 曾经实现过，2026-11-11 删除：回到 [design-rulings.md](design-rulings.md) §1 最初的否决，理由与代价见 [ROADMAP.md](ROADMAP.md) §2.2。详见 [Option 文档](cpp/docs/option.md)。
2. **`let` 能不能改**：已确定可以（v0.3）。可变绑定一旦存在，「这个名字在各分支里
   是不是同一个值」就得重新回答——答案是：分支之前按顺序改，分支里只读。
   **分支里不做赋值**，而且这不是「还没来得及做」，是决定不做：函数体是一张「条件 → 结果」
   的表，赋值跨分支延续会破坏它——`otherwise` 那一行单独读就不再完整，因为它的结果
   取决于前面执行了哪几行。真的需要「按条件算一个值」时，正确的出口是**`when` 表达式**
   （见第 9 条），而不是在分支里改名字。
   `const` 收掉了这条的另一半：想要「声明一次、之后不变」的名字就用 `const`，
   所以不必再引入 `let mut` / `var` 这类显式的可变标记——默认可写、`const` 显式不可写，
   两种意图都有写法了。两个关键字的分工与作用域规则见 [const-design.md](const-design.md)。
3. **异步**：`async`/`await` 是语法还是普通函数？暂不引入。
3. **副作用与 `example`**：已由能力参数回答（2.1）。碰外部世界的函数在签名里带能力，例子传假的（`fake_console()`、`fake_fs()`）；没有能力形参的函数由编译器保证是纯的，所以例子一定可重放。见 §3.5.7。
4. **模块系统**：`pub` 可见性、选择导入、alias 命名空间、文件级 `namespace` 声明（§3.5.17）都已落地；向上路径（`../`）在**包里**可用（根是 `thesis.toml` 所在目录），单文件脚本没有工作区，`..` 仍越界。下一步只剩跨包工作区（一个 `thesis.toml` 之外的同级包）。
5. **性能模型**：已决定——**不做 GC，也不引进所有权/生命周期，回收用引用计数**。
   理由：语言里没有、也不打算有引用（`&`），所以没有别名，计数就是权威；被记账的只有
   `Text`、列表缓冲、闭包 env、集合对象四种值，签名一个字不改。已知边界：1.8 的值语义让集合
   不能包含自己，语言层没有别名环（早先「自环图会泄漏（`graph_connect(g, 1, 1)`）」的例子随 1.8
   删除 `Graph` 一起作废）；运行时没有环检测，但 1.4 的按类型释放已覆盖 `Text`、列表、聚合字段、
   闭包环境与临时值。完整论证、否决「纯值语义」的证据、落地顺序见 [memory-design.md](memory-design.md)。
   现状：`Text`、列表缓冲、闭包环境、集合对象都由引用计数在最后一个持有者处释放（1.4 / 1.8）。
   **仍有被有意推迟的到期项**，它们不是当前的 bug：真正会咬人的触发点是**自举**（在一个进程里反复编译）
   和**集合嵌套**（§0.5.4 / §3.5.1）。
6. 列表支持 `len`、安全下标 `list_get`、不可变追加 `list_append`，以及 `for item in items` 遍历；集合只保留 `Map`、`Set` 两种——1.8 已删除栈、队列、双端队列、链表、有序搜索树和有向图。API、类型限制与内存生命周期见 [集合 API](cpp/docs/collections.md)。
   越界的表示已经定下：`list_get` 返回 `Option<T>`（1.9 去哨兵），不是 `Result`、也不是陷阱。
   `for i in 0..len(xs)` 能写，`for k, v in m` 也能遍历 `Map`。
7. **循环还缺什么**：`for x in xs` 已经能直接遍历列表（规则见 §5.3），不再只能数整数区间；
   `break` 不带值，所以「找到就返回」要绕一下，先 `let` 存住再在 `otherwise` 里读；
   没有 `loop`（无条件循环），因为「条件永远为真」通常说明该换个写法。
7. **`intent` 的语言**：允许任意自然语言，但工具链（拼写、翻译、检索）怎么处理多语言？
8. **闭包能捕获什么**：现在只能捕获作用域里的局部值，不能捕获函数名，也不能递归
   （闭包体内看不到自己）。要不要放开？放开就意味着函数名也得有值形态，那是另一件事。
9. **`match` 能不能当 `when` 用**：`match` 现在只看编号，`when` 只看 `Bool`。
   要不要允许 `match` 里写条件支？那会让「这一支为什么命中」有两种解释。

---

## 10. 一页总结

```
意图   → 必须写在函数的第一行，编译器检查它存在
例子   → 写在函数旁边，参与编译与测试
名字   → 中间结果用 let 命名，写在分支之前；需要时按顺序改它的值
算法   → 没给全参数的算法用 |…| → … 包成值，按值捕获
类型   → 签名全写，体内不写
错误   → 是值，是具名类型，是签名的一部分
分支   → 是一张表，末尾必须有 otherwise
拆变体 → 只能在 match 里拆，每一支写全名
文本   → 插值用 {…}，拼接写 +；要字面花括号就 \{ \}
跨行   → 括号里换行是空白，括号外换行就是新的一行
列表   → [1, 2, 3]，元素同构，个数不进类型
模块   → import 相对文件，pub 控制导出，as 建立命名空间
入口   → main 的形参只有能力和 args，返回 Unit 或 Result；退出码 0 / 1 / 70
读者   → 是主要用户，写的人排第二
```

这几条互相约束：想加一个语法糖，先回答它让哪一条变弱了。
