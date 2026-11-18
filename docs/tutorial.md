# thesis 入门：从零到一个能跑的程序

这一页按「第一次拿到仓库」的顺序走：怎么构建、第一个程序、`intent` 与 `example`、
分支与 `match`、`Result`、集合、文件读写、JSON、测试与 workbench、单文件脚本与依赖。
每个 ` ```thesis ` 块都是**完整文件**：仓库的 `docs_blocks` 测试会把它们逐块抽出来跑
`thesis check`，所以这一页里的代码不会和编译器脱节。

> 语言规格以 [LANGUAGE.md](../LANGUAGE.md) 为准。这一页只讲怎么用；「为什么这么设计」在
> [LANGUAGE.md](../LANGUAGE.md) 和 [INTERPRETER.md](../INTERPRETER.md)。

## 0. 现在的安装状态

目前**没有安装包，也没有预编译发行版**。`thesis` 是仓库里构建出来的一个可执行文件：

- 构建需要 **MSVC Build Tools**（C++ 工作负载）和 **LLVM ≥ 21 的预编译包**
  （开发用的是 23.1.5，MSVC ABI、静态库）。工具链细节见 [cpp/README.md](../cpp/README.md) §1。
- 构建产物是 `cpp/build/bin/thesis.exe`，静态链了 LLVM，约 65 MB。
- 没有 `thesis install`。要用就把它所在目录加进 `PATH`，或者写全路径。
- `check` / `format` / `emit` / `tokens` / `ast` / `docs` 不需要 LLVM 运行时；
  `test` / `build` 要调 `clang` 链接；`run` 默认走进程内 JIT（见 §3）。
  `clang` 在 `PATH` 上，或者用 `THESIS_LLVM_BIN` 指向 `<LLVM 包>/bin`。
- 开发和验收都在 Windows + MSVC 上做。Linux/macOS 没有在 CI 里跑过，不承诺。

## 1. 构建

把 LLVM 预编译包解压到仓库的 `.llvm/` 下（这个目录在 `.gitignore` 里）：

```bash
# 在仓库根目录
mkdir -p .llvm
tar -xf clang+llvm-23.1.5-x86_64-pc-windows-msvc.tar.xz -C .llvm

cd cpp
./build.cmd                 # 配置 + 编译库、thesis 和测试目标
./build/bin/thesis.exe check ../examples
```

`build.cmd` 会自己找 `.llvm/clang+llvm-*`；也可以显式给 `LLVM_ROOT`：

```powershell
$env:LLVM_ROOT = "F:\thesis-lang\.llvm\clang+llvm-23.1.5-x86_64-pc-windows-msvc"
cd cpp
.\build.cmd
```

构建完先跑一遍仓库自带的例子，确认工具链是通的：

```bash
cd cpp
./build/bin/thesis.exe test ../examples/greet.ths
```

后面的命令都假设 `thesis` 在 `PATH` 上；没有的话把 `thesis` 换成
`cpp/build/bin/thesis.exe`（Windows）或对应的绝对路径。

## 2. 第一个程序

新建 `hello.ths`：

```thesis
fn main(out: Console) -> Unit
  intent "在控制台打印一行问候。"
  example main(fake_console()) => ()
  otherwise → println(out, "hello, thesis")
```

两个命令：

```bash
thesis check hello.ths     # 只做检查：词法、语法、规则、类型
thesis run hello.ths       # 编译并执行 main
```

```text
$ thesis check hello.ths
ok    hello.ths

1 个文件通过

