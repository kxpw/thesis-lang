# thesis 实现笔记

## 0. 现在的规模

v0 是一个**编译器**：前端纯 C++17（MSVC，零第三方依赖），后端直接调 LLVM 的 C++ API。
`thesis run` 把程序编译成原生 exe 再执行，没有树遍历求值这一步，也没有手写 IR 文本。

`thesis.toml` 定义一个本地项目：入口默认是 `src/main.ths`，可选 `[package] entry = "..."` 覆盖；`[dependencies]` 中的值是相对 manifest 的本地包目录。`thesis run`、`check`、`emit` 接受项目目录或 manifest；`thesis build` 将原生程序写入项目的 `build/`。依赖图支持递归解析、循环检测和入口边界检查。工作区边界固定为顶层包目录的父目录，允许 `../math` 这样的兄弟包；规范化后的依赖及 manifest 必须留在该边界内，入口必须留在各自包根目录内。拒绝绝对路径、重复键、未知段和越界符号链接；路径使用 `/`，manifest 最大 64 KiB，依赖深度最多 64、包数最多 256。`pub` 和 alias 命名空间已实现；远程 registry、版本约束和独立 `namespace` 声明仍未完成。旧式 `thesis run file.ths` 保持不变。

```toml
[package]
name = "app"

[dependencies]
math = "../math"
```

```bash
thesis check .
thesis run .
thesis build .
```

`thesis run` 把程序编译成原生 exe 再执行，没有树遍历求值这一步，也没有手写 IR 文本。
fn greet(name: Text) -> Text
  intent "返回一行问候。"
  example greet("world") => "hello, world"
  otherwise → "hello, " + name
```

```bash
$ cd cpp && ./build/bin/thesis.exe test ../examples/
126 个例子通过
```

v0.6 相对 v0.5 的一处结构性变化：函数体从「分支表」变成「**先语句、后分支表**」，
`while` / `for` / `break` / `continue` 进来了。理由见 §3；实现上新增的是第二种
「发射期作用域」——循环体（§2.4）。

v0.3 相对 v0.2 的一处结构性变化：**`let` 可以被赋值**，函数体多了一段
按书写顺序执行的 `prelude`。这是内存模型的第一个真问题——「这个名字在各分支里
是不是同一个值」从「当然」变成了「要看执行到哪一行」，代价是每次读可写名字都要
重新 `load`（§2.4）。

v0.2 相对 v0.1 的两处结构性变化：**闭包**（第一个带函数指针的值，
也是第一个内层函数）和**函数类型 `Fn<…> -> R`**。前者落在 §2.2 和 §2.4，
后者落在 §2.3 的相容判断里。

v0.1 相对 v0 的三处结构性变化：**`Result` 是独立类型**（不是被抹成一个数字）、
**变体可以带字段**（语言里第一个需要内存布局的类型）、**有了局部绑定 `let`**
（第一个需要栈上地址的构造）。前者两条落在 §2.4，`let` 落在 §2.2 和 §2.4。

能跑（见 §5）：`match`、模块导入、字符串插值、括号内跨行表达式、`while`、整数区间 `for`、列表 `for ... in`、Path API 和本地包。文档里更早的“不能跑”状态已过时。

---

## 1. 流水线

```
源码 .ths
   │
   ├─ lexer      词法   源码 → token 流（含 INDENT / DEDENT）
   ├─ parser     语法   token → AST
   ├─ checker    检查   AST → 规则通过 / 编译错误
   ├─ types      推断   每个表达式的 LLVM 类型，写回 AST 节点
   ├─ emit       发射   推断结果 → llvm::Module（IRBuilder）
   ├─ codegen    落地   Module → 校验 → NewPM O2 → TargetMachine → .obj
   └─ toolchain  链接   clang → 可执行文件
```

| 阶段 | 输入 | 输出 | 文件 | 职责 |
|---|---|---|---|---|
| 词法 | 字符串 | `vector<Token>` | `lexer.cpp` | 切分、缩进、字符串、错误定位 |
| 语法 | token[] | AST | `parser.cpp` + `ast.h` | 递归下降 + Pratt 表达式 |
| 检查 | AST | `Checked { fns, enums, warnings }` | `checker.cpp` | 六条规则里能静态判定的那部分 |
| 推断 | AST | 节点上的 `ty` | `ty.h` + `types.cpp` | 每个节点的类型、枚举变体编号 |
| 发射 | AST + 类型 | `llvm::Module` | `emit.cpp` | IRBuilder 建指令，保留 `Result` 标签，短路求值 |
| 落地 | `Module` | `.obj` | `codegen.cpp` | 校验、优化管线、目标三元组、出码 |
| 工具链 | `.obj` | exe | `toolchain.cpp` | 找 `clang`、起子进程、抓 stdout |
| 串联 | — | — | `run.cpp` | CLI 和测试共用同一条路径 |

（都在 `cpp/src/thesis/` 下；行数含同名头文件。）

诊断横切这七段，所以它有自己的两张表：`codes.h` 是「ID → 标题 → 说明」一张 X-macro 表，
`ThesisError` 带一个 `code` 字段，同一组字段渲染成三种输出（终端 / 一行 `error[T0101]` / JSON）。
每个阶段抛的错都必须挂码，`T0<阶段><两位序号>` 的阶段号就是上表的阶段顺序——
拿 `T04xx` 能直接反推「这是推断层报的」。细节见 [cpp/README.md](cpp/README.md) §7。

**为什么要 `run.cpp` 这一层**：命令行和测试必须走完全相同的编译流程，否则「测试通过但命令行崩」这类问题会很难查。

---

## 2. 每段在做什么

### 2.1 词法（lexer.cpp）

token 一共九种：

```
KW IDENT NUMBER STRING OP NEWLINE INDENT DEDENT EOF
```

缩进和 Python 一样，用两个合成 token 表示块：

```
fn greet(name: Text) -> Text
  intent "…"          ← 这一行的缩进比上一行深 → 先发 INDENT
  otherwise → …
                      ← 回到上一层 → 发 DEDENT
