# 从 Python 过来

这一页给的是「带着 Python 直觉第一次写 thesis 会撞到什么」。每节先给 Python 的写法，
再给 thesis 的写法，最后说清楚差异和**现在还没有的东西**。语法以
[LANGUAGE.md](../LANGUAGE.md) 为准；完整入门见 [tutorial.md](tutorial.md)。

一句话版本：thesis 保留了你熟悉的缩进、`for … in`、`[1, 2, 3]`、字符串插值，
但换掉了三样东西——**静态类型**（签名的类型必须写全）、**错误是值**（没有异常）、
**类是枚举**（没有 class / 继承 / 动态派发）。

## 1. 语法：像 Python，但不是 Python

Python：

```python
def total(xs):
    s = 0
    for x in xs:
        s += x
    return s
```

thesis：

```thesis
fn total(xs: List<Int>) -> Int
  intent "列表求和；空列表是 0。"
  example total([1, 2, 3]) => 6
  example total([]) => 0
  let sum = 0
  for x in xs
    sum = sum + x
  otherwise → sum
```

逐条对照：

| Python | thesis |
|---|---|
| `def f(x):` | `fn f(x: Int) -> Int`（类型全写） |
| 函数体第一行可以是任意语句 | 第一块必须是 `intent "…"`，第二块是至少一个 `example` |
| `return s` | 最后一条 `otherwise → 表达式`；没有 `return` |
| `if / elif / else` | `when 条件 → 值` / `otherwise → 值` |
| `x = 1` 可改类型 | `let x = 1` 可赋值，但**类型固定**；`const` 不可赋值 |
| `a and b` / `not a` | 同样是 `and` / `or` / `not`（不是 `&&` / `||`） |
| `f"hello {name}"` | `"hello {name}"`（插值只放 `Text`，不做隐式转换） |
| `# 注释` | `# 注释`（一样） |
| `if x:` 真值判断 | 条件必须是 `Bool`；数字不当代替真值 |
| `lambda x: x + 1` | `|x: Int| → x + 1`（闭包，参数和返回类型由上下文给出） |
| `None` | `None` 只属于 `Option<T>`；没有「什么都不是」的通用值 |

几条容易踩的：

- 没有 `if/else` 链，也没有三元表达式。要从几个结果里挑一个，写 `when` 表；
  要逐轮推进状态，写 `while` / `for` **语句**。`let x = while …` 是语法错误。
- 函数体里的局部绑定不写类型（`let sum = 0`），但参数、返回值、枚举字段必须写。
  体内重复标注类型是警告。
- `for i in 0..n` 是**起点含、终点不含**；`for item in xs` 按列表顺序遍历。
- 没有 `break`/`continue` 之外的循环控制；`break` / `continue` 是有的。
- 文本下标按**码点**算：`text_len("你好") == 2`，`text_slice` 的区间是左闭右开。
- 没有 `*args` / `**kwargs`；有默认参数，但仍是位置参数。

## 2. 错误处理：没有异常，没有 `try`

Python 习惯抛异常：

```python
def safe_div(a, b):
    if b == 0:
        raise ValueError("divide by zero")
    return a // b
```

thesis 把失败写进返回类型，失败原因是具名枚举：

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

调用方必须拆：

```text
let value = match safe_div(6, 3)
  Result.Ok(number) → number
  Result.Err(e) → 0
```

- 没有 `raise` / `try` / `except` / `finally`；也没有 `?` 运算符。
- 错误的类型不能是 `Text` 或 `Int`，必须是枚举；这样调用方 `match` 时是穷尽的。
- 失败和成功都是普通值，可以存进变量、放进 `List`、作为 `Result<T, E>` 返回。
- 越界和「没有这个键」**不是异常**：`list_get` / `map_get` 返回 `Option<T>`，
  用 `Option.Some(x)` / `Option.None` 拆。语言里没有 `None` 通配值。