$ thesis run hello.ths
hello, thesis
```

要点：

- 程序入口固定叫 `main`。它的形参只能是**能力**（`Console`、`Fs`、`Env`、`Clock`、
  `Net`、`Process`）或者 `args: List<Text>`（至多一个），返回 `Unit` 或
  `Result<Unit, E>`。
- 碰外部世界的能力必须出现在签名里。`println` 要 `Console`，所以 `main` 收一个
  `out: Console`；运行时按类型把真实的控制台递进来。
- 函数体最后一条是 `otherwise → 表达式`。没有隐式返回，也没有 `return` 关键字。
- `main` 也应有 `intent` 和 `example`。上面的 `example main(fake_console()) => ()`
  让 `thesis test` 能在假控制台上重放它；没有 example 只会警告，不会编译失败。
- `thesis run` 默认用进程内 JIT，不写 `.obj`、不调链接器。要一个真正的可执行文件用
  `thesis run --aot hello.ths` 或 `thesis build .`（§11）。

## 3. `intent` 与 `example`：规格写在函数旁边

thesis 的函数体开头必须有两样东西：`intent`（一句话说明这个函数做什么）和至少一个
`example`（这次调用的期望结果）。`intent` 不参与类型检查，但**必填且不能为空**；
`example` 会被真的执行，期望值按结构相等比较。

```thesis
fn greet(name: Text) -> Text
  intent "返回一行问候。"
  example greet("world") => "hello, world"
  example greet("thesis") => "hello, thesis"
  otherwise → "hello, " + name
```

```bash
thesis test greet.ths
```

```text
greet.ths
  fn greet
    ok    greet("world") => "hello, world"
    ok    greet("thesis") => "hello, thesis"

2 个例子通过
```

这是 thesis 和「注释 + 另写测试」最不一样的地方：

- `example` 是编译单元的一部分，`thesis check` 会检查期望值的**类型**；
- `thesis test` 会真的跑每一条，打印 `ok` / `FAIL`；
- 失败的期望值会带上函数的 `intent`，读的人不用回去翻实现；
- 期望值必须是**可折叠的常量表达式**：写 `greet("world")` 可以，写一个要读文件的调用不行。
  能力函数在 example 里传 `fake_*`（§8）。

`intent` 写成三引号字符串可以跨行：

```text
intent """
把一行文本按空格切开，连续空格算一个分隔符，
首尾空格忽略。
"""
```

## 4. `when` / `otherwise` 与 `match`

`when` 是带条件的表，从上往下选第一条成立的；`otherwise` 收底，**必须存在**。
`match` 用来拆开枚举的变体，**必须穷尽**（或者用 `_` 收底）。

```thesis
enum Shape
  Circle(radius: Int)
  Rect(w: Int, h: Int)

fn area(shape: Shape) -> Int
  intent "圆的面积按 3 倍半径平方算，方的按长乘宽。"
  example area(Shape.Circle(2)) => 12
  example area(Shape.Rect(3, 4)) => 12
  otherwise → match shape
    Shape.Circle(radius) → radius * radius * 3
    Shape.Rect(w, h) → w * h
```

要点：

- 枚举变体可以带字段；单变体枚举可以直接读字段（记录），多变体必须 `match` 拆。
- `match` 漏一支是编译错误；模式里用 `_` 占位。
- `when` 也能出现在值的位置上：`when x > 0 → "positive" otherwise → "negative"`。
- 多个条件用 `and` / `or` / `not`，不是 `&&` / `||`。
- 分支体是一个表达式；`let`、`for`、`while` 这些语句写在分支**之前**。

## 5. `Result`：错误是值，不是异常

函数可能失败时，返回类型写成 `Result<T, E>`，`E` 必须是具名的枚举（不能拿 `Text`
当错误）。没有异常，也没有 `?` 运算符。

```thesis
enum DivError
  DivideByZero
  Negative

fn safe_div(a: Int, b: Int) -> Result<Int, DivError>
  intent "整数除法；零和负数各是一种失败，不抛异常。"
  example safe_div(6, 3) => Ok(2)
  example safe_div(1, 0) => Err(DivError.DivideByZero)
  example safe_div(1, (-2)) => Err(DivError.Negative)
  when b == 0 → Err(DivError.DivideByZero)
  when a < 0 or b < 0 → Err(DivError.Negative)
  otherwise → Ok(a / b)
