# thesis 一页说明（给模型）

## 0. 这是什么

- thesis 是静态类型、编译到 LLVM 的语言；源文件后缀 `.ths`，注释用 `#`。
- 每个函数必须写一行自然语言 `intent`（非空），以及至少一条 `example 调用 => 期望值`；example 就是规格，`thesis test` 直接执行它们。
- 错误是值：没有异常，也没有 `?`；会失败就把返回类型写成 `Result<T, E>`，`E` 必须是具名 `enum`，用 `match` 逐支拆开。
- 碰外部世界的函数在签名里带能力参数（`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`，以及调 C 库的 `Foreign`；`Net` 是阻塞 IPv4 TCP，`Process` 起子进程）；没有能力形参的函数由编译器保证是纯的，example 一定可重放。
- 签名必须写全；函数体是一张「条件 → 结果」的表，最后一条 `otherwise` 收尾。

## 1. 最小完整程序

```thesis
# 一个纯函数，一个入口。
fn double(n: Int) -> Int
  intent "返回 n 的两倍。"
  example double(3) => 6
  otherwise → n * 2

fn main(out: Console) -> Unit
  intent "入口拿真的 Console。"
  otherwise → println(out, text_from_int(double(21)))
```

## 2. 语法要点

### 函数

- `intent`、`example`、`let`/`const`、赋值都写在分支之前；每个 `fn` 都要 `-> 类型`，无返回写 `-> Unit`。
- 分支写 `when 条件 → 结果`，条件必须是 `Bool`，末尾 `otherwise → 结果`。`->` 也接受，但格式化器统一成 `→`。
- 常见结构只有两种：选结果用表，推进状态用循环。没有 `if/else`，没有三元，没有 `return`。

```thesis
fn grade(score: Int) -> Text
  intent "分数等级。"
  example grade(95) => "A"
  example grade(55) => "F"
  when score >= 90 → "A"
  when score >= 60 → "P"
  otherwise → "F"
```

### 类型

```text
Int（64 位有符号） Float（IEEE binary64） Bool Text Unit（写作 ()） Bytes Path
List<T> Map<K, V> Set<T> Option<T> Result<T, E> Fn<参数类型…> -> 返回类型
```

不做隐式转换：`Int` 与 `Float` 之间要显式 `float_from_int` / `int_from_float`；数字进文本用 `text_from_int`。文本按码点算长度，`len` 只接受 List 和集合；`Result` 不能用 `==` 比，只能 `match`。

### Result / Option / match

```thesis
enum DivError
  Zero

fn safe_div(a: Int, b: Int) -> Result<Int, DivError>
  intent "a 除以 b；除以零是具名错误。"
  example safe_div(10, 2) => Ok(5)
  example safe_div(1, 0) => Err(DivError.Zero)
  when b == 0 → Err(DivError.Zero)
  otherwise → Ok(a / b)

fn describe(x: Option<Int>) -> Text
  intent "有值说值，没有就说 empty。"
  example describe(Some(1)) => "1"
  example describe(None) => "empty"
  otherwise → match x
    Option.Some(v) → text_from_int(v)
    Option.None → "empty"
```

- 表达式里空值只写 `None`，有值写 `Some(v)`；`match` 模式里写全名 `Option.Some(v)`、`Option.None`、`Result.Ok(v)`、`Result.Err(e)`。
- `match` 每一支都要写、或者用 `otherwise` 收尾；漏一支是编译错误。同一变体不能写两次。

### 循环

```thesis
fn sum_upto(n: Int) -> Int
  intent "0 到 n-1 的和。"
  example sum_upto(4) => 6
  let total = 0
  for i in 0..n
    total = total + i
  otherwise → total

fn digits(n: Int) -> Int
  intent "十进制位数；0 是一位。"
  example digits(0) => 1
  example digits(1234) => 4
  let x = n
  let count = 1
  while x >= 10
    x = x / 10
    count = count + 1
  otherwise → count
```