- 陷阱（整数除以零、栈溢出、断言失败）不是可捕获的失败：进程以退出码 70 结束，
  stderr 前两行给出原因和位置。程序缺陷不该被 `except` 吞掉。

## 3. 集合与值语义：Python 的别名在这里不成立

Python 的 list / dict 是引用：

```python
xs = [1, 2]
ys = xs
ys.append(3)
print(xs)          # [1, 2, 3]：xs 也变了
```

thesis 的 `List` / `Map` / `Set` 是**值**：更新返回新值，写回用赋值：

```thesis
fn aliasing() -> Int
  intent "集合是值：更新一个名字不改变另一个。"
  example aliasing() => 2
  let xs = [1, 2]
  let alias = xs
  alias = list_append(alias, 3)
  otherwise → len(xs)
```

| Python | thesis |
|---|---|
| `xs.append(v)` 原地改 | `xs = list_append(xs, v)` 返回新值 |
| `xs[i]`，负数从尾部数 | `list_get(xs, i) -> Option<T>`，负数/越界是 `None` |
| `xs[a:b]` | `list_slice(xs, a, b)`（左闭右开） |
| `d[k] = v` | `m = map_put(m, k, v)` |
| `d.get(k)` 返回 `None` 或默认值 | `map_get(m, k) -> Option<V>`，用 `match` 给默认值 |
| `set.add(v)` | `s = set_add(s, v)` |
| `for k, v in d.items():` | `for k, v in m` |
| `sorted(xs)` / `xs.sort()` | `list_sort(xs)` / `list_sort_by(xs, |a: Int, b: Int| → …)` |
| 列表推导 / 生成器 | 没有；写 `for` + `list_append`，或 `list_slice` 等内建 |
| `map` / `filter` / `zip` / `enumerate` | 没有同名组合子；用 `for` 循环写 |

更新操作有位置限制：`map_put` / `set_add` / `list_append` 等只能出现在**赋值右侧、
绑定初值或分支体**里。`f(map_put(m, k, v))` 会报错，写成 `m = map_put(m, k, v)`
再传 `m`。这样条件里没有隐藏状态。

写时复制：`x = 操作(x, …)` 在 `x` 唯一持有时原地改，共享时分离一次；循环里追加一百万次
是线性的。集合按插入顺序遍历（`Map` / `Set`），`==` 按内容比较。

## 4. 类、记录与 trait

Python 用 class 组合数据和行为；thesis 没有 class、没有继承、也没有动态方法查找：

- **记录**：只有一个变体的枚举，可以直接读字段：

```thesis
enum Person
  Person(name: Text, age: Int)

fn birthday(p: Person) -> Person
  intent "单变体枚举当记录用，返回新记录。"
  example birthday(Person.Person("Ada", 36)) => Person.Person("Ada", 37)
  otherwise → Person.Person(p.name, p.age + 1)
```

- **多分支数据**：多个变体的枚举就是带标签的联合，必须 `match` 拆，不能假定当前分支。
- **行为**：用 trait + `impl`，但是**静态分发**：调用写成 `Trait.method(接收者, …)`，
  第一实参的静态类型决定选哪份 `impl`。没有 vtable、没有 `isinstance`、没有动态派发，
  也没有 `dyn Trait` 这种「把 trait 当类型用」的写法。
- 没有 `@property`、`@classmethod`、`@staticmethod`、装饰器、元类、猴子补丁。
- 没有 `self` 隐式参数；trait 声明里第一个形参写 `self: Self`，`impl` 里写成具体类型。

trait 的样子：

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

泛型是静态单态化；`T: A + B` 可以要求多个 trait。没有泛型 trait、关联类型、
泛型 impl、默认方法、继承。

## 5. 测试与例子：`example` 取代「另写一个 test 文件」

Python 通常这样：

```python
import pytest
from greet import greet

def test_greet():
    assert greet("world") == "hello, world"
```

thesis 把断言写在函数旁边，而且**必须有**：