```

三个容易踩的点，v0 都处理了：

1. **tab 直接用会报错**，而不是静默当成 8 空格——两种混用是缩进语言最经典的坑。
2. **空行和整行注释不产生 token**，所以函数体中间空一行不会打断块。
3. **三引号字符串按最小缩进对齐**（等价于 Python 的 `textwrap.dedent`），否则源文件里为了排版加的缩进会原样进入 runtime，测试断言会莫名其妙地失败。

### 2.2 语法（parser.cpp）

手写递归下降；表达式部分用 Pratt（优先级爬升），因为运算符只有 6 个优先级，用表驱动比一层层函数短。

文法（v0.4）：

```
program   := decl*
decl      := fnDecl | enumDecl | constDecl | importDecl
importDecl:= 'import' path ('(' IDENT (',' IDENT)* ')')? ('as' IDENT)? NEWLINE
path      := IDENT ('/' IDENT)*
fnDecl    := 'fn' IDENT '(' params ')' ('->' type)? NEWLINE INDENT body DEDENT
body      := intent example* stmt* clause+
intent    := 'intent' STRING NEWLINE
example   := 'example' expr '=>' expr NEWLINE
stmt      := binding NEWLINE | assign NEWLINE | loop
loop      := whileStmt | forStmt | 'break' NEWLINE | 'continue' NEWLINE
whileStmt := 'while' expr NEWLINE INDENT stmt* DEDENT
forStmt   := 'for' IDENT 'in' expr ('..' expr)? NEWLINE INDENT stmt* DEDENT
binding   := ('let' | 'const') IDENT (':' type)? '=' expr
assign    := IDENT '=' expr
clause    := 'when' expr '→' expr NEWLINE
           | 'otherwise' '→' expr NEWLINE
enumDecl  := 'enum' IDENT NEWLINE INDENT variant+ DEDENT
variant   := IDENT ('(' params ')')? NEWLINE
type      := IDENT ('<' type (',' type)* '>')? ('->' type)?
constDecl := 'const' IDENT (':' type)? '=' expr NEWLINE
closure   := '|' (IDENT ':' type (',' IDENT ':' type)*)? '|' '→' expr
```

表达式部分（v0.4 新增的都在这里）：

```
primary   := INT | BOOL | UNIT | STRING | template | list | closure
           | match | whenExpr | paren | IDENT | 'IDENT' '.' IDENT
template  := STR_START (expr STR_MID)* expr STR_END
list      := '[' (expr (',' expr)*)? ']'
paren     := '(' expr ')'                     // 括号里换行是空白
match     := 'match' expr NEWLINE INDENT arm+ DEDENT
arm       := IDENT '.' IDENT ('(' binders ')')? '→' expr NEWLINE
           | 'otherwise' '→' expr NEWLINE
