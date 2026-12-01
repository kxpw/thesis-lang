# thesis-lang

[![Windows](https://github.com/kxpw/thesis-lang/actions/workflows/windows.yml/badge.svg?branch=main)](https://github.com/kxpw/thesis-lang/actions/workflows/windows.yml)

许可证：[MIT](LICENSE)。

一门把「意图、例子、结果」写进语法的语言。仓库现在有三部分：**语言设计**、**编译器**、**官网**。

```
thesis-lang/
├── LANGUAGE.md      语言核心与设计思想（六条原则、语法、非目标）
├── INTERPRETER.md   实现笔记（流水线、关键决定、怎么加特性）
├── cpp/             编译器（C++17 前端 + LLVM C++ API 后端）
├── examples/        60 个能跑的 .ths 文件
├── preview.png      官网预览
└── web/             官网（静态，可直接托管）
```

## 快速开始

需要 MSVC Build Tools 加一套 LLVM 预编译包（见 [cpp/README.md](cpp/README.md) §1）。

```bash
cd F:\thesis-lang\cpp

build.cmd                                    # 配置 + 编译（库、thesis + 全部测试目标）
./build/bin/thesis.exe test ../examples/         # 跑所有 example
./build/bin/thesis.exe run  ../examples/main.ths
./build/bin/thesis.exe check ../examples/        # 只做检查
```

输出：

```
examples\greet.ths
  fn greet
    ok    greet("world") => "hello, world"
    ok    greet("thesis") => "hello, thesis"

1880 个例子通过
```

`build.cmd` 已经按 Release 配置（`-DCMAKE_BUILD_TYPE=Release`），产物在 `cpp/build/bin/thesis.exe`。

## 现在能跑什么

```thesis
enum DivideError
  Odd

fn half(n: Int) -> Result<Int, DivideError>

  intent "把整数除以二；奇数返回错误，不做四舍五入。"
  example half(4) => Ok(2)
  example half(3) => Err(DivideError.Odd)

  when n % 2 == 1 → Err(DivideError.Odd)
  otherwise → Ok(n / 2)
```

`Result` 是独立类型：成功和失败各占一支，`thesis test` 显示 `Ok(2)` / `Err(DivideError.Odd)`。example 的期望值按这一次调用的返回类型检查，错误的类型是编译诊断；通过与否由程序内的结构相等决定，函数自己的 stdout 单独显示在「输出」栏。失败报告包含所属函数的 intent，以及期望和实际的具名结构值。期望值的常量范围与输出规则见 [example 文档](cpp/docs/examples.md)。
成功那一支可以是任何类型，失败那一支必须是 `enum`、可以带字段：
`Result<List<Text>, QueryError>` 见 [examples/result_payloads.ths](examples/result_payloads.ths)。

变体可以带字段。只有一个变体的枚举可作为记录直接读 `value.field`，包括嵌套记录；多变体仍须在 `match` 里拆开，不能假定当前是哪一支。见[记录示例](examples/records.ths)。递归字段会自动装盒并计数，支持直接、互相递归与具体泛型；无有限构造基底报 T0457，见[递归类型](cpp/docs/recursive-types.md)和[树/容器示例](examples/recursive.ths)。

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

函数体里还可以绑定局部名字——写在分支之前，整条函数体都看得见：

```thesis
fn total(n: Int) -> Int
  intent "绑一个中间结果，再让两条分支都用它。"
  example total(3) => 12
  example total(0) => 0
  example total(-1) => 0
  let square = n * n
  when n > 0 → square + n
  otherwise → square + n
```

文本可以直接插值，不用 `+` 拼；列表写起来就是方括号；跨行的表达式只要待在括号里；
`when` 也能出现在值的位置上；`import` 导入相对路径的另一个文件：

```thesis
import lib/math

fn shout(name: Text) -> List<Text>
  intent "插值、when 表达式、列表，还有跨行写法。"
  example shout("world") => ["hello, world!", "positive"]

  otherwise → ([
    "hello, {name}!",
    when half(9) > 0 → "positive" otherwise → "negative"
  ])
```

支持：`fn` / `intent` / `example` / `let` / `when`（语句与表达式两种形态）/ `otherwise` /
`enum`（含带字段的变体）/ `match`（解构带字段的变体，`_` 占位，漏支报错）/
`Result`（`Ok`、`Err`，独立类型）/ 闭包 `|x: Int| → …` 与函数类型 `Fn<…> -> R` /
可赋值绑定 `let` / `const` 常量（顶层与函数体）/ 默认参数 / 三引号 `intent` /
字符串插值 `"{name}"`（`\{` `\}` 转义字面花括号）/ 跨行表达式（括号里换行是空白）/
列表字面量 `[1, 2, 3]` 与 `List<T>` / `import`（相对文件、选择导入、`as` 命名空间）与 `pub fn` / `pub enum` / `pub const`/
`while` / `for … in` / `break` / `continue` / 基本表达式 / 内置 `println`。

`Float` 已支持64位IEEE四则、精确比较和带指数的小数字面量；只通过 `float_from_int`、`int_from_float`、`text_from_float`、`text_to_float` 显式转换。NaN/无穷大和负零按IEEE处理，Float及含Float复合值不能作Map键或Set元素。见[规则](cpp/docs/floats.md)和[示例](examples/floats.ths)。

Text 操作：`text_len` / `text_slice` / `text_contains` / `text_from_int` / `text_to_int`，下标按**码点**算（`text_len("你好") == 2`），越界夹紧、解析失败给 `None`（`text_to_int` 返回 `Option<Int>`，1.9 去哨兵）。详见 [标准库文档](cpp/docs/stdlib-stage2.md) 和 [样例](examples/text.ths)。

集合只保留 `List<T>`、`Map`、`Set` 三种，都是**值**：更新返回新值、写成 `m = map_put(m, k, v)`，编译器在唯一持有时原地改、共享时分离一次；`Map`/`Set` 按插入序遍历，`for k, v in m` 绑定键和值。详见 [集合 API](cpp/docs/collections.md) 和 [可运行样例](examples/collections.ths)。`==` / `!=` 已按内容比较枚举字段、List、Option、Result、Map、Set 及其可比组合；Map/Set 支持复合值，含闭包的类型仍静态拒绝比较，见 [结构相等样例](examples/equality.ths)。

`Option<T>`、`Some`、`None`/`none` 已实现；`Option` 和 `Result` 都在 `match` 里拆（`Option.Some(x)` / `Result.Err(e)`），语言没有 `?`（见 [ROADMAP.md](ROADMAP.md) §2.2），见 [Option 文档](cpp/docs/option.md)。`thesis format` 与 `format --check` 已支持保留原文的格式化，见 [formatter 文档](cpp/FORMATTER.md)。诊断会引用函数的 `intent`：新增 `T0450 IntentContradiction`（`intent` 点名了某个 `Enum.Variant`，`match` 却没写这一支）；白名单先放 `T0431`（match 漏支）和 `T0450` 两条，人读诊断多出 `intent:` 一段，JSON 多出 `intent` / `intent_line` 字段。还不支持：`match` 条件支和远程 registry。（向上引用在包内可用：`import ../shared/lib`，以 `thesis.toml` 所在目录为根；单文件脚本没有工作区，`..` 仍越界。）当前包支持 `thesis.toml`、默认 `src/main.ths`、本地 `[dependencies]`、git 依赖（`thesis add` / `fetch`，内容哈希 + 锁文件）与依赖拓扑排序；注册表索引与版本求解还没做。`Path`、`for item in items` 列表遍历已经支持。完整清单和顺序见 [LANGUAGE.md](LANGUAGE.md) §3.5 与 [ROADMAP.md](ROADMAP.md) §3。

## 实现

| | |
|---|---|
| 语言 | C++17（MSVC），前端零第三方依赖 |
| 后端 | LLVM C++ API 直接建 IR，NewPM `-O2` + `TargetMachine` 出目标文件，`clang` 链接 |
| 外部工具 | 只有 `clang`（不再有手拼的 IR 文本，也不再 fork `llc`） |
| 实现规模 | 约 4.6 万行（`src/thesis` + `runtime`，含头文件，`2026-11-24` 实测） |
| 结构 | 五段流水线：词法 → 语法 → 检查 → 类型推断 → 发射，加上代码生成、工具链、命令行 |
| 诊断 | 每条报错带稳定 ID（`T0101`），三种渲染：人读 / `error[T…]` 一行 / JSON；`thesis codes` 与 `explain`；`T0431`/`T0450` 还会把函数的 `intent` 一起渲染出来 |
| 测试 | 85 个 CTest 测试项：核心层（单元 / 命令行集成 / 诊断快照）+ 各特性回归 + 语料、文档与增量门 |
| 回收 | 8字节统一对象头、0永久、按类型visit与迭代释放；Text/List/集合/聚合字段/闭包环境/临时值均纳管，`test --leak-check`逐例检查对象与字节基线；1.8 的写时复制消除语言层别名环，运行时全局 `registry` 已删除，见[集合验收](specs/verifications/PHASE-1.8.md) |

实现在 [cpp/](cpp/)，细节见 [cpp/README.md](cpp/README.md)。

## 文档

| 文件 | 内容 |
|---|---|
| [ROADMAP.md](ROADMAP.md) | 路线图：定位与现状、「通用语言」的判据、裁决表、十个阶段的工作包与出口、关键路径、待裁决事项、1.0 前必须定下的设计问题、2026-11-11 审计及逐条状态 |
| [ROADMAP-DETAIL.md](ROADMAP-DETAIL.md) | 路线图细则：每个工作包的语法（现行与拟定）、规则与测试标准；测试的十三层与完成定义；1.0 的目标文法；语法变化一览 |
| [LANGUAGE.md](LANGUAGE.md) | 六条原则、语法速览、类型与错误、工具链约束、非目标、未定问题 |
| [concurrency-memory-design.md](concurrency-memory-design.md) | 内存模型与并发的完整设计（部分实现）：主流语言对照、三态引用计数、对象头与类型表、写时复制、任务与调度（M:N Fiber 调度与取消在 6.3 落地）、取消、资源、九步落地顺序 |
| [memory-design.md](memory-design.md) | 内存模型：为什么 thesis 不需要 GC、也不需要 Rust 的所有权；回收方案与落地进度（§3.6）、已知边界 |
| [design-rulings.md](design-rulings.md) | 三语言痛点（Rust/Go/Python 官方调查与一线报告）→ 每条痛点的裁决、可检验的靶子、要还的债 |
| [INTERPRETER.md](INTERPRETER.md) | 五段流水线、每个阶段的职责、关键取舍、怎么加一个特性、路线图 |
| [cpp/README.md](cpp/README.md) | 装 LLVM、文件地图、类型模型、LLVM C++ API 的八条坑、诊断快照与诊断码怎么维护 |
| [editor/vscode/README.md](editor/vscode/README.md) | 编辑器扩展：两层高亮、配色表、与 lexer 的对应、TextMate 的三个坑 |

## 编辑器

`.ths` 的语法高亮做成一个 VS Code 扩展，在 [editor/vscode/](editor/vscode/)：

```bash
cd editor/vscode
npm install                                              # 只为开发期自测
npx @vscode/vsce package --no-dependencies
code --install-extension thesis-lang-0.1.0.vsix --force
```

两层：TextMate 文法管关键字、字符串、运算符、签名里的类型名；语义层管标识符
（函数声明与调用、枚举、变体、参数、内建 `println` / `Ok` / `Err`）——
因为 `Result`、`Ok`、`Odd`、`n` 在源码里长得一样，正则分不出来。
`npm test` 有 85 项自测，其中 39 项是用真正的 TextMate 分词器逐 token 核对 scope。

## 官网

```bash
cd web
python -m http.server 8000
# http://localhost:8000
```

三页静态站，无构建、无依赖：`web/index.html` 是首页（语言、原则、安装），`web/docs.html` 是语言指南，`web/examples.html` 是六个可运行的例子。深色模式跟随系统，也可以在页头手动切换。标志在 `web/assets/`，配色与排版规范写在 `web/styles.css` 顶部的变量里；`preview.png` 是首页截图。

## 测试

```bash
cd cpp
build.cmd                                            # 一次编出 thesis + 全部测试二进制
ctest --test-dir build --output-on-failure           # 85 个 CTest 测试项
./build/bin/unit_tests.exe                           # 或者分别跑
THESIS_BLESS=1 ./build/bin/golden_tests.exe ./build/bin/thesis.exe   # 改过诊断文案之后重刷快照
```

所有测试目标都要在 `cpp/` 目录下跑（相对路径写进快照，也写进诊断文本）。其中三个是核心层：

1. **单元测试**（`tests/unit.cpp`，141 条）：每个模块的内部契约——词法、语法、检查、
   推断、格式化、错误定位、AST JSON、码表契约，以及一小段「编译出来 IR 里应该有什么」。
2. **命令行集成**（`tests/cli.cpp`）：跑真正的可执行文件，断言退出码和输出，
   包括 `--error-format=short|json` 三种渲染和 `codes` / `explain`。
   其中 `test` / `run` 那几条需要 LLVM，没装会打印跳过而不是失败。
3. **诊断快照**（`tests/golden.cpp`）：把 `fixtures/` 的样本的 `check` 输出逐字节比对
   `tests/diagnostics.golden.json`，每条另记诊断码，再确认夹具和快照一一对应。

其余是按特性拆的回归套件：`phase3`、`generic`、`module`、`formatter`、
`collections_runtime`（集合写时复制契约 / 列表缓冲 / `Text` 的引用计数），
以及 `typed_examples`（期望类型、常量、输出隔离与协议）、`memory`（逐例leak、百万轮RSS和IR开销）、
`memory_jit`，再加上 6.x 起的 `net` / `http` / `tls` / `service_codecs` / `scheduler` /
`corpus` / `docs_blocks` / `docs_codes` / `incremental` 等。条数以各测试的 summary 为准。

example 本身也是一层：`cd cpp && ./build/bin/thesis.exe test ../examples` 跑 60 个 `.ths`
文件里的 1880 条断言（包括被 import 的 `lib/math.ths` 等模块）。

覆盖的场景：所有 example 通过、缺 intent、缺 otherwise、参数个数、重名、整数除法、
类型错误、`when` 条件、字符串拼接、`Result` 相等、缩进（含 tab 和 DEDENT 位置）、三引号字符串、
整数溢出、超过 32 位的整数打印、默认参数、JSON 转义、终端颜色、枚举变体编号、带字段的变体
（构造 / 传参 / 按活动变体的字段结构比较 / 缺字段时的诊断）、`Result` 是独立类型（两支都在、不能当 `Int` 用）、
`Result` 分支穷尽性、`let` 的作用域与重名、`alloca`/`store`/`load` 的生成形状、IR 生成形状。

## 状态

v0.1。语法还会变，所以实现刻意保持小：前端零第三方依赖，发射器自己不做优化。等语法稳定再谈类型检查器、模块和性能。

v0.1 相对 v0 的三处结构性变化写在 [INTERPRETER.md](INTERPRETER.md) §2.2 与 §2.4：
`Result` 成了独立类型，枚举变体可以带字段（IR 里第一次出现结构体和内存布局），
以及 `let` 局部绑定（第一次出现栈上地址）。

工作包1.4统一了引用计数与所有权：canonical指针前为8字节头，Text指向长度字段、C边界显式取bytes，List是带count/capacity的单指针，值描述符与heap描述符分离；对象归零后通过迭代队列访问/释放子对象。参数借用、返回拥有，临时值、聚合字段、闭包capture与snapshot均有明确清理点。

运行 `thesis test --leak-check examples/` 可逐例验证对象数和请求字节数回到基线；当前 1880 条例子全过，百万轮混合值压力与十万节点非递归释放有验收。1.4迁移时的232条普通模式输出与1.3基线逐字节相同。详见[ABI契约](specs/runtime-abi-1.4.md)和[验收记录](specs/verifications/PHASE-1.4.md)。

1.8 的值语义与写时复制已排除语言层别名环，运行时全局 `registry` 已删除；没有引入环检测或通过进程结束强制清空来掩盖泄漏。Text反复拼接的算法改进仍归2.4，JIT目前限不逃逸managed值的单闭合模块执行域。

> 这份仓库的后端换过三次。最早有 JavaScript 参考实现 + Rust 版两份实现，
> 用一个 67 项的差分测试逐字节对齐，JS 版删掉后留下了**诊断快照**；
> 后来树遍历解释器整个换成 LLVM 后端（手写 IR 文本 + `llc` / `clang` 子进程），
> 验收条件还是同一份快照；现在换成 C++ 前端 + LLVM 的 C++ API，快照继续钉住每一条报错的文案、位置和排版。
> 这次移植只出现过一处真实差异——报错文案把「读到的」token 类型当成了「期望的」，
> 被 `err-indent-mismatch.ths` 那条快照当场抓住，改的是新代码。
> 三次换后端，这是这份快照第一次真正发挥作用。
