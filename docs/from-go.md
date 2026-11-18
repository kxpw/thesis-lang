# 从 Go 过来

这一页给的是「带着 Go 直觉第一次写 thesis 会撞到什么」。每节先给 Go 的写法，
再给 thesis 的写法，最后说清楚差异和**现在还没有的东西**。语法以
[LANGUAGE.md](../LANGUAGE.md) 为准；完整入门见 [tutorial.md](tutorial.md)。

一句话版本：thesis 和 Go 一样编译成机器码、静态类型、错误是值、不做隐式转换；
不一样的是 thesis 没有 struct / interface / 指针 / nil / 零值，也没有
goroutine 与 channel。Go 用 `if err != nil` 和 `interface{}` 手工模拟的东西，
thesis 用 `Result`、带字段的枚举和 `match` 写进类型里。

## 1. 语法：大括号换成缩进，函数头换成契约

Go：

```go
func total(xs []int) int {
	sum := 0
	for _, x := range xs {
		sum += x
	}
	return sum
}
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

| Go | thesis |
|---|---|
| `func f(x int) int { … }` | `fn f(x: Int) -> Int`（类型全写，无括号无分号） |
| doc comment + `ExampleXxx` | 函数体第一块必须是 `intent "…"`，第二块是至少一个 `example` |
| `return sum` | 最后一条 `otherwise → 表达式`；没有 `return` |
| `:=` | `let`（可赋值，类型固定）；没有 `var` |
| `if cond { } else { }` | `when 条件 → 值` / `otherwise → 值` |
| `switch` | `match`（拆枚举、必须穷尽）或 `when` 表 |
| `for i := 0; i < n; i++` | `for i in 0..n`（起点含、终点不含；循环变量不可赋值） |
| `for _, x := range xs` | `for x in xs` |
| `for i, x := range xs` | 没有这个写法；`for i in 0..len(xs)` + `list_get` |
| `for k, v := range m` | `for k, v in m`（按插入顺序，不是随机顺序） |
| `a && b` / `!a` | `and` / `or` / `not` |
| `fmt.Sprintf("%s:%d", s, n)` | `s + ":" + text_from_int(n)`；插值 `"{n}"` 只接受 `Text` |
| `strconv.Atoi` | `text_to_int(s) -> Option<Int>` |
| `len(xs)` / `append(xs, v)` | `len(xs)`（同名） / `xs = list_append(xs, v)` |
| `map[string]int{}` | `let m: Map<Text, Int> = map_new()` |
| `type X struct{ … }` | `enum X` + 单变体（见 §2） |
| `interface{}` / `any` | 没有；泛型只能通过 trait 约束做具体的事（见 §6） |
| `*T` / `&x` | 没有指针；只有 `extern fn` 的 FFI 边界用得到裸指针 |
| `defer f()` | 没有 defer；资源由引用计数释放，没有可观察的析构顺序 |

几条容易踩的：

- 缩进即块，没有分号也没有括号。`} else {` 那套换行习惯要整段改掉。
- `for i in 0..n` 的终点**不含**，和 `i < n` 一致；`0..n` 的两端在进循环前只算一次。
- 数值不隐式转换：`Int` 与 `Float` 之间要写 `float_from_int` / `int_from_float`，
  后者返回 `Option<Int>`（NaN、无穷、超界都是 `None`）。
- `Int` 是 64 位、溢出回绕；Go 的 `int` 宽度随平台。
- `Text` 按**码点**索引（`text_len("你好") == 2`），要字节用 `text_bytes` / `Bytes`。
  Go 的 `string` 是字节序列，`range` 才给 rune —— 这两套下标在这里不通用。
- 没有 `fmt` 的格式化动词。`text_from_int` / `text_from_float` 拼出文本，
  `"hello {name}"` 只能插 `Text`。

## 2. `struct` 与零值：记录是单变体枚举

Go 的 struct 有字段、有方法、有零值：

```go
type User struct {
	Name string
	Age  int
}

func Birthday(u User) User {
	u.Age++
	return u
}
```

thesis 用**单变体枚举**当记录；字段直接读，更新是造一个新值：

```thesis
enum User
  User(name: Text, age: Int)

fn birthday(user: User) -> User
  intent "返回新记录；只改一个字段也要造新值。"
  example birthday(User.User("Ada", 36)) => User.User("Ada", 37)
  otherwise → User.User(user.name, user.age + 1)
```

- **没有零值。** Go 的 `var u User` 给出 `""` 和 `0`；thesis 的每个 `let` 都必须有
  初值，记录必须把字段造齐。没有「合法但半空」的值。
- **没有字段赋值。** `user.age = 37` 不存在；改一个字段就再造一个记录。
  也没有 `u.Age++` 这种语句。
- **单变体枚举像记录**（`user.name` 可以直接读）；**多变体枚举必须 `match`**，
  不能猜当前是哪一支。Go 里用「interface + type switch / 闭包字段」模拟的和类型，
  这里是一等语法：

```thesis
enum Shape
  Circle(radius: Int)
  Rect(w: Int, h: Int)

fn area(shape: Shape) -> Int
  intent "两种形状只有拆开才知道怎么算。"
  example area(Shape.Circle(2)) => 12
  example area(Shape.Rect(3, 4)) => 12
  otherwise → match shape
    Shape.Circle(radius) → radius * radius * 3
    Shape.Rect(w, h) → w * h
```

- 分支写全名（`Shape.Circle(...)`），漏一支是编译错误；不写 `otherwise` 就必须
  每一支都点名。
- 没有嵌入（embedding），也没有方法提升。要复用就写字段，要行为就写函数或 trait。

## 3. 错误处理：`(int, error)` 换成 `Result<Int, E>`

Go：

```go
var (
	ErrDivideByZero = errors.New("divide by zero")
	ErrNegative     = errors.New("negative")
)

func safeDiv(a, b int) (int, error) {
	if b == 0 {
		return 0, ErrDivideByZero
	}
	if a < 0 || b < 0 {
		return 0, ErrNegative
	}
	return a / b, nil
}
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

调用方必须拆两支，不能把 `Result<Int, E>` 当 `Int` 用：

```text
let value = match safe_div(6, 3)
  Result.Ok(number) → number
  Result.Err(_) → 0
```

| Go | thesis |
|---|---|
| `(int, error)` 两个返回值 | `Result<Int, E>` **一个**返回值；语言里没有多返回值，也没有元组 |
| `if err != nil { return err }` | `when` / `match` 表逐支处理；`?` 运算符在 2026-11-11 被**删掉**了，写出来是语法错误 |
| `errors.New` + 包级 sentinel | 枚举变体；可以带字段（`NotFound(path)`），上下文不是拼进字符串 |
| `fmt.Errorf("…: %w", err)` | 在枚举变体里放原错误字段（`Io(cause: IoError)`），没有字符串化包装，也没有 `%w` |
| `errors.Is` / `errors.As` | `match` 穷尽拆变体；类型是静态的，不需要断言 |
| `panic` / `recover` | 没有。除零、越界、断言失败是**陷阱**：进程以退出码 70 结束，不可捕获 |
| `nil` error 表示成功 | `Ok` / `Err` 两支，不存在「空错误」 |
| `defer` 里收尾 | 没有 defer；也没有 `Close()` 这类必须记得调用的收尾 |

错误类型必须是**具名枚举**，不能是 `Text`。这条把 Go 的「错误是值」又往前推了一格：
调用方不只知道「会失败」，还知道**有哪几种失败**，少写一支编译不过。

## 4. 集合与值语义：slice 的别名和 nil map 都不存在

Go 的 slice 与 map 是引用语义，`append` 还可能共享底数组：

```go
a := []int{1, 2}
b := a
b = append(b, 3)
a[0] = 9 // b[0] 也变成 9：同一块底数组

var m map[string]int
m["a"] = 1 // panic: assignment to entry in nil map
```

thesis 的 `List` / `Map` / `Set` 是**值**：更新返回新值，写回用赋值：

```thesis
fn no_aliasing() -> Int
  intent "列表是值：改别名不改变原来的名字。"
  example no_aliasing() => 1
  let a = [1, 2]
  let b = a
  b = list_set(b, 0, 9)
  otherwise → match list_get(a, 0)
    Option.Some(value) → value
    Option.None → 0
```

`Map` 的遍历顺序也是语义的一部分：

```thesis
fn keys_in_order() -> List<Text>
  intent "Map 按插入顺序遍历；Go 的 map 顺序是随机的。"
  example keys_in_order() => ["b", "a"]
  let m: Map<Text, Int> = map_new()
  m = map_put(m, "b", 1)
  m = map_put(m, "a", 2)
  otherwise → map_keys(m)
```

| Go | thesis |
|---|---|
| `xs = append(xs, v)`（可能换底数组） | `xs = list_append(xs, v)`（返回新值，旧的还在） |
| `xs[i]`（越界 panic） | `list_get(xs, i) -> Option<T>`，越界是 `None` |
| `xs[a:b]`（共享底数组） | `list_slice(xs, a, b)`（左闭右开，返回新列表） |
| `copy(dst, src)` / `append(a, b...)` | `list_concat` / `list_slice` |
| `m[k] = v`（原地改） | `m = map_put(m, k, v)` |
| `v, ok := m[k]` | `map_get(m, k) -> Option<V>`，用 `match` 给默认值 |
| `delete(m, k)` / `len(m)` | `m = map_remove(m, k)` / `len(m)` |
| `nil` slice / `nil` map | 没有 nil；空列表写 `[]`，空 Map 写 `map_new()`（类型推不出来时加注解） |
| `make([]T, 0, n)` / `cap` | 没有容量概念；唯一持有时追加按倍增扩容，摊销 O(1) |
| `sort.Slice(xs, less)` | `list_sort(xs)` / `list_sort_by(xs, |x: Int| → key)`（稳定） |
| map 迭代顺序随机 | `Map` / `Set` 按插入顺序遍历 |
| slice / map 不能用 `==` 比较 | `==` 按**内容**比较 `List`、`Map`、`Set`、`Option`、`Result` |
| 手写 `set`（`map[T]struct{}`） | `Set<T>` + `set_new()` / `set_add` / `set_has` |

更新操作有位置限制：`list_append`、`map_put`、`set_add` 等只能出现在**赋值右侧、
绑定初值或分支体**里。`f(map_put(m, k, v))` 会报 `T0459`，写成 `m = map_put(m, k, v)`
再传 `m`。这样条件里没有隐藏状态。

写时复制：`x = 操作(x, …)` 在 `x` 唯一持有时原地改，共享时分离一次；循环里追加
一百万次是线性的。Go 里「传 slice 进去、函数里改元素、调用方看见」的写法在这里
不会发生 —— 不想要的别名没有了，想要的原地改也没有了。

## 5. 接口与 trait：都是静态分派，但写法不同

Go 的接口是值，方法调用走动态派发：

```go
type Labeler interface {
	Label() string
}

func Show(l Labeler) string {
	return l.Label()
}
```

thesis 的 trait 只做**静态分派**：方法名前面挂 trait 名，第一个实参的静态类型
决定选哪一份 `impl`：

```thesis
trait Label
  fn label(self: Self) -> Text

enum Server
  Server(host: Text, port: Int)

impl Label for Server
  fn label(self: Server) -> Text
    intent "打印用的名字。"
    example label(Server.Server("db", 5432)) => "db:5432"
    otherwise → self.host + ":" + text_from_int(self.port)

fn show<T: Label>(x: T) -> Text
  intent "约束保证 T 有一份 impl；分派在编译期定好。"
  example show(Server.Server("db", 5432)) => "db:5432"
  otherwise → Label.label(x)
```

| Go | thesis |
|---|---|
| `type Labeler interface { Label() string }` | `trait Label` + `fn label(self: Self) -> Text` |
| `l.Label()` | `Label.label(l)`（trait 名是分派点，没有接收者语法） |
| 接口值 + 动态派发 | 没有。`T: Label` 泛型或具体类型，编译期选 `impl`，没有 vtable |
| `switch v := x.(type)` / 类型断言 | `match` 枚举变体；静态类型，不需要断言 |
| 空接口 `any` | 没有。裸 `T` 什么也做不了，要操作就得加 trait 约束 |
| 嵌入接口 / 接口组合 | `T: A + B` 要求多个 trait；trait 之间没有继承 |
| 指针接收者 `func (s *Server)` | 没有指针；值语义，更新返回新值 |
| `String() string`、`fmt.Stringer` | 没有隐式接口满足；要文本就调显式函数 |
| 编译期断言 `var _ Labeler = …` | 不需要：没有 `impl` 就是编译错误，报错会指名缺哪一份 |

限制是写死的：没有泛型 `impl`、没有兜底 `impl`、没有默认方法、没有关联类型、
没有 trait 对象、没有子类型上溯。`impl` 必须为具体类型写。

## 6. 泛型：够用就好，没有 `any`

Go 的泛型带类型参数与约束接口：

```go
func Map[T, U any](xs []T, f func(T) U) []U
func Max[T cmp.Ordered](a, b T) T
```

thesis 的泛型是静态单态化，约束只能写成 trait；**没有 `any`、没有类型集、
没有泛型方法、没有泛型 impl**：

```thesis
enum Box<T>
  Value(value: T)
  Empty

fn unwrap_or<T>(box: Box<T>, fallback: T) -> T
  intent "泛型枚举；空盒子给 fallback。"
  example unwrap_or(Box::<Int>.Value(7), 0) => 7
  example unwrap_or(Box::<Int>.Empty, 9) => 9
  otherwise → match box
    Box.Value(value) → value
    Box.Empty → fallback
```

| Go | thesis |
|---|---|
| `func F[T any](x T)` | `fn f<T>(x: T)` |
| `[T cmp.Ordered]` | `T: Trait`（先给具体类型写 `impl`，再用约束） |
| `~int` / 联合约束 / 类型集 | 没有；约束就是一个或多个 trait |
| 泛型方法 `func (b Box[T]) Get()` | 没有；泛型只出现在顶层函数和枚举声明上 |
| 泛型 `impl` | 没有，`impl` 只写具体类型 |
| 单态化 | 一样是静态单态化，没有运行期类型参数 |
| `any` / `interface{}` | 没有；不存在「装进去再断言」的容器 |

函数类型可以当值用，但**必须写全**：`Fn<Int> -> Int`，闭包写成
`|x: Int| → x + 1`，按值捕获外层的名字（拿到的是当时的值，不是引用）。

## 7. 测试与 example：表驱动测试换成函数里的 `example`

Go 把测试放在另一个文件，惯例是表驱动：

```go
func TestTotal(t *testing.T) {
	cases := []struct {
		name string
		in   []int
		want int
	}{
		{"empty", nil, 0},
		{"three", []int{1, 2, 3}, 6},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			if got := total(c.in); got != c.want {
				t.Fatalf("total(%v) = %d, want %d", c.in, got, c.want)
			}
		})
	}
}
```

thesis 把断言写在函数旁边，而且**必须有**：

```thesis
fn greet(name: Text) -> Text
  intent "返回一行问候。"
  example greet("world") => "hello, world"
  example greet("thesis") => "hello, thesis"
  otherwise → "hello, " + name
```

`thesis test greet.ths` 会真的执行每一条并打印 `ok` / `FAIL`；`thesis check` 会检查
期望值的类型。

| Go | thesis |
|---|---|
| `func TestX(t *testing.T)` 另写一个文件 | `example` 就在函数体里，属于编译单元 |
| 表驱动 + `t.Run` | 多条 `example`，一行一条；失败只报那一条 |
| `t.Errorf` / 自定义断言 | 只有 `调用 => 期望`，按结构相等比较；没有断言函数 |
| `ExampleFoo` + `// Output:` | 没有单独的示例文件；`thesis docs` 由 `intent` + `example` 生成页面 |
| `go test ./...` | `thesis test .`（包目录）/ `thesis test examples/` |
| `-run` 过滤 | `thesis workbench` 只重跑改动函数及其调用者的 example |
| `func BenchmarkX(b *testing.B)` | 没有基准框架（`specs/benchmark` 是模型基准，不是微基准） |
| testify / gomock / 接口注入 | 能力参数 + `fake_console()` / `fake_fs()` / `fake_env()` / `fake_clock(0)` / `fake_process()` |
| 覆盖率工具 | 还没有 |

`thesis workbench file.ths` 常驻监听，保存后只重跑受影响的例子；`thesis example add`
把试出来的调用写回源码（写完先跑一遍，不通过不落盘）。`thesis test --leak-check`
逐例检查对象数与请求字节回到基线 —— Go 那边对应的是 `-race` / pprof 那类工具，
但这里查的是「例子有没有漏掉对象」。

## 8. 包管理：`go.mod` 的语义化版本换成钉死的提交

Go 用 module path + 语义化版本 + 代理 + 校验库：

```go
module github.com/kxpw/textkit

go 1.24

require github.com/stretchr/testify v1.9.0
```

thesis 只有「目录 + 锁文件」，依赖钉在**提交 + 内容哈希**上：

```text
myproject/
├── thesis.toml
├── thesis.lock
└── src/
    └── main.ths
```

```text
[package]
name = "github.com/kxpw/textkit"
edition = "2027"
version = "0.1.0"

[dependencies]
json  = { git = "https://github.com/kxpw/thesis-json", rev = "<40 位小写提交号>", hash = "sha256:<64 位小写十六进制>" }
shared = { path = "../shared" }
```

```bash
thesis add <git 地址>     # 解析到提交、算内容哈希、写 thesis.toml 与 thesis.lock
thesis fetch --offline    # 只用缓存，不联网
thesis api-diff 旧目录 新目录   # 公开签名或 example 变了就退出 1
```

| Go | thesis |
|---|---|
| `go.mod` + `go.sum` | `thesis.toml` + `thesis.lock` |
| 导入路径 = module path | `package.name` 是带来源的全名，但 `import` 用**相对路径**（`import lib/math`） |
| 语义化版本 + MVS 求解 | 没有版本求解；依赖钉在 40 位提交上，版本的标签只给 `api-diff` 看 |
| `GOPROXY` / 模块镜像 | 没有 registry、没有镜像；直接 git（`https://`、`file:///`、本地路径） |
| `sum.golang.org` | 内容哈希写在锁文件里，`fetch` 逐个核对；改了源码就命中不了 |
| `replace` 指令 | `path` 本地依赖（`shared = { path = "../shared" }`） |
| `go run` / `go build ./...` | `thesis run`（JIT）/ `thesis build .`（产物 `build/<name>.exe`） |
| `go vet` | `thesis api-diff` 比较两个版本的公开签名与 example |
| `internal/` 包 | 由 `pub` 决定导出；一个 `pub` 都没有时按旧约定全部导出 |
| `go generate` / build tags | 没有 |

单文件脚本可以完全跳过包：依赖写在文件头，一行一条。

```text
#!dep https://github.com/kxpw/thesis-textkit rev=<40 位小写提交号> hash=sha256:<64 位小写十六进制>
```

- 第一次运行按内容哈希取到 `.thesis/packages/<hash>/`，第二次不联网；
- `rev` 和 `hash` **必填**，分支名、tag 都不行 —— 和 Go 的 `v1.2.3` 不同，这里没有
  「同一个版本号指向不同字节」的可能；
- `thesis scripts tool.ths` 只读头部、不取件，适合放在 CI 的 `run` 之前。

## 9. 能力参数：没有 `os.Stdout` 这种全局

Go 的外部世界是环境里随手可用的：`os.Stdout`、`os.ReadFile`、`os.Getenv`、
`time.Now`、`os/exec`。thesis 把它们变成**显式形参**，类型是能力：

```thesis
fn save_and_load(fs: Fs) -> Result<Text, IoError>
  intent "写进去再读出来，内容不变。"
  example save_and_load(fake_fs()) => Ok("hello")
  otherwise → match fs_write(fs, "a.txt", "hello")
    Result.Err(e) → Err(e)
    Result.Ok(_) → fs_read(fs, "a.txt")
```

| Go | thesis |
|---|---|
| `fmt.Println` / `os.Stdout` | `out: Console` + `println(out, text)` |
| `os.ReadFile` / `os.WriteFile` | `fs: Fs` + `fs_read` / `fs_write` / `fs_append`（`fs_read_bytes` 给原始字节） |
| `os.Getenv` | `env: Env` + `env_get(env, name) -> Option<Text>` |
| `time.Now` / `time.Sleep` | `clock: Clock` + `now_seconds` / `sleep_seconds` |
| `os/exec` | `proc: Process` + `run_process(proc, command)`（走 shell，返回 `ProcessOutput`） |
| `os.Args` / `flag` | `args: List<Text>`（不含程序名）+ 手写解析；没有 `flag` 包 |
| `net/http` | `Net` 只有类型名，**没有任何函数**（6.2 未做） |
| 接口注入 + 测试替身 | `fake_console()` / `fake_fs_file(fake_fs(), "a.txt", "x")` / `fake_env_var(...)` / `fake_clock(0)` / `fake_process_result(...)` |

五种能力已经能用：`Console`、`Fs`、`Env`、`Clock`、`Process`。`Net` 与 `Foreign`
（FFI）之外没有第六种；`Foreign` 只出现在 `extern fn` 的边界上。

入口签名同样受限：

```thesis
fn main(out: Console, args: List<Text>) -> Unit
  intent "没有 os.Args：参数从签名进来。"
  example main(fake_console(), []) => ()
  otherwise → println(out, text_from_int(len(args)))
```

- `main` 的形参只能是能力，或至多一个 `args: List<Text>`；返回 `Unit` 或
  `Result<Unit, E>`。
- 退出码：`Unit` / `Ok` 是 0，`Err` 是 1，陷阱是 70。没有 `os.Exit`。
- 没有能力形参的函数是纯函数，编译器保证；所以它的 example 一定可重放。

## 10. 并发现状：没有 goroutine，也没有 channel

这是最直接的缺口，不粉饰：

- 没有 `go`、没有 `chan`、没有 `select`、没有 `sync`、没有 `context`、没有
  `sync/atomic`、没有 `errgroup`。
- 设计稿在 [concurrency-memory-design.md](../concurrency-memory-design.md)，
  `spawn` / `join` / `channel` 的形状写在
  [ROADMAP-DETAIL.md](../ROADMAP-DETAIL.md) §4.4，但那是**设计稿，不是语法**：
  现在写 `spawn` 是「不认识的名字」。
- 现在能做的并行只有两样：起多个进程，各自跑一个 thesis 程序；或者在能力函数里
  用 `run_process` 同步跑子进程（它自己会等结果，不是后台任务）。
- 设计方向是**结构化并发**：任务挂在父函数的生命周期上，父函数返回前一定结束；
  取消沿调用链传播，错误只能从 `join` 取。Go 的「goroutine 泄漏」在这个模型里
  不是「纪律问题」，而是运行时断言。这条还没有实现。
- 没有 `GOMAXPROCS`、没有 `-race`、没有 pprof。`thesis test --leak-check` 查的是
  例子结束时对象数回基线，不是数据竞争。

如果程序的核心是并发，thesis 现在不是合适的选择。

## 11. 性能与启动：只有本仓库测过的数字

仓库里**没有** thesis 与 Go 的对照基准（工作包 5.3 未做），所以这一节不比较
「谁快」，只说工具链各步的时间花在哪。数字来自
[workbench 设计笔记](../cpp/docs/workbench.md)：

| 操作 | 实测 | 花在哪 |
|---|---|---|
| `thesis check` 单文件 | ≈70 ms | ≈58 ms 是 `thesis.exe` 进程启动（静态链了 LLVM），实际前端工作 ≈12 ms |
| `thesis test` 单文件 | 620–730 ms | 前端 + 出 `.obj` + `clang` 链接 + 起子进程 |
| `thesis workbench` 一轮（改函数体到新结果） | 中位数 43.5 ms | 常驻 + 进程内 JIT，不写 `.obj`、不链接 |

能说的实现事实：

- 后端是 LLVM，`-O2` 管线；泛型与 trait 都是静态单态化 / 静态分派，没有 vtable。
- **没有追踪式 GC。** 内存走引用计数 + 8 字节对象头，按类型迭代释放；集合写时复制。
  但这条还在落地：`Text`、列表缓冲、闭包环境、迭代器状态仍有已知泄漏点，
  `Text` 拼接仍是 O(n²)（[INTERPRETER.md](../INTERPRETER.md) §2、
  [memory-design.md](../memory-design.md) §3.6）。Go 的 GC 至少不会让拼接退化成
  二次方。
- `thesis run` 默认走进程内 JIT，省掉链接；`--aot` 回到「链成真二进制再起子进程」。
- 编译器 CLI 静态链了 LLVM（约 65 MB），所以进程启动约 58 ms；这是**编译器**的启动，
  不是编译出来的程序的启动。

不要拿这张表推断「thesis 比 Go 快」或「比 Go 慢」。Go 的编译速度与静态二进制启动是
它的强项；thesis 的强项在前端小（约 7000 行、零第三方依赖、无宏、无 trait coherence），
而不是已经量出来的吞吐。

## 12. 还有哪些 Go 习惯要放下

| Go | thesis 现状 |
|---|---|
| `struct` + 字段赋值 | 单变体枚举当记录；更新造新值 |
| `interface` + 动态派发 | trait + 静态派发；`T: Trait` 或具体类型 |
| `any` / `interface{}` / 类型断言 | 没有；用枚举 + `match` 或 trait 约束 |
| `nil` / 零值 | 没有；`Option<T>` 必须拆，每个 `let` 都有初值 |
| `error` 的字符串与 `%w` 包装 | 错误是枚举变体；上下文放进字段 |
| `errors.Is` / `errors.As` | `match` 穷尽拆变体 |
| `panic` / `recover` / `log.Fatal` | 陷阱（退出码 70）或返回 `Err`；没有 `os.Exit` |
| `defer` | 没有；资源由引用计数释放 |
| slice 别名 / nil map / `cap` | 值语义、写时复制；空 Map 用 `map_new()` |
| goroutine / channel / select / context | 没有并发原语 |
| `go test` / benchmark / `-race` | `example` + `thesis test`；workbench；没有微基准与竞争检测 |
| `go.mod` 的语义化版本与代理 | git + 钉死提交 + 内容哈希；没有 registry 与版本求解 |
| 多返回值 `(T, error)` | `Result<T, E>` 或单变体枚举；没有元组 |
| `fmt` 格式化动词 | `text_from_int` / `text_from_float` / 插值（只放 `Text`） |
| 包级 `var` 与 `init()` | 没有全局可变状态；顶层只有 `const` |

能对上的是：编译成机器码、静态类型、显式错误、没有隐式数值转换、缩进之外
「一行一件事」的排版习惯，以及「工具链自带检查」的期待。

## 13. 下一步

- [tutorial.md](tutorial.md)：构建、第一个程序、`Result`、集合、文件、JSON、脚本。
- [docs/stdlib/builtins.md](stdlib/builtins.md)：每个内建函数的签名、能力和例子。
- [LANGUAGE.md](../LANGUAGE.md)：完整语法与设计原则。
- [from-python.md](from-python.md)：Python 那一页；两页的差异章节可以对照读。