binders   := (IDENT | '_') (',' (IDENT | '_'))*
whenExpr  := ('when' expr '→' expr)+ ('otherwise' '→' expr)?
proj      := IDENT '.' IDENT                  // 只有带字段的变体才有,且只能在 match 里拆
```

`match` 的每一支必须写**全名**（`Shape.Circle(...)`），不能只写 `Circle(...)`：同一个变体名可能属于好几个枚举。

`match` 的结构在 AST 里是「主题 + 一列分支」：`children[0]` 是主题，`children[1+i]` 是第 `i` 支的体。分支自己的元信息（变体名、绑定名、是不是 `otherwise`）放在 `matchArms` 里，和体**平行**。这样做的理由是体是普通表达式，而分支的身份不是——把它塞进 `Expr` 会让每一次遍历都要判断「这个节点是体还是标记」。

`when` 表达式同理，但布局是**交替**的：`children[2i]` 是第 `i` 支的条件，`children[2i+1]` 是它的体。`otherwise` 那一支的条件位置放一个 `unit` 占位，靠 `whenArms[i].isOtherwise` 认出来——只看子节点分不清「占位」和「真的写了 `()`」。

注意 `body` 的四段顺序是**写死的**：intent 在最前面，example 在 prelude 之前，prelude 在分支之前。这不是排版偏好，是语法——顺序错了直接语法错误。

prelude 只能出现在分支之前，因为函数体是一张「条件 → 结果」的表：每一条分支都必须看到同样的名字。把绑定放进某一条分支里，会让「这个名字在这里有没有定义」变成一件要看控制流才知道的事。

**分支里也不做赋值**（`when x → y = 1` 现在读成「分支结果是赋值」，赋值是 `Unit`，所以报类型不符）。这不是还没做，是决定不做：赋值的效果要跨分支延续，`otherwise` 那一行单独读就不再完整——它的结果取决于前面执行了哪几行。§2.4 的「每次读重新 `load`」只解决「同一条直线上改了之后读到新值」，不解决「分支结束后名字是什么」——后者要靠 `phi` 归一，而那正是这张表想避免的东西。真正需要按条件算一个值时，出口是 `when` 表达式（§5 第 5.6 项）。

prelude 里的行**按书写顺序执行**，`let` 和赋值可以交错。这一条是 v0.3 加的：早先 `let` 和赋值是两个数组，两者之间的相对顺序就丢了——而 `let x = 0` 之后的 `x = 1` 必须看得见 `x`。所以 AST 里只有一条 `prelude` 序列（`FnDecl::prelude`），`Stmt` 用 `isLet` 区分两种行。

parser 对 prelude 里的行只做一件事：以 IDENT 开头就收下。裸表达式（`x + 1` 独占一行）也收进来，交给类型层报 `T0428`——语法层不判断语义，而「这一行的值没人用」比「这里应该是 DEDENT」对读者有用得多。

`type` 的 `->` 只跟 `Fn` 一起出现。这不是 parser 偷懒：`Int -> Bool` 如果被静默接受，
读者会以为自己声明了函数类型，实际上只写了 `Int` 加一个没人要的箭头。

闭包参数**不接受默认值**（`T0422`）。默认值属于签名，而匿名函数没有签名——
写上去读的人会以为某个调用点能省掉那个参数，但没有地方能省。

### 2.3 检查（checker.cpp）

能静态判定的规则都在这里，全部是**编译错误**（不是警告）：

| 规则 | 违反时 |
|---|---|
| `intent` 存在且非空 | 编译错误，指向 `fn` 那一行 |
| 函数体至少一个分支 | 编译错误 |
| 最后一个分支是 `otherwise` | 编译错误，指向最后一个 `when` |
| `example` 必须调用自己 | 编译错误 |
| `example` 参数个数匹配 | 编译错误 |
| 名字 / 枚举变体不重复 | 编译错误 |
| `let` 不与形参或前一条 `let` 重名 | 编译错误（`T0301`） |
| `let` 的初值不能是 `Unit` | 编译错误（`T0421`） |
| 赋值只能给已存在的 `let` 名字 | 编译错误（`T0425`） |
| 赋的值必须和绑定同类型 | 编译错误（`T0426`） |
| 形参和捕获值不可赋值 | 编译错误（`T0427`） |
| 裸表达式不能独占一行 | 编译错误（`T0428`） |
| `const` 初值必须是编译期常量 | 编译错误，走既有机制 |
| `const` 不能赋值 | 编译错误（`T0429`） |
| `const` 只能写在分支之前 | 编译错误（`T0430`） |
| 闭包参数不与外层名字重名 | 编译错误（`T0301`） |
| 闭包参数不写默认值 | 语法错误（`T0422`） |
| `Fn<…> -> R` 至少一个参数且有返回 | 编译错误（`T0423`） |

只有一条是警告：**函数没有 example**。因为 `main` 这类有副作用的函数没法写可比较的例子，强制会让语言不可用。

### 2.4 推断、发射与落地（types.cpp、emit.cpp、codegen.cpp）

v0.1 起 IR 里**不再全是标量**：`Result` 有真正的位，带字段的变体是结构体。

| thesis 类型 | LLVM 类型 |
|---|---|
| `Unit` | `void` |
| `Int` | `i64` |
| `Bool` | `i1` |
| `Text` | `ptr`（NUL 结尾的 C 字符串） |
| 枚举（含不带字段的变体） | `{ i64 编号, 负载 }`，见下 |
| 带字段的变体 `E.V(f…)` | 同一个 `{ i64, 负载 }`，负载里放字段 |
| `Result<A, B>` | `{ i8 tag, 成功值, 失败值 }`：两支各有自己带类型的位置；`B` 必须是 enum |
| `Fn<…> -> R` | `{ ptr 代码, ptr 环境 }` |
| `List<T>` | `{ i64 个数, ptr 缓冲区 }`，元素在堆上连续存放 |

**负载槽怎么选。** 槽由「枚举里最宽的那一支」决定，宽窄按 `DataLayout` 的
**分配大小**算。大小相同时有个次序：结构体 > 指针 > 整数。这条次序不是审美——
`ptr` 和 `i64` 的分配大小都是 8，如果只比大小，一个带 `Text` 的变体会被塞进
`i64` 槽里，于是 `extractvalue` 拿到一个地址当成整数用。所以先后退一步：**谁更像
复合值谁赢**，然后在读写两边做**互逆**的转换：`coerceSlot` 负责「声明类型 → 槽」，
`slotValue` 负责「槽 → 声明类型」，两个函数必须严格互逆，否则同一个值在存进去和取出来之后不一样。

**列表是同构的一块内存。** `[a, b, c]` 发一次 `thesis_list_new(3, sizeof(T), elemKind)`
（缓冲区前面多一个 `refs|count|elemKind` 头，指向 payload 的指针没变），再逐元素
`store`；长度和指针包成 `{ i64, ptr }` 按值传。`List<T>` 的 LLVM 类型对**所有** `T`
都是同一个 `{ i64, ptr }`——元素是同构的裸指针，读写都经过 GEP 和具体元素类型。
这样不同元素类型的列表能出现在同一个 `phi` 里（`when c → [] otherwise → [1, 2]`）。
回收已经从「延后」变成「在落地」：引用计数分六步走（[memory-design.md](memory-design.md) §3.6），
第 1 步（集合句柄释放前先 `registry.erase`）已提交（`4487a17`），第 2–3 步（`Text` 的
`refs|size` 头、列表缓冲的 `refs|count|elemKind` 头与递归释放）已在工作区实现、尚未提交。
列表分配入口从 `thesis_list_allocate(count, size)` 改名为 `thesis_list_new(count, size, elemKind)`，
`thesis_collection_retain` / `thesis_collection_release` 现在也对句柄计数，`registry` 变成临时表。
**仍有明确未覆盖的泄漏点**：装在返回的 `Result`/`Option`/枚举里的 `Text`（`ownValue` 只对 `Text`/`List`/集合句柄动手，聚合按值返回）、
临时（非 `let`）`Text`（`thesis_concat` 的结果没人 release）、闭包环境本身（`thunkFor` 已建作用域，但捕获清单那块 env 仍只分配不释放）、
迭代器状态（`ponytail: give Iter its own refcount later`）；
`Text` 拼接仍是 O(n²)。清单见 [memory-design.md](memory-design.md) §3.6。
（闭包体只能是表达式、不能写 `let`，所以「闭包体内的 `Text` `let`」这条路径在当前语言里不可达；
`thunkFor` 的作用域是同一套机制的前置铺垫，不是一条能观察到泄漏的用例。）

**插值不走运行时。** `"hello, {name}!"` 在 IR 里就是几次 `thesis_concat` 的链，
和手写 `"hello, " + name + "!"` 完全同形。没有格式串解析，没有反射，也没有
「先 toString 再拼」这一步——插值里只放 `Text`（`T0437`），所以每一步都是 `ptr` 拼 `ptr`。

**枚举只有一个布局。** 这是 v0.1 里最不显眼、但必须做的决定：`-> Request` 声明的形参
和 `Request.Get("/")` 传进来的实参，在同一个签名位置上必须是同一个 LLVM 类型，
否则 `verifyModule` 会拒绝整份 IR。所以一个枚举统一成 `{ i64 编号, 最宽负载 }`：
不带字段的变体把负载填零，带字段的把字段放进去。代价是「不带字段的变体」不再是裸 `i64`，
好处是同一个枚举的两支可以在任何位置互换。

**`Ok` / `Err` 不再被擦掉。** v0 里没有任何构造能观测到标签，所以 IR 里只有值本身。
v0.1 不一样：`Result<A, B>` 是独立类型，运行期是 `{ i8 tag, 成功值, 失败值 }`
（两支各有自己带类型的位置，所以负载可以是任何类型，见 [cpp/README.md](cpp/README.md)）；`thesis test` 也据此打印成 `Ok(2)` / `Err(0)`——**这正是「Result
是独立类型」在输出里的证据**，也是老样例 `half.ths` 期望值从 `0` 变成 `Err(0)` 的原因。

编译一个函数就是：

1. 推断每个子表达式的类型（结果直接写进节点的 `ty` / `hasTy`，不再拿 AST 节点的地址当键）；
2. 按类型选指令——`Int` 用 `add`/`sdiv`/`icmp slt`，`Text` 的 `+` 走 `thesis_concat` 辅助函数，
   变体用 `extractvalue` 取编号再比较；
3. 局部绑定发成 `alloca` + `store`,名字在后续表达式里走 `load`；
4. 分支链展开成基本块，`when` 的条件 `br` 到命中块或下一块，`otherwise` 直接 `ret`；
5. `and` / `or` 用两块 + `phi` 做真正的短路；
6. `while` / `for` 展开成三个块（条件 / 体 / 出口），`for` 多一个「加一」块；
7. 整个 `Module` 交给 codegen：先 `verifyModule`，再 NewPM 的模块级默认 O2 管线，
   最后 `TargetMachine::addPassesToEmitFile` 出 `.obj`，`clang` 链接成 exe。

**`let` 是唯一用栈的构造，而 v0.3 起它可以被赋值。** 所有 `alloca` 集中在入口块，
`store` 按书写顺序跟在后面：分成两轮是因为同一块里的 `alloca` 和它的 `store` 之间
不该夹别的地址计算，否则 SROA / mem2reg 要绕一圈才认得出「这条 load 只有那一条 store」。

可赋值引进了这个后端里最要紧的一条规矩：**可写名字的权威值只在栈槽里**。

```llvm
  %x = alloca i64, align 8
  store i64 0, ptr %x          ; let x = 0
  store i64 5, ptr %x          ; x = 5
  %x1 = load i64, ptr %x       ; 每次读都重新 load
  store i64 %n, ptr %x         ; x = n