```thesis
fn greet(name: Text) -> Text
  intent "返回一行问候。"
  example greet("world") => "hello, world"
  example greet("thesis") => "hello, thesis"
  otherwise → "hello, " + name
```

`thesis test greet.ths` 会真的执行每一条，打印 `ok` / `FAIL`；`thesis check` 会检查
期望值的类型。区别：

| pytest | thesis |
|---|---|
| 测试在另一个文件 | `example` 就在函数体里，属于编译单元 |
| `assert f(x) == y` 可以调任意代码 | 期望值必须是**可折叠常量**；要读文件/环境就传 `fake_*` |
| 用 fixture / mock | 能力参数 + `fake_console()` / `fake_fs()` 等 |
| `pytest -k` 选测试 | `thesis workbench` 只重跑受影响的 example |
| 没有「测试缺失」这回事 | 函数没有 `intent` / `example` 是编译错误（`main` 的 example 缺失只是警告） |
| 覆盖率工具 | 还没有 |

`thesis workbench file.ths` 常驻监听，保存后只重跑改动函数及其调用者的例子；
`thesis example add` 把试出来的调用写回源码。没有 `assert` 语句，也没有 `unittest`
风格的类。

## 6. 包管理：没有 PyPI，也没有版本求解

Python 是 `pip` + `requirements.txt` / `pyproject.toml` + PyPI。thesis 目前只有：

- 单文件脚本：依赖写在文件头 `#!dep <git 地址> rev=<40 位提交> hash=sha256:<64 位>`，
  按内容哈希缓存到 `.thesis/packages/<hash>/`，第二次运行不联网。
- 包目录：`thesis.toml`（`name` / `edition` / `version` / `entry` / `[dependencies]`）、
  `thesis.lock`、`thesis add` / `fetch` / `api-diff` / `docs`。
- 依赖是 **git 地址 + 钉死的提交 + 内容哈希**，不是版本号区间。没有远程 registry、
  没有 `pip install` 生态、没有语义化版本求解。
- 公开 API 由 `pub` 决定；一个 `pub` 都没有时按旧约定全部导出。
- `thesis docs` 由 `intent` / `example` 生成 API 页，不需要另写 Sphinx 文档。

最小包：

```text
hello/
├── thesis.toml
└── src/
    └── main.ths
```

```text
[package]
name = "hello"
edition = "2027"
```

```bash
thesis check .
thesis test .
thesis build .          # build/hello.exe
thesis docs .
```

## 7. 能力参数：副作用写在签名里

Python 的 `print`、`open`、`os.environ` 是环境里随手可用的。thesis 把外部世界变成
**显式参数**：

```thesis
fn save_and_load(fs: Fs) -> Result<Text, IoError>
  intent "写进去再读出来，内容不变。"
  example save_and_load(fake_fs()) => Ok("hello")
  otherwise → match fs_write(fs, "a.txt", "hello")
    Result.Err(e) → Err(e)
    Result.Ok(_) → fs_read(fs, "a.txt")
```

- 六种能力：`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`。前五种可用
  （`Process` 给 `run_process` 跑子进程）；`Net` 只占了名字，写出来是「还没有实现」。
- 没有能力形参的函数是纯函数，编译器保证；所以 example 一定可重放。
- 调用方决定给真实现还是假实现：测试里 `fake_console()`、`fake_fs_file(fake_fs(), …)`、
  `fake_env()`、`fake_clock(0)`、`fake_process()`；程序入口由运行时按类型递真能力。
- 这相当于把 Python 的「打补丁 / monkeypatch / mock」变成了类型系统的一部分。

`main` 的形参只能是能力或 `args: List<Text>`（至多一个），返回 `Unit` 或
`Result<Unit, E>`。没有 `sys.argv` 全局读取，参数从签名进来。

## 8. 并发现状：没有线程，也没有 async

这是最直接的缺口，不粉饰：