- `for i in 起点..终点`：含起点、不含终点，两端必须是 `Int`。
- `while 条件`：条件必须是 `Bool`，数字不做真值。循环是语句，不能放在要值的位置；`break`/`continue` 只作用于最近一层循环，`break` 不带值。
- 循环体里 `let` 的名字每轮重新绑定；循环变量不能赋值。要在循环里跟着变就另起一个 `let` 下标或名字。

### 集合是值

```thesis
fn add_one(xs: List<Int>) -> List<Int>
  intent "更新返回新列表，不改原值。"
  example add_one([1]) => [1, 2]
  otherwise → list_append(xs, 1)

fn add_tag(m: Map<Text, Int>) -> Int
  intent "Map 更新写成赋值；按键读取是 Option。"
  example add_tag(map_new("a", 1)) => 2
  let next = map_put(m, "a", 2)
  otherwise → match map_get(next, "a")
    Option.Some(v) → v
    Option.None → 0
```

- 读：`len`、`list_get`（越界 `None`）、`map_get`/`map_has`、`set_has`。改：`list_append`/`list_set`、`map_put`/`map_remove`、`set_add`/`set_remove`。
- 「修改」返回新值，只能写在赋值右边或绑定初值里；写在条件、实参等位置是编译错误。
- `Map`、`Set` 按插入顺序遍历；`Map` 键和 `Set` 元素不能是 `Float`。

### 记录与递归枚举

```thesis
enum Point
  Make(x: Int, y: Int)

enum Tree
  Leaf(value: Int)
  Branch(left: Tree, right: Tree)

fn point_x(p: Point) -> Int
  intent "单变体枚举当记录用，直接取字段。"
  example point_x(Point.Make(2, 3)) => 2
  otherwise → p.x

fn size(t: Tree) -> Int
  intent "树的节点总数。"
  example size(Tree.Leaf(1)) => 1
  example size(Tree.Branch(Tree.Leaf(1), Tree.Leaf(2))) => 3
  otherwise → match t
    Tree.Leaf(_) → 1
    Tree.Branch(l, r) → 1 + size(l) + size(r)
```

- 数据用 `enum` 声明；只有一个变体时可以直接 `p.x` 取字段，多变体必须 `match` 拆，`x.field` 是编译错误。
- 递归字段自动装箱，不用写指针或 `Box`；类型必须有有限构造基底（要有 `Leaf`、`Empty`、`None`、空列表这类终止分支）。

### 能力与入口

```thesis
fn line_count(fs: Fs, path: Text) -> Result<Int, IoError>
  intent "文件的行数；不存在是具名错误。"
  example line_count(fake_fs_file(fake_fs(), "a.txt", "x\ny"), "a.txt") => Ok(2)
  example line_count(fake_fs(), "missing.txt") => Err(IoError.NotFound("missing.txt"))
  otherwise → match fs_read(fs, path)
    Result.Err(e) → Err(e)
    Result.Ok(text) → Ok(len(text_lines(text)))

fn main(out: Console) -> Unit
  intent "入口拿真能力；例子里传的是假能力。"
  otherwise → println(out, "ready")
```

- 七种能力：`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`、`Foreign`（都已可用；网络是阻塞 IPv4 TCP，子进程跑完一次性读回，`Foreign` 是 `extern fn` 的授权）。
- 能力只能从形参来、再往下传；捕获进闭包、放进集合或枚举字段、当返回值都是编译错误。
- 纯函数里调 `println`/`fs_read`/`env_get` 这类内建是编译错误。假能力：`fake_console()`、`fake_fs()`、`fake_fs_file(fs, 路径, 内容)`、`fake_env()`、`fake_clock(时刻)`。
- `main` 的形参只能是能力，或至多一个 `args: List<Text>`（不含程序名）；返回 `Unit` 或 `Result<Unit, E>`。退出码：`Unit`/`Ok` 是 0，`Err` 是 1，陷阱是 70。

### 模块

```thesis
import lib/math

fn scaled(n: Int) -> Int
  intent "导入的名字和本文件里写的没有区别。"
  example scaled(9) => 40
  otherwise → half(n) * SCALE
```