```

早先的版本在声明处 `load` 一次,把那条 `load` 的值放进 `scope_`,之后所有分支都复用它——
那在只读的前提下是正确的,而且少发一堆 `load`。有了赋值之后它就不成立了:
`scope_` 里那条是**声明时拍下的快照**,赋完值它还指着旧值。所以：

- 可写名字进 `writable_` / `slots_` / `slotTy_`,**不进** `scope_`;
- `Ident` 读到可写名字时,每条都发一条新的 `load`;
- `scope_` 只留给形参和闭包捕获值——它们不可赋值,读一次就够。

代价是 IR 里 `load` 变多;O2 的 mem2reg 会把它们全部折叠回 SSA 寄存器,
最终机器码与手写 phi 相同。`thesis emit` 打的是优化前的 IR,所以那里看得见这些 `load`,
**别拿 `emit` 当性能依据**。

闭包捕获可写名字时,捕获的是**执行到那一刻**的值(重新读一次栈槽),而不是声明处的初值。
这一点在发射层踩过一次很深:`thunkFor` 只保存/恢复了 `scope_`,没管 `writable_`/`slots_`,
于是 thunk 里读一个外层名字时发出了指向**外层函数**栈槽的 `load`,
`verifyModule` 报 `Referring to an instruction in another function!`。
四个 map 必须一起保存和恢复,thunk 内部则清空可写集合——捕获值在 thunk 里是只读快照。

**`const` 在 IR 里是什么。** 局部 `const` 和 `let` **形状完全相同**:入口块 `alloca` + 声明处
`store` + 每个引用点 `load`。两者的差别只在检查层(`assignable` 集合),不在发射层——
发射器不需要知道这个名字当初是用哪个关键字写的。这也是为什么改成「`slots_` 里有就
从栈槽读」之后,`const` 不用额外写一行发射逻辑。

顶层 `const` 是 `@NAME = internal constant <类型> <值>`,**每次引用走一次 `load`,不塌成字面量**:
`thesis emit` 打的是优化前的 IR,塌掉之后读的人就分不清源码写的是 `MAX` 还是被优化过的 `10`。
`internal` 和用户函数一致(一个 `.ths` 是一个翻译单元)。初值在发射期由 `constValue` 折成
LLVM `Constant`——只认字面量、前面的常量和少量纯算术,折不成就报错,不会静默发一个
运行期求值的全局。

`Result<A, B>` 的两个分支必须能映射到同一种机器表示：`Int`↔枚举、`Int`↔`Bool`、枚举↔枚举
都能合并成 `i64`；`Text` 配数字或枚举则明确报错（指针和整数混在一起就是把类型系统骗过去）。

**循环是三个块加一条回边。** `while cond body` 展开成：

```llvm
  br label %while.cond
while.cond:
  %t = <cond>
  br i1 %t, label %while.body, label %while.end