```

调用方用 `match` 拆两支，不能把 `Result<Int, E>` 当 `Int` 用：

```text
let value = match safe_div(6, 3)
  Result.Ok(number) → number
  Result.Err(_) → 0
```

`Option<T>` 是「可能没有值」，不是 `Result` 的特例：读取越界、键不存在都返回
`Option`，用 `Option.Some(x)` / `Option.None` 拆。语言里没有 `null` / `nil`。
`Ok`、`Err`、`Some`、`None` / `none` 是语言级构造器，不是标准库函数。

## 6. `List` / `Map` / `Set`：集合是值

只有三种集合：`List<T>`、`Map<K, V>`、`Set<T>`。它们都是**值**：每次「修改」返回
新值，写回必须显式赋值。

```thesis
fn answer() -> Int
  intent "列表越界是 None；字典更新显式重新赋值。"
  example answer() => 41
  let xs = list_append([10, 20], 30)
  let m: Map<Text, Int> = map_new()
  m = map_put(m, "answer", 21)
  let second = match list_get(xs, 1)
    Option.Some(value) → value
    Option.None → 0
  let value = match map_get(m, "answer")
    Option.Some(found) → found
    Option.None → 0
  otherwise → second + value
```

读与写：

| 类型 | 读 | 写（返回新值） |
|---|---|---|
| `List<T>` | `len(xs)`、`list_get(xs, i) -> Option<T>` | `list_append(xs, v)`、`list_set(xs, i, v)` |
| `Map<K, V>` | `len(m)`、`map_get(m, k) -> Option<V>`、`map_has(m, k)` | `map_put(m, k, v)`、`map_remove(m, k)` |
| `Set<T>` | `len(s)`、`set_has(s, v)` | `set_add(s, v)`、`set_remove(s, v)` |

- 更新只能出现在**赋值右侧、绑定初值或分支体**里。`map_put(m, "a", 1)` 直接当参数
  传会报错；写成 `m = map_put(m, "a", 1)`。
- `Map` / `Set` 按插入顺序遍历；`for k, v in m` 同时绑定键和值。
- 写回时如果这个值是唯一持有者，编译器原地修改；共享时分离一次（写时复制）。
  所以循环里追加不会变成二次方。
- `==` 按内容比较枚举字段、`List`、`Option`、`Result`、`Map`、`Set`。
- `Int` 是 64 位、溢出回绕；`Float` 是 IEEE binary64，只通过显式转换函数互转。

## 7. 文件读写：`Fs` 能力

文件操作也走能力参数。函数签名里写 `fs: Fs`，调用方决定给真实文件系统还是假实现。
example 里用 `fake_fs()` / `fake_fs_file(...)`，所以测试不碰磁盘、可重放。

```thesis
fn save_and_load(fs: Fs) -> Result<Text, IoError>
  intent "写进去再读出来，内容不变。"
  example save_and_load(fake_fs()) => Ok("hello")
  otherwise → match fs_write(fs, "a.txt", "hello")
    Result.Err(e) → Err(e)
    Result.Ok(_) → fs_read(fs, "a.txt")
```

常见函数：

| 函数 | 说明 |
|---|---|
| `fs_read(fs, path)` | 读整个文件为 `Text`，非法 UTF-8 是 `Err` |
| `fs_write(fs, path, text)` | 覆盖写 |
| `fs_append(fs, path, text)` | 追加，不存在则创建 |
| `fs_exists(fs, path)` | 存在吗（本身不会失败，返回 `Bool`） |
| `fs_list(fs, dir)` | 目录里的文件名，按字节序 |
| `fs_remove(fs, path)` / `fs_mkdir(fs, path)` | 删除 / 建目录 |

一个真正读文件的 `main`：

```text
fn main(out: Console, fs: Fs) -> Result<Unit, IoError>
  intent "把第一个参数指向的文件原样打印；读失败就把错误返回给 shell。"
  otherwise → match fs_read(fs, "README.md")
    Result.Ok(text) → Ok(println(out, text))
    Result.Err(e) → Err(e)