路径相对当前文件、不带 `.ths`，没有搜索路径。一个文件里出现任意 `pub` 声明就只导出带 `pub` 的；`import lib/math as m` 用 `m.gcd()` 消歧；环是错误。

## 3. 模型最容易犯的错

```text
if / else / return / switch   →  when → … 的表；要返回就把值写在那条分支的 → 后面
var x = 1                     →  let x = 1（let 本来就能改）；不变的用 const
null / nil                    →  Option<T>：有值 Some(v)，无值 None
try / catch / throw           →  没有异常；失败是 Result<T, enum>，用 match 拆
f(x)?                         →  没有 ?；在每个失败支里显式写 Err(e)
1 + 1.0                       →  Int 和 Float 不隐式转换：float_from_int(1) + 1.0
"{n}"（n 是 Int）             →  插值只收 Text："n={text_from_int(n)}"
x.radius（多变体枚举）        →  match x { Shape.Circle(r) → … }
let / 赋值写在 when 后面      →  所有 let、const、赋值都在分支之前
example 里调别的函数          →  example 必须调用它挂着的那个函数
给 const 重新赋值             →  const 一次绑定；要改就用 let
Result<Int, Text>             →  错误类型必须是 enum：Result<Int, MyError>
把能力存进 List / 返回出去    →  只往下传；要传行为就传纯闭包
```

## 4. 常见诊断

1. `T0205` 别的语言的习惯写法。`if`、`else`、`return`、`var`、`mut`、`null`、`nil`、`try`、`catch`、`throw`、`class`、`struct`、`async`、`await` 在 thesis 里没有。改：按提示改写，`return` 是把值写在分支的 `→` 后。
2. `T0206` 保留字。`spawn`、`select`、`type`、`where` 留给以后。改：换名字。
3. `T0302` 缺 `intent`。每个 `fn` 必须有一句非空 `intent`。改：在函数体第一行补上。
4. `T0304` 缺 `otherwise`。`when` 链必须以 `otherwise` 收尾。改：补一条；「不该发生」用 `Result` 表示。
5. `T0402` Result 的错误类型不是具名类型。`Result<T, E>` 的 `E` 必须是 `enum`，不能是 `Text` 或 `Int`。改：声明 `enum MyError`，需要原因就给变体加字段。
6. `T0413` 参数个数不对。没有可变参数，也没有命名参数；`Ok`/`Err` 各带一个载荷。改：按签名补齐或删减。
7. `T0411` 运算符类型不符。`Int` 与 `Float` 混算、`Result` 之间用 `==` 都会报。改：显式转换；`Result` 改用 `match`。
8. `T0437` 插值里不是 `Text`。`{…}` 只接受 `Text`。改：先 `text_from_int(n)` 再插值。
9. `T0455` example 期望值类型不符。右边按左边这次具体调用的返回类型检查，不做隐式转换。改：把期望值改成该返回类型的值。
10. `T0462` 纯函数里调用外部世界的内建。没有 `Console`/`Fs`/`Env` 形参就不能调 `println`/`fs_read`/`env_get`。改：加能力形参并往下传。

同一族：`T0461` 能力逃逸（能力进闭包、集合、枚举或返回值）；`T0463` `main` 签名不合规；`T0429` 给 `const` 赋值；`T0446` 循环放在要值的位置。诊断文案可用 `thesis explain <码>` 查原文。

## 5. 命令

```text
thesis check <文件或目录>      只做检查：词法 / 语法 / 规则 / 类型，就是 L7 的判据
thesis test  <文件或目录>      跑文件里全部 example（含泛型与 impl 的方法）
thesis run   <文件> [参数…]    编译并执行 main；文件之后的参数原样进 args
thesis build <文件>            构建项目到 build/
thesis emit  <文件>            打印生成的 LLVM IR
thesis format <文件>           格式化到 stdout；--check 只判断是否符合
thesis codes                   列出全部诊断码
thesis explain <码>            讲清一条诊断码，例如 thesis explain T0101
```

选项：`--error-format=human|short|json` 控制诊断格式；`test` 加 `--leak-check` 会逐例核对对象数和字节数回到基线。