while.body:
  <body>
  br label %while.cond          ; 体没自带终结指令时才补
while.end:
```

`for i in a..b` 是同样的形状，多一个 `for.step` 块（`i = i + 1`），并且**起点和终点只求值一次**：
它们在进循环前就变成两条普通指令，体里改 `b` 不会让循环多走一轮。

有四条发射纪律是踩出来的，改动这块时逐条对照：

1. **`SetInsertPoint` 之后必须重新钉一次。** 条件求值可能自己开块（`and` / `or` 的短路会插
   rhs 和 join），求完插入点就落在那个 join 上，不是 `cond`。不钉回去，`CreateCondBr` 会把
   分支写进错块。
2. **判断「块有没有终结指令」只能用 `getTerminatorOrNull()`。** 裸 `getTerminator()` 取的是
   `back()`，空块上是未定义行为，会返回一个垃圾指针——于是循环体第一条语句被当成死码跳过，
   整个体一条指令也发不出来，而 `verifyModule` 只报「block does not have terminator」，
   完全看不出真正的原因。
3. **补回边要看「当前插入块」，不是「体块」。** 体里最后一条如果是嵌套循环，插入点已经落在
   那个内层循环的出口块上，而体块自己早被它的 `br` 终结了。`closeTo(target)` 就是按插入点
   判断的：有终结指令就不动，没有才补 `br target`。
4. **出口块不能提前补终结指令。** 循环之后的 `otherwise → …` 还要接着发在出口块里；
   早先给出口块补了 `unreachable`，`for.end` 里就只剩一条走不到的指令，函数体那条 `ret` 被吞掉。

**循环体是第二种发射期作用域。** 第一种是闭包 thunk（前面那段）。这里同样是四个 map
（`slots_` / `slotTy_` / `writable_` / `scope_`）一起保存和恢复，外加 `breakStack_` / `continueStack_`
各推进一层。体里的 `let` 在 AST 里不是 `Assign` 而是 `Bind`——两者形状一样（名字 + 值），
分成两种 kind 是因为**类型层要分别处理**：`Assign` 查表（名字必须已存在且可写），
`Bind` 建表（从这一行起才有这个名字）。`Bind` 的 `ty` 由类型层写回，发射层靠它给名字开栈槽。

**闭包是 v0.2 里第一个带函数指针的值,也是第一个内层函数。** 表示固定成两个机器字：
`{ ptr 函数指针, ptr 环境指针 }`。环境是一个按捕获清单建的结构体，捕获按值拷进去——
`let` 是只读的，所以按值捕获让闭包变成可复制的普通值，没有生命周期问题。

发一个闭包要走三步，顺序不能换：

1. 在**当前**块里 `alloca` 环境结构体，逐个 `store` 捕获值；
2. 发 thunk —— 它是**另一个函数**，会把 builder 的插入点搬走。
   所以闭包值的两条 `insertvalue` 必须在 thunk 之前或之后成对处理，
   不能一条在前一条在后（踩过一次：第二条落进了 thunk 的终结块）；
3. 填充 `{ fn, env }` 两个字段。

thunk 的签名是 `(ptr %env, 参数…) -> R`,环境永远在第一位，哪怕它是个空结构体的 null。
调用点因此永远是三条指令：`extractvalue` 取 fn、`extractvalue` 取 env、`call`——
不需要知道这个闭包捕获了什么。thunk 里再 `bitcast` 回自己的结构体,

优化之后那次 bitcast 和环境的 alloca 都会被消掉。

`TypeRef` 的 `ret` 字段只在 `Fn<…> -> R` 上有值，别的类型上是 `null`——不是缺字段。

**`intent` 里的类型表之外还有一条限制**：`println` 只能打标量。`Result` 和带字段的变体在
IR 里是聚合，塞进 `printf` 会得到坏 IR，所以现在直接报错而不是打印地址。要值请先分支，
或者等 `match`。闭包同理（也是聚合），暂时不能直接 `println`。

更多细节——LLVM C++ API 的几条坑（断言关掉之后 `getTerminator()` 有多危险那一类）、
`thesis test` 怎么在编译器里实现、加一个新构造要动哪几处——
见 [cpp/README.md](cpp/README.md) §3–§7。

---

## 3. 几个关键决定

**为什么前端是 C++。**
理由只有一条：**既然后端要用 LLVM，就只能用 C++**。LLVM 的 C++ API 没有稳定的 C ABI，
Rust 那边得靠 `llvm-sys` / `inkwell` 这类绑定贴着一份特定版本走，官方预编译包一换版本就重来；
而 thesis 的后端每天都在碰 `IRBuilder`、`PassBuilder`、`TargetMachine` 这些接口。
绑定层写一次就以为不用管了，实际是每次升级都要有人重新证明它对。

代价要写清楚：**放弃了「加一个 `Expr` 变体，编译器会带你把所有 `match` 补全」这条保护**。
所以 AST 刻意做成一个扁平结构 + `ExprKind` 枚举（见 `cpp/src/thesis/ast.h` 顶部注释），
`kind` 漏处理不会编不过——这条保险由 104 条单元测试和诊断快照来出。

> **一段历史**：v0 最早是 JavaScript 写的，理由是「语法还会变，改起来最快」。
> 后来补了一份等价的 Rust 实现，用 67 项逐字节差分证明两者一致，JS 版被移除；
> 再后来 Rust 版整个换成 C++，同一份差分规格活了下来——
> 现在它叫**诊断快照**（`cpp/tests/diagnostics.golden.json`），见 [cpp/README.md](cpp/README.md) §6。

**为什么从树遍历解释器换成了 LLVM。**
解释器证明了语义是对的，但它在两件事上一直别扭：一是递归深度得靠 `MAX_DEPTH`
人工兜底（还为此把整个程序搬到 16 MB 栈的线程上），二是「编译错误」和「运行时错误」
的边界完全由解释器的实现细节决定。编译到原生的 IR 之后，程序就是一个普通进程，
栈由操作系统给，深度限制消失；`when` 条件不是 `Bool` 这类问题也提前到了类型推断阶段。

代价是 `test` 不再能逐条求值——只能整体编译、跑一次、把结果读回来。做法见 §2.4 末尾引用的那节。

**为什么把 IR 文本和 `llc` 子进程也去掉。**
换 LLVM 的第一版是「Rust 前端 + 手拼 IR 文本 + fork `llc` / `clang`」，它工作得很好，
但每一次加指令都要重踩一遍文本格式的坑（二元指令第二个操作数不带类型、`call` 的实参个个带类型、
`define` 的参数名必须有 `%`），而且 `llc` 报的行列号经常指向下一条指令。
进程边界还把「后端 bug」压成一段 stderr 加一个退出码——想给用户带上 IR，只能自己再写一遍文件。

直接调 C++ API 之后：格式规则由类型系统管，`verifyModule` 在优化前就拦住非法 IR 并把 Module 原样打出来，
少一次 `llc` 冷启动。代价同样要写清楚：**构建门槛从「装个 Rust」变成「MSVC ABI 的 LLVM 包 + CMake + Ninja」**，
`thesis.exe` 静态链上 LLVM 之后约 65 MB，而且官方预编译包把断言关掉了——
本该被 `assert` 拦下的误用变成运行期静默错（[cpp/README.md](cpp/README.md) §4 第一条就是这么抓到的）。

**为什么 `example` 参与编译，而不是运行时。**
「例子是规格」这条原则，只有在**例子失效时编译失败**才成立。如果例子只是运行时的一个断言，那它和普通测试就没区别了。现在改签名会让旧例子编译不过——这是刻意的摩擦。

**为什么 `otherwise` 必填。**
语言不做「穷尽性推断」。要求写 `otherwise`，代价是一行，收益是读的人不用自己想「是不是漏了情况」。

**为什么错误都带 hint。**
报错是这门语言最常被读到的一段文字。`function add 没有 intent` 只说了一半，另一半是「怎么改」——所以 `ThesisError` 里 hint 是一等字段，不是可选的。

---

## 4. 怎么加一个特性（以 `let` 为例——它已经按这五步做完了）

五步，每步都有明确的落点。`let` 在 v0.1 里就是照着这份清单落地的，每一处改动都留在代码里：

1. **词法** `lexer.cpp`：把 `let` 加进 `kKeywords`。一行。
2. **语法** `ast.h` + `parser.cpp`：
   - `parseFn` 的 body 里，在 examples 之后、clauses 之前，加一个循环解析 `'let' IDENT '=' expr NEWLINE`。
     这里选的是「多一段」而不是「把 body 改成语句序列」：分支是一张表，绑定必须在表之前，
     所以 body 的四段顺序本来就是固定的语法，没必要为了 `let` 引入通用的语句序列。
   - 绑定不是表达式，所以 `ExprKind` **没有**加成员——加的是 `FnDecl::lets`（`std::vector<LetBinding>`）。
     这一点值得记住：不是所有新构造都是表达式，硬塞进 `ExprKind` 会让所有 switch 多一个空分支。
   - 要跟着改的：`ast.h` 的注释、`ast_json.cpp`（`lets` 数组）、`types.cpp`、`emit.cpp`、
     `checker.cpp`（如果把它当规则检查）——`unit.cpp` 里那批断言是唯一的兜底。
3. **检查**：`let` 的作用域从声明处开始，到函数体结束。重名检查放在 `types.cpp` 的
   `implCheckFn` 里，因为它需要作用域（形参已经进了 `scope`），而 `checker.cpp` 只看 AST 单层。
   用的是现成的 `DuplicateName`（`T0301`），没有新开一条码。
4. **推断 + 发射** `types.cpp` + `emit.cpp`：按书写顺序推初值类型、立刻绑进 `scope`（后一条
   看得见前一条）；发射时**先**把所有 `alloca` 放在入口块，**再**按顺序 `store` + `load`，
   后续引用都走 `load`。这是 v0.1 里唯一需要栈上地址的构造——SROA/mem2reg 会把它消掉，
   所以 `thesis emit` 看到的 IR 和最终机器码不是一回事。
5. **测试**：`tests/unit.cpp` 加了六条（解析、跨绑定可见性、类型确实绑上了、重名、Unit 初值、
   IR 里真有 `alloca`/`store`/`load`）；`tests/cli.cpp` 加了一条端到端的；
   `cpp/fixtures/err-let-duplicate.ths` 钉住了重名的诊断。

只要这五步都做了，`let` 就是真的加进去了；漏掉第 3 步，你会得到一个「能用但会漏作用域」的语言。

---

## 5. 下一步

按依赖顺序排的，不是按难度：

| 优先级 | 事项 | 为什么在这个位置 |
|---|---|---|
| 1 | ~~`let` + 作用域~~ | 已完成（v0.1）：body 是 `intent example* let* clause+`，绑定用 `alloca` + `store` + `load`，重名报 `T0301`、`Unit` 初值报 `T0421`。做法见 §4 |
| 2 | ~~闭包~~ | 已完成（v0.2）：`\|a: Int\| → …` 是表达式，值表示成 `{ ptr 函数指针, ptr 环境指针 }`，按值捕获；`Fn<…> -> R` 是函数类型；thunk 签名 `(ptr %env, 参数…) -> R`。做法见 §2.4，取舍见 [cpp/docs/closure-design.md](cpp/docs/closure-design.md) |
| 2.5 | ~~`let` 可赋值~~ | 已完成（v0.3）：prelude 按书写顺序执行，可写名字的权威值只在栈槽里、每次读重新 `load`；赋值只改已存在的 `let`（`T0425`）、类型不变（`T0426`）、形参和捕获值不可赋值（`T0427`）、裸表达式独占一行报 `T0428`。做法见 §2.4 |
| 2.6 | ~~`const`~~ | 已完成（v0.3）：顶层与函数体两个位置共用一套语义，`const` 一次绑定、不能赋值（`T0429`）、只能写在分支之前（`T0430`）。局部 `const` 的 IR 与 `let` 同形，顶层发成 `internal constant` |
| 3 | ~~`check` 也要跑类型检查~~ | 已完成（v0.1）：`check` 现在对每个文件跑 `inferTypes(..., requireExhaustive=true)`，诊断走同一套 `render` |
| 4 | ~~`match` 让 `Ok`/`Err` 可观测~~ | 已完成（v0.4）：`match` 支持带字段变体的全名分支、绑定和穷尽性检查；`match` 支持枚举、`Option.Some`/`Option.None` 和 `Result.Ok`/`Result.Err`，分支可以嵌套；`?` 已删除（[ROADMAP.md](ROADMAP.md) §2.2）。`match` 分支条件仍未完成 |
| 5 | ~~`Result` 的穷尽性~~ | 已完成（v0.1，`T0419`）；只在 `check` 路径打开，`test`/`run` 为兼容旧样例默认不查 |
| 5.5 | ~~`match` 解构~~ | 已完成（v0.4）：每一支写全名 `Enum.Variant(bind…)`，`_` 表示不要这个字段；漏一支报 `T0431`、同一支写两次报 `T0432`、绑定名个数不符报 `T0433`。`otherwise` 只在每支都点名时可以省。取字段由 `slotValue` 还原槽里的值（§2.4） |
| 5.6 | ~~`when` 表达式~~ | 已完成（v0.4）：`when c1 → v1 when c2 → v2 otherwise → v3` 是一个值，能写在 `let` 右边。条件必须是 `Bool`（`T0406`），各支类型要合并得掉（`T0445`） |
| 5.7 | ~~字符串插值~~ | 已完成（v0.4）：词法层发 `STR_START` / `STR_MID` / `STR_END`，表达式段递归跑一遍词法；`\{` `\}` 转义，三引号不插值。插值里只放 `Text`（`T0437`） |
| 5.8 | ~~跨行表达式~~ | 已完成（v0.4）：`(` `[` 在词法层关掉缩进计数，`)` `]` 再打开。括号不配对报 `T0109`，不再掉到一句看不懂的「应该是 NEWLINE」 |
| 5.9 | ~~列表字面量~~ | 已完成（v0.4）：`[1, 2, 3]`，元素同构（`T0436` 是活着的诊断码）；IR 是 `{ i64, ptr }`，元素在堆上连续存放 |
| 6 | ~~模块与导入~~ | 已完成（v0.4）：`import lib/math` 读同目录的 `lib/math.ths`，`(a, b)` 挑可见名字，`as m` 支持函数、常量、类型与枚举路径；有 `pub` 时显式导出，否则兼容旧全导出；可见名冲突报 `T0301`，私有 helper 按模块隔离；环报 `T0443`、名字不存在报 `T0441`、文件不存在报 `T0440` |
| 6.5 | 模块的下一步 | 独立 `namespace` 声明、向上引用（`../`）；可见性（`pub`）与 alias 命名空间已完成——见 LANGUAGE.md §9 |
| 6.5 | ~~循环~~ | 已完成（v0.6）：函数体变成「先语句、后分支表」；`while` 条件必须是 `Bool`（`T0448`），`for i in a..b` 两端必须是 `Int`（`T0449`）且**起点含、终点不含**；`break` / `continue` 只管最近一层，`break` 不带值，写在循环外报 `T0447`；循环当值用报 `T0446`。体是新作用域，体里的 `let` 发成 `Bind` 而不是 `Assign`。做法见 §2.4，取舍见 [loop-design.md](loop-design.md) |
| 7 | ~~列表基础操作与遍历~~ | 已完成：`len`、安全索引 `list_get`、不可变追加 `list_append`，以及 `for item in items`；越界、负索引和空列表返回 `None`（1.9 去哨兵，`list_get` 给 `Option<T>`）。列表缓冲区已进入引用计数（`refs\|count\|elemKind` 头 + 递归释放，见 [memory-design.md](memory-design.md) §3.6 第 3 步，未提交）；入口从 `thesis_list_allocate(count, size)` 改名为 `thesis_list_new(count, size, elemKind)`，另加 `thesis_list_retain` / `thesis_list_release` |
| 8 | 优化 | 链接性已经改对了（用户函数发成 `internal`，模块里只有 C 的 `main` 是外部符号），40 函数的样本从优化后 83 条指令降到 2 条；剩下的两处不在管线里：集合句柄 / `Text` / 列表缓冲的引用计数正在落地（第 1 步已提交，第 2–3 步未提交），仍有闭包体 `Text`、返回聚合里的 `Text`、临时 `Text`、闭包环境、迭代器状态等泄漏，且 `Text` 拼接仍是 O(n²)——见 [memory-design.md](memory-design.md) §3.6。`run` / `test` / `build` 均需 `clang` 链接；常驻 ORC JIT 暂时禁用，须先完成 IPC 身份校验、运行时符号注册和 stdout/stderr 契约验证 |
| 8.5 | 编译时间预算 | **待落地**：把「`test` 一个 40 函数的样本 < 0.5 s（含 `clang`）」写进 CI 并在超预算时报错。理由：Rust 2024 调查把编译慢列为限制生产力的首要因素，而这一类问题只会以渗漏的方式恶化，必须钉成数字。取舍与证据见 [design-rulings.md](design-rulings.md) §3 |
| 8.6 | ~~诊断引用 `intent`~~ | 已完成（新加）：新增 `T0450 IntentContradiction`——`intent` 点名了某个 `Enum.Variant`，而 `match` 没写这一支（`otherwise` 不豁免：它能把穷尽性填平，填不平意图的窟窿）；并把 `intent:` 一段渲染进人读诊断与 JSON。白名单目前是 `T0431`（match 漏支）与 `T0450` 两条，JSON 新增 `intent` / `intent_line` 字段。只认 `Shape.Rect` 这种完整分支名，不做分词——宁可漏报不误报。见 [design-rulings.md](design-rulings.md) §5 |
| 8.7 | 引用计数落地 | **进行中**：§3.6 第 1 步已提交（`4487a17`），第 2–3 步（`Text`、列表缓冲与集合句柄计数）在工作区、未提交；第 4–6 步（闭包 env、唯一所有者免计、压力样例）未做。剩余泄漏见 [memory-design.md](memory-design.md) §3.6 |
| 9 | ~~Text 操作~~ | 已完成：`text_len` / `text_slice` / `text_contains` / `text_from_int` / `text_to_int` 五个内建，按码点算下标，越界夹紧、解析失败给 `None`（1.9，`text_to_int` 返回 `Option<Int>`）。这是**标准库的第一层**：在此之前 `Text` 只能 `+` 和 `==`，`Int → Text` 根本不存在，所以插值里放不了数字，任何「解析」「切分」「查找」的库都写不出来。样例见 `examples/text.ths`（34 条 example） |
| 9.5 | 聚合里的 `Text` | **待落地**：`ownValue` 不处理「装在 `Result` / `Option` / 枚举里的 `Text`」，所以返回值里的字符串只涨不还。任何 I/O、任何把响应体装进枚举的库都会踩这条，它是标准库第二层的门槛 |
| 9.6 | 标准库 IO | **未设计**：没有读文件、没有 stdin、没有命令行参数（`mainTy` 是 `i32()` 无参）。`Result` 也不接受「`Text` + 具名枚举」的组合，所以最自然的 `Result<Text, IoError>` 现在写不出来。这两条要先裁决，才谈得上 HTTP |
| 9.9 | 自举 | 用 thesis 写 thesis 的编译器——远期，但值得写在墙上 |

每一项做完都要跑一遍 `ctest --test-dir build`，并且**要么**证明诊断快照没变、**要么**重跑
`THESIS_BLESS=1 ./build/bin/golden_tests.exe ./build/bin/thesis.exe` 并 review diff——它是上面每一项的验收条件之一。

---

## 6. 命令行

示例：

```bash
cd cpp
./build/bin/thesis.exe check  ../examples/            # 只检查
./build/bin/thesis.exe test   ../examples/            # 跑所有 example（需要 LLVM）
./build/bin/thesis.exe run    ../examples/main.ths    # 编译并执行（需要 LLVM）
./build/bin/thesis.exe emit   ../examples/greet.ths   # 打印前端生成的 LLVM IR（不需要 LLVM）
./build/bin/thesis.exe tokens ../examples/greet.ths   # 调试：token 流
./build/bin/thesis.exe ast    ../examples/greet.ths   # 调试：AST
```

`test` 的退出码是 CI 友好的：有失败就是 1。

`test` / `run` 需要 `clang`（链接用；IR 的优化和出码都在进程内做，不再需要 `llc`）。
查找顺序是环境变量 `THESIS_LLVM_BIN` → `PATH` → 几个常见安装目录。
没装的时候 `check` / `emit` / `tokens` / `ast` 照常工作。

---

## 7. 文件地图

```
cpp/
├── CMakeLists.txt   thesis_lib + thesis + 11 个测试目标；LLVM 组件清单
├── build.cmd        vcvars64 → cmake -G Ninja → ninja
├── fixtures/        28 个样本（ok- / okmis- / err-）
├── src/
│   ├── main.cpp     入口：把整个 CLI 搬到 16 MB 栈的线程上
│   └── thesis/
│       ├── codes.h/.cpp      诊断码表（X-macro）：ID / 标题 / 说明
│       ├── error.h/.cpp      ThesisError + 三种渲染（终端 / 一行 / JSON）
│       ├── utf8.h/.cpp       码点级切片与列号
│       ├── lexer.h/.cpp      源码 → token，缩进、字符串、错误定位
│       ├── ast.h/.cpp        语法树的形状（扁平 Expr + ExprKind）
│       ├── parser.h/.cpp     token → AST，递归下降 + Pratt
│       ├── checker.h/.cpp    六条规则的静态部分
│       ├── ty.h              类型模型
│       ├── types.h/.cpp      类型推断（结果写回 AST 节点）
│       ├── format.h/.cpp     表达式 / 值 → 文本（诊断、example 比对、JSON 转义共用）
│       ├── emit.h/.cpp       AST + 类型 → llvm::Module（IRBuilder）
│       ├── codegen.h/.cpp    Module → 校验 → NewPM O2 → TargetMachine → .obj
│       ├── toolchain.h/.cpp  找 clang、起子进程、抓 stdout
│       ├── run.h/.cpp        流水线 + 测试/运行的入口
│       ├── cli.h/.cpp        check / test / run / emit / tokens / ast / codes / explain
│       └── ast_json.h/.cpp   AST → JSON.stringify(ast, null, 2) 的等价物
└── tests/
    ├── unit.cpp              132 条 前端各段的内部契约 + 码表契约
    ├── cli.cpp               30 条 命令行集成（需要 LLVM 的会跳过）
    ├── golden.cpp            28 条 诊断快照（文本 + 诊断码）+ 夹具清单 + 快照刷新
    ├── phase3.cpp            112 条 phase3 回归
    ├── generics.cpp          65 条 泛型
    ├── modules.cpp           69 条 模块回归
    ├── formatter.cpp         13935 项 formatter 检查（33 个文件语料）
    ├── collections_runtime.cpp   集合运行时（句柄 / 列表 / Text 引用计数）
    └── diagnostics.golden.json

examples/        33 个能跑的文件（共 277 条 example 断言：greet / sign / half / main / …）
```