```

`Env`、`Clock`、`Process` 同样按参数传（`Process` 给 `run_process` 跑子进程）。
`Net` 只有类型名，**还没有实现**：写出来会得到「还没有实现」的诊断，而不是
「不认识的名字」。

## 8. JSON：解析与打印

仓库里的 [examples/json.ths](../examples/json.ths) 是一个完整的 JSON 解析器 + 打印器，
用 thesis 自己写，142 条 example：

```bash
thesis test examples/json.ths
```

```text
...
142 个例子通过
```

它同时是「库只能单文件」这条现状的例子：模块只要有一个函数的返回类型是
`Result<_, 内建错误枚举>`，`import` 它就会撞上已知的后端缺陷
（`没有布局的枚举 TextError`，见 [PHASE-7.5](../specs/verifications/PHASE-7.5.md) §1.3）。
所以 `json.ths`、`tabular.ths` 这类文件目前只能自己当示例跑，不能被别的程序
`import`。在这个缺陷修好之前，教程里能编译的 JSON 块是一个缩减版：同样的枚举形状、
同样的 `match` 拆法，完整解析交给 `json.ths`。

```thesis
enum Json
  Null
  Boolean(value: Bool)
  Number(value: Float)
  String(value: Text)

fn describe(value: Json) -> Text
  intent "按 JSON 的类型给一句话；完整解析器见 examples/json.ths。"
  example describe(Json.Null) => "null"
  example describe(Json.Boolean(true)) => "true"
  example describe(Json.String("hi")) => "string: hi"
  otherwise → match value
    Json.Null → "null"
    Json.Boolean(b) → when b → "true" otherwise → "false"
    Json.Number(_) → "number"
    Json.String(s) → "string: " + s
```

`examples/json.ths` 的公开入口是：

```text
json_parse(source: Text) -> Result<Json, JsonError>
render(value: Json) -> Text
```

解析器按字节扫描，`Json.Object` 的字段是 `Map<Text, Json>`（插入顺序），越界和
非法输入是 `JsonError` 的具体变体（`UnexpectedEnd`、`UnexpectedChar(at, found)` 等），
不是异常。设计说明见文件头注释和 [PHASE-2.6](../specs/verifications/PHASE-2.6.md)。

## 9. `thesis test` 与 workbench

`thesis test` 可以接文件、目录，或整个 `examples/`：

```bash
thesis test hello.ths
thesis test examples/
thesis test --leak-check examples/     # 逐例检查对象数和请求字节数回到基线
```

输出按文件、函数分组；最后一行是总数。失败时打印期望、实际、函数 `intent` 和位置，
退出码非 0，可以直接进 CI。

写代码时用 `thesis workbench`，它常驻、只重跑受影响的 example：

```bash
thesis workbench greet.ths
```

```text
[workbench] 第 1 轮  首次，全跑  2 个 example  17 ms
  fn greet
    ok    greet("world") => "hello, world"
    ok    greet("thesis") => "hello, thesis"
```

保存文件后只重跑改动函数及其调用者的例子。`--once` 跑一轮就退出（给脚本用），
`--json` 每轮输出一条 JSON 记录。打了一半的源码不会把进程打死，会报诊断并继续等。

试出一个新调用后，可以让工具把 example 写回源码：

```bash
thesis example add greet.ths greet 'greet("Bob")'
```

它会真的跑一次，把 `example greet("Bob") => "hello, Bob"` 插到 `intent` 下一行，
写完立即验证；不通过就不落盘。`--dry-run` 只试不写。

## 10. 单文件脚本与 `#!dep`

一个 `.ths` 文件就能跑，不需要 `thesis.toml`、不需要 `src/`：

```thesis
fn main(out: Console) -> Unit
  intent "单文件脚本：没有 thesis.toml，直接 thesis run。"
  example main(fake_console()) => ()
  otherwise → println(out, text_from_int(6 * 7))
```

```bash
thesis scripts tool.ths   # 只看脚本头的依赖在不在，不编译、不联网
thesis run tool.ths       # 编译并跑 main
```