- 没有 `threading`、`asyncio`、`await`、生成器、通道、锁、原子操作。
- 没有 `multiprocessing` 这类标准库封装；`Process` 能力名还没实现。
- 设计稿在 [concurrency-memory-design.md](../concurrency-memory-design.md)，但**没有落地**。
- 现在能做的并行只有「起多个进程，各自跑一个 thesis 程序」——这是操作系统层面的，
  不是语言特性。

所以从 Python 带过来的 `async def` / `ThreadPoolExecutor` / `Queue` 套路，短期没有对应写法。
如果程序的核心是并发，thesis 现在不是合适的选择。

## 9. 性能与启动：只有本仓库测过的数字

不做跨语言 benchmark，也不把设计目标当结果。仓库里**实测并记录**的数字只有这些
（[workbench 设计笔记](../cpp/docs/workbench.md)）：

| 操作 | 实测 | 花在哪 |
|---|---|---|
| `thesis check` 单文件 | ≈70 ms | ≈58 ms 是进程启动，实际前端工作 ≈12 ms |
| `thesis test` 单文件 | 620–730 ms | 前端 + 出 `.obj` + `clang` 链接 + 起子进程 |
| `thesis workbench` 一轮（改函数体到新结果） | 中位数 43.5 ms | 常驻 + 进程内 JIT，不写 `.obj`、不链接 |

能说的实现事实：

- 后端是 LLVM，`-O2` 优化管线；泛型和 trait 是静态单态化 / 静态分发，没有 vtable。
- 没有追踪式 GC：引用计数 + 8 字节对象头，按类型迭代释放；集合写时复制。
  引用计数还在落地，`Text` / 闭包环境 / 迭代器状态仍有已知泄漏点
  （[INTERPRETER.md](../INTERPRETER.md) §2、[memory-design.md](../memory-design.md) §3.6）。
- `thesis run` 默认走进程内 JIT，省掉链接；`--aot` 回到「链成真二进制再起子进程」。
- 编译器 CLI 静态链了 LLVM（约 65 MB），所以进程启动约 58 ms；这是**编译器**的启动，
  不是编译出来的程序的启动。

没有与 CPython 的对照数据，也没有内存占用、吞吐、延迟的正式基准。不要拿这张表推断
「thesis 比 Python 快多少」；它只说明工具链各步的时间花在哪。

## 10. 还有哪些 Python 习惯要放下

| Python | thesis 现状 |
|---|---|
| `try` / `except` / `finally` | 没有；用 `Result` + `match` |
| `raise` | 没有；返回 `Err(...)` |
| `None` 到处传 | 没有通用空值；`Option<T>` 必须拆 |
| class / 继承 / 多态 | 没有；单变体枚举当记录，多变体枚举 + `match`，trait 静态分发 |
| 装饰器 / 元类 / 反射 / `eval` | 没有 |
| 列表推导 / 生成器 / `yield` | 没有；用循环和 `list_*` |
| 动态类型 / 鸭子类型 | 没有；签名全写，类型不隐式转换（`Int` 和 `Float` 要显式转） |
| 异常式越界 | 越界是 `None`；除零是陷阱（退出码 70） |
| `pip` / PyPI / 虚拟环境 | git 依赖 + 内容哈希；没有 registry，也没有虚拟环境概念 |
| 线程 / async / GIL | 没有并发原语 |
| `__str__` / 运算符重载 | 没有；用显式函数（`text_from_int`、`text_from_float` 等） |

能对上的是：缩进块、`for … in`、`while`、`[1, 2, 3]`、`"hello {name}"`、`#` 注释、
闭包、默认参数、`and` / `or` / `not`、以及「读起来像伪代码」的目标。

## 11. 下一步

- [tutorial.md](tutorial.md)：构建、第一个程序、`Result`、集合、文件、JSON、脚本。
- [docs/stdlib/builtins.md](stdlib/builtins.md)：每个内建函数的签名、能力和例子。
- [LANGUAGE.md](../LANGUAGE.md)：完整语法与设计原则。
- [from-go.md](from-go.md)：如果同时熟悉 Go，那一页补上了静态类型语言之间的差异。