```text
42
```

脚本的依赖写在**文件头**（从第一行到第一个不是注释也不是空行的行为止）：

```text
#!dep https://github.com/kxpw/thesis-textkit rev=<40 位小写提交号> hash=sha256:<64 位小写十六进制>
#!dep <另一个地址> rev=<…> hash=<…> as <键名>
```

- `#!dep` 是注释，文法没有为它加任何东西；
- `rev` 和 `hash` **必填**，分支名和 tag 不行——依赖必须钉死到字节；
- 依赖的公开名字直接进脚本的顶层，**不写 `import`**（有没有 `pub` 决定导出哪些名字）；
- 第二次运行不联网：按内容哈希命中 `.thesis/packages/<hash>/`，命中也会重新核对哈希；
- `thesis run --offline tool.ths` 只用缓存，没命中就报错，不会偷偷联网；
- `thesis scripts` 只读头部、不取件；它适合放在 CI 的 `run` 之前。

`rev` / `hash` 从哪来：在一个临时包目录里跑一次 `thesis add <地址>`，它会把两个值
打印出来，作者抄进脚本头。`thesis add` 不改写 `.ths` 源码。完整规则与诊断码见
[cpp/docs/scripts.md](../cpp/docs/scripts.md)。

## 11. 多文件项目与包

需要多个文件、依赖或生成 API 页时，用包目录：

```text
hello/
├── thesis.toml
└── src/
    └── main.ths
```

`thesis.toml` 最小内容：

```text
[package]
name = "hello"
edition = "2027"
```

`edition` 目前只有 `2027` 一个取值。命令：

```bash
thesis check .           # 检查整个包（含本地依赖）
thesis test .            # 跑包里的 example
thesis build .           # 产物在 build/hello.exe
thesis docs .            # 由公开函数的 intent / example 生成 API 页
thesis add <git 地址>    # 加依赖：写 thesis.toml 与 thesis.lock
thesis fetch --offline   # 按锁文件取依赖 / 核对缓存
thesis api-diff 旧目录 新目录   # 比较公开签名与 example，破坏性变更退出 1
```

本地依赖写在 `[dependencies]`，`path = "../lib"` 这种形式；远程依赖由 `thesis add`
解析到提交、算内容哈希、写进锁文件。没有远程 registry，也没有版本求解。细节见
[cpp/docs/packages.md](../cpp/docs/packages.md)。

同一个仓库里的文件可以用相对路径 `import`：

```thesis
import lib/math

fn combined() -> Int
  intent "调用导入文件里的 half。"
  example combined() => 4
  otherwise → half(9)
```

`import lib/math` 读同目录的 `lib/math.ths`；也支持 `import lib/math (half)` 选择导入
和 `import lib/math as m` 命名空间。有 `pub` 的文件只导出 `pub` 声明，一个 `pub`
都没有就全部导出。

## 12. 接下来

- 标准库：[docs/stdlib/builtins.md](stdlib/builtins.md)（每个内建函数的签名、能力、例子）
  和按库生成的 [json](stdlib/json.md) / [tabular](stdlib/tabular.md) / [matrix](stdlib/matrix.md) /
  [traits](stdlib/traits.md) / [math](stdlib/math.md) 页面。
- 从 Python 过来：[from-python.md](from-python.md)；从 Go 过来：[from-go.md](from-go.md)。
- 语言规格：[LANGUAGE.md](../LANGUAGE.md)；实现笔记：[INTERPRETER.md](../INTERPRETER.md)；
  路线图与现状：[ROADMAP.md](../ROADMAP.md)。
- 诊断：`thesis codes` 列全部诊断码，`thesis explain T0101` 讲一条。

明确**还没有**的东西（别在教程里找）：并发（线程 / 异步 / 通道都没有实现，
设计稿在 [concurrency-memory-design.md](../concurrency-memory-design.md)）、
类与继承、宏、异常、`?`、动态 trait 对象、远程包 registry。
