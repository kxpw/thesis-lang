# thesis 编译器（C++ + LLVM C++ API）

一条流水线走到底：**前端 C++，后端直接调 LLVM 的 C++ API**。

```
thesis 源码
    ↓  lexer / parser / checker / types（纯 C++17，零第三方依赖）
AST + 每个节点的类型
    ↓  emit：IRBuilder 往 llvm::Module 里塞指令
llvm::Module
    ├─ run   → codegen：.obj + clang 链接 → 子进程跑（stdout/stderr 直通）
    ├─ test  → codegen：.obj + clang 链接 → 子进程跑（要隔离和抓取 stdout）
    └─ build → 同上，产物是要分发的 exe
```

没有手写 IR 文本，没有 `llc` 子进程。`run` 默认走**进程内 JIT**（7.1，不经链接器）；`test`、`build` 与 `run --aot` 用 `clang` 链接原生程序。常驻 JIT 宿主的 IPC 入口（`--jit-host`）仍然禁用。

```bash
cd F:\thesis-lang\cpp

build.cmd                              # 库 + thesis + 全部测试
ctest --test-dir build                 # 85 个 CTest 测试
./build/bin/thesis.exe test ../examples/   # 1880 个例子通过
./build/bin/thesis.exe run  ../examples/main.ths
./build/bin/thesis.exe emit ../examples/greet.ths   # 打印 IR（不需要 LLVM）
./build/bin/thesis.exe codes                        # 诊断码表；explain T0101 看某一条
```

调试信息默认关闭。用 `-g` / `--debug` 或设 `THESIS_DEBUG_INFO=1` 打开（两者是「或」），
再跑 `build` / `test` / `run --aot`：每个用户函数一份 `DISubprogram`、每条指令带 `.ths`
行号 `DILocation`、每个 `let` 绑定一条 `DILocalVariable` + `dbg.declare`，所以 `lldb` 里
断点能停在 `.ths` 行、`frame variable` 能读出值；Windows 链接器同时写 PDB。
`thesis emit -g` 也能直接看到这些 `!dbg`。关闭时产物与以前逐字节相同。
验收命令与已知边界见[调试信息](docs/debug-info.md)。macOS 的 M:N 纤程用
`runtime/fiber_switch.S` 手写切换（`ucontext` 在 arm64 上不可用）。

第三阶段能力与限制见[泛型](docs/generics.md)和[静态 trait 与约束](docs/traits.md)。
泛型使用静态单态化，trait 使用静态分派；遍历用 `for`，1.9 删除了迭代器与组合子。

---

## 1. 装 LLVM

需要 **LLVM ≥ 21 的预编译包**（开发用的是 23.1.5，MSVC ABI、静态库）。两件事分开：

| | 需要什么 | 怎么用 |
|---|---|---|
| **构建 thesis** | 头文件 + `LLVMConfig.cmake` + `.lib` | `LLVM_ROOT` 环境变量，或 `cmake -DLLVM_DIR=<pkg>/lib/cmake/llvm` |
| **运行 `test` / `run`** | 只要 `clang` | `THESIS_LLVM_BIN` 指向 `<pkg>/bin`，或 `clang` 在 `PATH` 上 |

构建还额外需要 MSVC Build Tools 和 VS 自带的 CMake/Ninja——官方包就是这套工具链、这个 ABI 编出来的，换 MinGW 会链不上。`build.cmd` 把这几步都包了。

```powershell
# 官方 release 直接解压，不经过 MSI（scoop install llvm 在这台机器上以 1603 失败）
$url = (Invoke-RestMethod https://api.github.com/repos/llvm/llvm-project/releases/latest) |
       Select-Object -ExpandProperty assets |
       Where-Object name -like '*windows-x86_64.tar.xz' |
       Select-Object -ExpandProperty browser_download_url
curl.exe -L $url -o llvm.tar.xz
tar -xf llvm.tar.xz

$env:LLVM_ROOT       = "$PWD\clang+llvm-23.1.5-x86_64-pc-windows-msvc"
$env:THESIS_LLVM_BIN = "$env\LLVM_ROOT\bin"
```

> 包约 860 MB，放在仓库里的 `.llvm/`，已进 `.gitignore`。

没有 LLVM 时：`check` / `emit` / `tokens` / `ast` 照常工作；`test` / `run` 报一条清楚的「找不到 clang」，
把安装位置和 `THESIS_LLVM_BIN` 的用法都写在 hint 里，而不是崩。

`thesis.exe` 静态链了 LLVM，约 68 MiB（2026-11-24 实测）。这是把代码生成器编进自己的代价，换来的是不用去猜 `llc` 的版本对不对。

---

## 2. 文件地图

```
cpp/
├── CMakeLists.txt     thesis_lib + thesis + 测试目标；LLVM 组件清单；占位 target
├── build.cmd          vcvars64 → cmake -G Ninja → ninja
├── fixtures/          254 个 `.ths` 夹具（phase0/1/4/6/7、packages、tls、tapes 子目录）：合法的、编译错的
├── src/
│   ├── main.cpp       入口：把 mainCli 搬到 16 MB 栈的线程上
│   ├── thesis/
│   │   ├── codes.h/.cpp      诊断码表（X-macro）：ID / 标题 / 说明，`thesis codes`、`explain`
│   │   ├── error.h/.cpp      ThesisError：code / message / file / line / col / hint / source_line
│   │   │                     同一组字段的三种渲染：format() / formatShort() / formatJson()
│   │   ├── utf8.h/.cpp       码点级切片与列号——诊断的列必须是「人眼看到的列」
│   │   ├── lexer.h/.cpp      源码 → token（INDENT / DEDENT、三引号 dedent、tab 报错）
│   │   ├── ast.h/.cpp        Expr / TypeRef / Param / FnDecl / EnumDecl / Program
│   │   ├── parser.h/.cpp     递归下降 + Pratt；parseExpr(minPrec)
│   │   ├── checker.h/.cpp    六条规则里能静态判定的部分
│   │   ├── ty.h/.cpp / types.h/.cpp   类型模型、公共入口与变体编号
│   │   ├── types_internal.h     类型检查私有状态与跨文件声明
│   │   ├── types_resolve.cpp / types_generics.cpp   类型解析、泛型实例化
│   │   ├── types_compat.cpp / types_check.cpp       类型相容、函数体规则
│   │   ├── types_infer.cpp / types_call.cpp         表达式推断、调用检查
│   │   ├── format.h/.cpp     AST 描述与 JSON 转义；example 通过与否由产物内类型相等判定
│   │   ├── examples.h/.cpp   统一用例身份、结果类型与独立长度协议解析
│   │   ├── types_examples.cpp / types_example_constants.cpp   期望类型和有限常量检查
│   │   ├── emit.h/.cpp       AST + 类型 → llvm::Module，模块入口与全局常量
│   │   ├── emit_internal.h    发射器私有状态与跨文件声明
│   │   ├── emit_types.cpp / emit_runtime.cpp       LLVM 类型、运行时调用与计数
│   │   ├── emit_expr.cpp / emit_calls.cpp          表达式、内建与函数调用
│   │   ├── emit_functions.cpp / emit_test.cpp      函数体、带类型测试驱动
│   │   ├── emit_equality.cpp / emit_values.cpp / emit_format.cpp   相等、类型描述符、结构显示
│   │   ├── types_recursive.cpp / emit_recursive.cpp   递归分量、有限基底、按字段自动装盒
│   │   ├── codegen.h/.cpp    Module → 优化 → .obj；出错时把 IR 一起带出来
│   │   ├── toolchain.h/.cpp  找 clang、起子进程、双管道排空、命令行引号规则
│   │   ├── run.h/.cpp        装载 → 检查 → 推断 → 建模块 → 出码 → 链接 → 跑
│   │   ├── cli.h/.cpp        check / test / run / emit / tokens / ast / codes / explain
│   │   │                     + 着色 + `--error-format=human|short|json`
│   │   ├── out.h/.cpp        终端出口：控制台走 WriteConsoleW，其余写 UTF-8（见 §4）
│   │   └── ast_json.h/.cpp   AST → JSON.stringify(ast, null, 2) 的等价物
│   └── compat/compression_stubs.cpp   官方包缺的 zlib/zstd 符号（见 §4）
└── tests/
    ├── unit.cpp       141 条：每个模块的内部契约
    ├── cli.cpp        跑真可执行文件，断言退出码和输出
    ├── golden.cpp     诊断快照（文本 + 诊断码）+ 夹具清单一致性 + 刷新工具
    ├── phase3.cpp     phase3 回归
    ├── generics.cpp   泛型
    ├── modules.cpp    模块回归
    ├── formatter.cpp  formatter 逐字节检查（examples 语料）
    ├── collections_runtime.cpp / value_collections_runtime.cpp / collection_semantics.cpp   集合、COW 契约、计数与结构显示
    ├── typed_examples.cpp    期望类型/常量、具名显示、输出隔离、长度协议及错误路径
    ├── memory.cpp / memory_jit.cpp    逐例leak、百万轮RSS、ABI与执行域17例
    ├── float_runtime.cpp    10000个有限位模式文本往返、解析边界与locale独立性
    ├── memory_runtime.cpp / runtime_type_resolver.cpp    深链、头/队列/字节与native表
    └── diagnostics.golden.json
```

`run.cpp` 那一层的作用原样保留：**命令行和测试必须走完全相同的编译流程**，否则「测试通过但命令行崩」很难查。
`run.h` 里 `compileFrontend / compileIR / buildExecutable / runExamples` 是四个阶段，外加一个
`discardBuild` 负责跑完清理临时目录；CLI 和 `cli_tests` 调的是同一批函数。

---

## 3. 类型模型（整个后端最核心的一页）

v0 的类型集合很小，所以 IR 里全是标量。v0.1 破了这条：`Result` 和带字段的变体让结构体进了 IR。

| thesis 类型 | LLVM 类型 | 说明 |
|---|---|---|
| `Unit` | `void` | 没有值，不参与调用约定 |
| `Int` | `i64` | 字面量超出范围是编译错误，运算用 wrapping |
| `Float` | `double` | IEEE binary64，无fast-math/隐式整数提升，除零为inf/NaN，转Int前先guard有效范围 |
| `Bool` | `i1` | |
| `Text` | `ptr` | canonical payload为长度+bytes，前8字节统一头；C串边界显式text_data |
| `List<T>` | `ptr` | payload为初始化count、capacity、连续T，按只读heap表visit释放 |
| 集合 | `ptr` | 集合为native payload，使用统一RC |
| 枚举（含不带字段的变体） | `{ i64 编号, 负载 }` | 负载是「该枚举最宽那一支」的字段类型，没字段时填零 |
| 带字段的变体 `E.V(f…)` | 同一个 `{ i64, 负载 }` | 编号 + 字段 |
| `Result<A, B>` | `{ i8 tag, 成功值, 失败值 }`：两支各有自己带类型的位置 | `tag` 1 = Ok，0 = Err；`B` 必须是 enum |
| `Fn<A, B> -> R`（闭包） | `{ ptr 函数指针, ptr 环境指针 }` | env有统一heap头，类型按实际capture布局，空capture为null |

**1.4内存实现**：值描述符与heap描述符分离，显式TempId/ScopeFrame覆盖所有临时、参数借用和拥有返回；只读类型表与迭代drain负责释放，`test --leak-check`逐例检查对象/字节基线。详见[ABI契约](../specs/runtime-abi-1.4.md)。本节后面保留的v0.x代码段用于解释实现沿革，旧内存分配/表示细节以当前契约为准。

**1.6递归类型**：需要间接化的字段使用自动Box，语义Ty不变；构造、match、记录投影、相等、显示和常量共用声明字段mask。Box使用1.4的heap表和迭代释放，十万节点释放不会按链深递归调用。没有有限构造基底报T0457，见[规则](docs/recursive-types.md)与[验收](../specs/verifications/PHASE-1.6.md)。

**1.8集合值语义**：只保留List/Map/Set；更新返回新值并写成赋值，运行时在唯一持有时原地改、共享时分离一次；Map/Set按插入序遍历，`for k, v in m`两binder；全局`registry`删除，集合直接使用1.4的规范对象头与迭代释放。见[规则](docs/collections.md)与[验收](../specs/verifications/PHASE-1.8.md)。

**1.7浮点数**：AST/Token显式区分Float与Int，发射double算术/ordered比较，常量运算用IEEE语义折叠。四个转换共享locale无关文本解析/最短格式化，int_from_float的fptosi仅在安全分支；Float不产生RC边，Map值可用但键及Set元素禁用。见[规则](docs/floats.md)与[验收](../specs/verifications/PHASE-1.7.md)。

### 枚举只有一个布局——这是必须的，不是偷懒

看起来「不带字段的变体就是一个 `i64`」很省事，但它和带字段的变体冲突：
`-> Request` 声明的形参是枚举类型，而传进来的可能是 `Request.Get("/")`。
两者在同一个签名位置上必须是**同一个** LLVM 类型，否则 `verifyModule` 会整份 IR 拒掉
（报的是 `Call parameter type does not match function signature!`）。

所以一个枚举统一成 `{ i64 编号, 最宽负载 }`：不带字段的变体把负载填零，
带字段的把字段放进负载槽。代价是不带字段的变体不再是裸 `i64`；
好处是同一个枚举的两支在任何位置都能互换，`when r == Request.Stop`
只要 `extractvalue` 取第 0 个字段就能比。

同构的负载共用同一个 `StructType`——`StructType::get` 是 uniqued 的，
所以这里不用自己维护名字。

### `Ok` / `Err` 不再被擦掉

v0 里 `Ok(x)` **就是 `x`**，因为当时没有任何构造能观测到标签。v0.1 不一样了：

- `Result` 是独立类型，`tyMatches` 拒绝 `Result<Int, E>` 当 `Int` 用（反过来也不行）；
- 运行期是 `{ i8 tag, 成功值, 失败值 }`：两支各有自己带类型的位置；
- `thesis test` 据此打印 `Ok(2)` / `Err(0)`，所以 `half.ths` 的期望值也跟着变了。

`Ok(x)` / `Err(x)` 只知道自己那一支。上下文已经给出 `Result<A, B>` 时（返回类型、
形参、`let` 注解、`when` / `match` 的另一支），它直接就是那个类型；否则是一个**半成品**
（`Ty::resultPartial`）。半成品没有运行期表示：走到发射之前没被补全，报 `T0403`。

### `Result<A, B>` 的两支各占一个位置

2026-11-11 之前两支挤在一个 64 位的值槽里，所以只装得下 `Int`、`Bool` 和不带字段的枚举，
`Result<Text, E>`、`Result<List<T>, E>`、带字段的错误枚举全部写不出来；两支类型相同时
干脆没有标签，`Ok` 和 `Err` 在运行期分不开。现在的布局是：

```
{ i8 tag, <A 的 LLVM 类型>, <B 的 LLVM 类型> }      ; Unit 占一个 i8
```

- 不共用、不按位重解释：每一支取出来就是它声明的类型，`match` 直接 `extractvalue`。
- 没用到的那一支清零（不是 `undef`），以后按类型释放时读到的是 null。
- 代价是结构体比「挤一个槽」宽；换来的是原则 04 的签名第一次写得出来。
- `B` 必须是 enum（`T0402`）：错误是具名类型，不是字符串也不是整数。

见 `examples/result_payloads.ths`。

### `let` 的内存：`alloca` 全部排在入口块，可写的每次重新 load

`let` 是唯一需要栈上地址的构造，v0.3 起它可以被赋值。发射分两轮：

```llvm
define internal i64 @f(i64 %n) {
entry:
  %a = alloca i64, align 8
  %b = alloca i64, align 8
  store i64 1, ptr %a, align 4
  %a1 = load i64, ptr %a, align 4
  store i64 2, ptr %b, align 4
  %b2 = load i64, ptr %b, align 4
  ...
```

先把所有 `alloca` 发在入口块，再按书写顺序 `store` + `load`。写成 `alloca; store; alloca; store`
也能跑，但同一块里地址计算和它的 `store` 之间夹了别的指令，SROA / mem2reg 就要多绕一圈，
而且 `thesis emit` 的输出难看得多。

名字立刻读成一条 `load` 并放进 `scope_`，之后每个分支都用这条 `load` 的值。这意味着
**`let` 的值是只读的**（现在也没有赋值语句），所以这个 `load` 可以提升到声明处而不用关心分支合并——
将来要加「可变绑定」时，这里会变成整个后端最需要小心的地方（要么每支各 `load` 一次，要么 `phi`）。

**上面那一段是 v0.2 的写法，v0.3 改掉了。** 可赋值之后，「声明处 `load` 一次」就不再正确：
`scope_` 里那条 `load` 是声明时拍下的**快照**，赋完值它还指着旧值。现在的规矩是：

```llvm
  %x = alloca i64, align 8
  store i64 0, ptr %x          ; let x = 0
  store i64 5, ptr %x          ; x = 5
  %x1 = load i64, ptr %x       ; 每次读都重新 load
```

- 可写名字进 `writable_` / `slots_` / `slotTy_`，**不进** `scope_`；
- `Ident` 读到可写名字时每条都发一条新 `load`（`emitIdentValue` 是这个查表的唯一入口）；
- `scope_` 只留给形参和捕获值——它们不可赋值，读一次就够。

`load` 变多了，但 mem2reg 会把它们折叠回 SSA 寄存器，机器码和手写 `phi` 一样。
`emit` 打的是优化前 IR，所以那里看得见它们——**别拿 `emit` 当性能依据**。

这四个 map（`scope_` / `slots_` / `slotTy_` / `writable_`）都属于**当前函数**。
发射是递归的（闭包 thunk 是内层函数），所以 `emitFn` 和 `thunkFor` 都必须成套地
保存和恢复它们。少保存任何一个，内层函数里读一个外层名字就会发出指向**外层栈槽**的
`load`，`verifyModule` 报 `Referring to an instruction in another function!`——
这条错误在加可写名字时真的踩到了。

形参和捕获值不可赋值（`T0427`），所以它们永远不进 `writable_`。闭包捕获可写名字时，
捕获的是**执行到那一刻**的值：`emitClosure` 用 `emitIdentValue` 重新读一次栈槽，
而不是去看 `scope_`。

`alloca` 是 O2 的 SROA/mem2reg 消化掉的，最终机器码里没有栈槽；
`thesis emit` 打的是优化前的 IR，所以那里能看到 `alloca`——两件事不矛盾，别拿 `emit` 当性能依据。

### 循环：三个块 + 一条回边

`while cond body` 和 `for i in a..b body` 都展开成基本块，没有运行时辅助函数：

```llvm
  br label %while.cond
while.cond:                              ; 条件块
  %test = ...
  br i1 %test, label %while.body, label %while.end
while.body:                              ; 体
  ...
  br label %while.cond                   ; 体没自带终结指令时才补
while.end:                               ; 出口:循环之后的语句发在这
```

`for` 多一个 `for.step` 块（`i = i + 1`），并且**两端只求值一次**——两个值在进循环前
就成了普通指令，体里改上界不会让循环多走一轮。

`break` / `continue` 各压一个栈（`breakStack_` / `continueStack_`），所以只作用于最近一层。
两者的跳转目标不同，这是刻意的：`while` 的 `continue` 跳**条件块**，`for` 的跳**递增块**——
如果 `for` 的 `continue` 跳到条件块，`i` 就永远不增，循环变成死循环。

循环体是第二种「发射期作用域」（第一种是闭包 thunk）：`slots_` / `slotTy_` / `writable_` /
`scope_` 四个 map 一起保存和恢复。体里的 `let` 在 AST 里是 `ExprKind::Bind` 而不是 `Assign`，
两者形状相同（名字 + 值），分开是因为类型层的动作不同：`Assign` 查表、要求名字已存在且可写，
`Bind` 建表、每轮重新绑定。

两条纪律值得单独记住，都是实测踩出来的：

- **判断块有没有终结指令只能用 `getTerminatorOrNull()`**。裸 `getTerminator()` 取 `back()`，
  空块上是未定义行为，会返回垃圾指针——于是循环体第一条语句被当成死码跳过，整个体空着，
  而 `verifyModule` 只报「block does not have terminator」。
- **出口块不能提前补终结指令**。循环之后的 `otherwise → …` 还要接着发在出口块里。

### 闭包：两个机器字 + 一个按捕获清单建的结构体

闭包值的表示是固定的 `{ ptr, ptr }`：函数指针 + 环境指针。

```llvm
  %c = alloca { ptr, ptr }, align 8
  %env = alloca { i64 }, align 8              ; 捕获清单 = [n]
  %n.slot = getelementptr { i64 }, ptr %env, i32 0, i32 0
  store i64 %n, ptr %n.slot
  %closure.env = insertvalue { ptr, ptr } poison, ptr %env, 1
  %closure.fn  = insertvalue { ptr, ptr } %closure.env, ptr @f__closure_0, 0
  store { ptr, ptr } %closure.fn, ptr %c
  ...
  %fn  = extractvalue { ptr, ptr } %c1, 0
  %env2 = extractvalue { ptr, ptr } %c1, 1
  %ret = call i64 %fn(ptr %env2, i64 3)
```

三条规矩，都是踩过才写下来的：

1. **环境擦成 `ptr`**。调用点只知道「这是个闭包」，不知道它捕获了什么；擦掉之后
   「调用」永远是 `extractvalue; extractvalue; call` 三条，和具体环境无关。
   thunk 里再 `bitcast` 回自己的结构体——O2 之后那次 bitcast 是免费的。
2. **捕获按值拷进环境**。`let` 是只读的，所以闭包是可复制的普通值，没有生命周期问题。
3. **发 thunk 会搬走插入点**。thunk 是另一个函数，`thunkFor` 里的 `InsertPointGuard`
   负责还回来；两条 `insertvalue` 必须都在 guard 之外，否则会落进 thunk 的终结块。
   同一份源码里的同一个闭包节点只会发一次（`thunks_` 按节点地址查），
   否则模块里会出现两个同名 thunk。

捕获清单是**推断**算出来的：体里用到、外层有、且不是自己参数的名字，按名字排序。
它是一份可以逐字节比较的清单，所以 `unit.cpp` 直接钉住它。

### 类型为什么写在 AST 节点上

这是从 Rust 移植时唯一一处**结构性**改动。Rust 版用「节点地址 → 类型」的 HashMap，
那要求 AST 在编译期间不搬家；C++ 里 AST 装在 `std::vector<Expr>` 里，一次 `push_back`
扩容就把地址换了。所以现在推断结果直接写进节点的 `ty` / `hasTy`
（见 [ast.h](src/thesis/ast.h) 顶部那段注释）。副作用是好的：`run_examples` 不再需要
`&[&Expr]` 这种「为了保住地址」的签名，传指针的指针那类约束从类型系统里消失了。

---

## 4. LLVM C++ API：几条必须记住的规则

原来手写 IR 文本时，「两条规则」都集中在 `ir.rs` 的 `Val` 上。现在不拼字符串了，
坑换了一批，而且**都不报编译错、只在运行期错**，所以逐条写在这里。

1. **预编译包的断言是关掉的。** `BasicBlock::getTerminator()` 在「没有终结指令」时并不是
   返回 `nullptr`——断言版本会 `assert(hasTerminator())`，关掉断言之后它在空指令列表上取
   `back()`，返回一个垃圾指针。于是「这个块结束了吗」永远是真。发射器整个把 8 个
   example 编成了空函数体，`verifyModule` 还说 IR 是合法的。
   规则：**判空一律用 `getTerminatorOrNull()`**。
2. **建模块有顺序，写 IR 文本没有。** 发二元运算时是按名字 `getFunction("thesis_concat")`
   找运行时辅助函数，所以 `emitRuntime()` 必须排在函数体循环**之前**。
   找不到时 `CreateCall` 拿到的是空指针，症状是 IR 里凭空少几条 call 而不报错。
3. **校验放在优化之前。** 优化管线假定模块合法，非法 IR 进去通常是直接崩，
   用户看到的是「退出码 -1073740940」。`verifyModule` 失败时把 IR 一起打进诊断
   （`后端 bug:…\n--- 生成的 IR ---`），因为没有 `llc` 替我们吐这一段了。
4. **出码那一层只能用 legacy `PassManager`。** `TargetMachine::addPassesToEmitFile`
   只认 legacy。这不是历史包袱，是 LLVM 自己的 API 现状；优化那一层已经全是 NewPM。
5. **`setAlignment` 收 `llvm::Align`**，不是整数。全局字符串常量都定成 `Align(1)`，
   和 IR 文本里不写 `align` 时的默认值一致。
6. **`IRBuilder` 没有 `GetInsertParent()`**，要函数指针得写 `GetInsertBlock()->getParent()`
   （短路求值要就地新建 `rhs` / `join` 块）。
7. **头文件位置变了**：`llvm/Support/Host.h` → `llvm/TargetParser/Host.h`（取 triple 和宿主 CPU 名要用）。
8. **`/utf-8` 不是可选项。** MSVC 默认按 OEM 码页读源文件，中文诊断会变成乱码，
   而且是从 `const char *` 字面量开始就错——到 `printf` 那一步根本查不出来。
   它现在挂在 CMake 的**目录级**（`add_compile_options(/utf-8)`），不再逐个目标挂——
   逐个挂就漏一次，新加的测试目标又踩同一个坑，所以一次性覆盖本目录下所有目标。

### 官方 Windows 包的两个打包缺陷

- `LLVMExports.cmake` 引用了 `ZLIB::ZLIB` / `zstd::libzstd_shared` / `zstd::libzstd_static` /
  `LibXml2::LibXml2`，但这些库已经被静态吸进 `LLVMSupport.lib` 了。CMakeLists 里给四个
  `INTERFACE IMPORTED GLOBAL` 占位，否则 configure 阶段就断。
- 符号层面还是缺：`compressBound` / `compress2` / `uncompress` / 七个 `ZSTD_*`。
  `src/compat/compression_stubs.cpp` 给它们**会 abort** 的替身——压缩只在写 bitcode 和调试信息时
  才用到，这条路径我们不走，宁可炸也不要静默走错分支。唯一例外是 `crc32`：**它是真实现**，
  因为 COFF 出码要拿它算 checksum，链一个假的就是每个 exe 都坏。

### 递归深度

`main.cpp` 把整个 CLI 搬到 16 MB 栈的线程上跑。递归下降 + Pratt 的深度由源码的嵌套程度决定，
不该让 Windows 默认的 1 MB 栈成为语言的天花板。
搬线程还在，但不再是唯一保险：parser 现在对**表达式嵌套深度**设了上限 256
（`parser.h` 的 `kMaxNesting`），超过就报一条语法错——
`表达式嵌套太深（超过 256 层）`——而不是把栈耗尽崩掉（`thesis check` 直接崩、
没有任何诊断，那是没法给用户看的失败方式）。

### 崩溃退出码

`thesis run` / `test` 拉起的子进程如果是被 Windows 的异常码带走的（访问冲突是 `0xC0000005`），
退出码是一个高位为 1 的值。`toolchain.cpp` 的 `describeExitCode` 把这种值渲染成
`十进制 / 0x十六进制`，而不是让用户对着一个看不出来源的数猜；正常退出码原样打。
（父进程拿到的按 `DWORD` 重解释为 `int64` 的这一环没有专门用崩溃样本验证过。）

### 终端上的中文显示

程序写出去的一直是 **UTF-8 字节**——管道、文件、CI、VS Code 的终端都按 UTF-8 读，
一个字节都没改过。但 `cmd.exe` 默认 `chcp 936`，PowerShell 5.1 也一样，它们会把程序的输出
按 OEM 码页（936 = GBK）**再译一遍**：UTF-8 的「用法」是 `E7 94 A8 E6 B3 95`，按 GBK 读就成了
「鐢ㄦ硶」。这时乱码来自控制台，不来自编译器——`thesis -h > out.txt` 里是好的。

`src/thesis/out.cpp` 的规矩是绕开码页，而不是跟着它转码：

- **stdout 连着真控制台**（`_isatty` + `GetConsoleMode` 同时成立）→ UTF-8 解码成 UTF-16，
  用 `WriteConsoleW` 写出去，码页不参与；
- **重定向、管道** → 原来的 UTF-8 字节，一个字节都不变（`cli_tests` 断的就是这一份）；
- **Emscripten** → 接到 `emscripten_fwrite` 上。默认的 `std::cout` 和 C 的 `stdout` 是两份缓冲，
  `flush()` 管不到对方，网页里会看到行序错乱；接上之后只有一个出口。

单看 `_isatty` 不够：Windows Terminal / VS Code 的伪控制台里它是真，句柄其实是管道，
`WriteConsoleW` 会直接失败——`GetConsoleMode` 只认真控制台。

另一个坑在验证那边：`Start-Process -NoNewWindow` 起的进程**没有控制台**
（`GetConsoleMode` 为假），所以那种跑法测不到宽字符那条路，走的是 UTF-8 字节。
要测就得在真窗口里跑，或者把 stdout 接到 `CONOUT$`。

**还看到乱码时**，按顺序试：

```powershell
chcp 65001                     # 当前窗口切到 UTF-8（永久：注册表 Autorun 或 Windows Terminal 设置）
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8   # PowerShell 5.1 专用，只影响本窗口
```

`[Console]::OutputEncoding` 和 `chcp` 是两件事：前者管 PowerShell 怎么**读**外部程序的字节，
后者管控制台自己怎么**显示**。实测在 `chcp 936` 的窗口里，PowerShell 5.1 的
`[Console]::OutputEncoding` 仍然可能报 `utf-8`，所以两行都要确认。

显示上只剩一处限制：Windows 自带的 `conhost` 不显示 BMP 之外的字符（😀 之类），会成方框。
那是字体和 conhost 的事；重定向到文件/管道时这个字符完整保留。

---

## 5. `thesis test` 在编译器里怎么做

解释器可以逐条 example 求值。编译器不能——程序只能整体编译、整体运行一次。

做法是往**同一个 Module** 里额外发一个函数：IRBuilder 给每条 example 生成
「调那个函数 → `printf "<下标>\t<格式串>\n"`」，格式串按类型选：
`Int` / 变体用 `%lld`，`Text` 用 `%s`，`Bool` 用 `%s` 再 `select` 成 `"true"` / `"false"`，
`Unit` 只发一个裸 `"\n"`。`@main` 在有例子时调这个测试入口而不是调 `@thesis_main`。

用 `%lld` 而不是 `%ld`：`Int` 是 `i64`，而 MSVC CRT 的 `long` 只有 32 位，`%ld`
会读半个参数再按 32 位回绕——`2147483648` 打成 `-2147483648`。`%lld` 在三平台
的 CRT 上都保证至少 64 位。`println` 和测试驱动用的是同一个格式串，所以两处都要对，
`tests/cli.cpp` 里 `integers_beyond_32_bits_print_exactly` 把两边都钉住了。

跑一遍，把 stdout 按行读回来，每行切掉 `<下标>\t` 前缀，和 `describeExpr`
算出的期望值比。期望值那一边不跑程序：它的类型编译期就知道，直接算成文本
（`Text` 补引号、`Result` 保留 `Ok`/`Err` 标签、枚举变体换成编号）。

好处没变：**不需要第二条求值路径**。example 的调用就是普通函数调用，
走的是和 `run` 完全相同的代码生成，所以 `test` 顺带把代码生成也测了——
`unit_tests` 全绿不代表 IR 是对的，这 126 个 example 才是。

期望值的形状也跟着类型模型走：`Int` 写 `2`，`Result` 写 `Ok(2)` / `Err(0)`。
`Err(DivideError.Odd)` 里的变体在运行期是编号，所以写成 `Err(0)`——
打印名字需要一张运行期「编号 → 名字」表，而 `format.cpp` 的 `describeExpr`
只需要保证**期望值和实际值按同一套规则渲染**。

---

## 6. 诊断快照

`check` 的错误文案是这门语言最常被读到的一段文字，所以拿快照钉住：

```bash
cd F:\thesis-lang\cpp                       # 必须在项目根目录跑：快照里的路径是相对的
THESIS_BLESS=1 ./build/bin/golden_tests.exe ./build/bin/thesis.exe   # 重刷快照
./build/bin/golden_tests.exe ./build/bin/thesis.exe                  # 断言每条诊断还是原来的样子
```

**什么时候该重刷**：只在你**有意**改了诊断文案或输出格式的时候。刷完先看 diff 再提交——
这份快照从 JS 版 → Rust 版 → C++ 版一路传下来，两次换后端它都是验收条件。

夹具三类：

| 前缀 | 含义 | `check` | `test` |
|---|---|---|---|
| `ok-` | 合法，例子都对 | 通过 | 通过 |
| `okmis-` | 合法，但例子对不上 | 通过 | 失败（钉住 `期望` / `实际` 的排版） |
| `err-` | 编译错误 | 失败 | 失败 |

`golden.cpp` 还钉了夹具清单（`fixtures/` 里每个文件都必须正好有一条快照），改名或删文件立刻变红。
它自己实现了一个小 JSON 读写器（含 `\uXXXX` → UTF-8、`null` / `true` / `false`），所以测试二进制不引第三方库。
读不懂的字节会置 `bad` 并停止往下读——一份坏快照应当报错，不应当让测试进程转个不停。

每条快照除了文本还记一个 `diag_code`（§7），取法是同一条诊断再跑一次
`check --error-format=json`。于是 bless 的 diff 能回答一个以前答不了的问题：
这条改动是「换了措辞」（文本变、码不变）还是「报的已经是另一件事」（码变）。

两个和路径有关的细节，别顺手「统一」掉：
诊断行里的文件名保持 argv 原样（`fixtures/err-x.ths`，正斜杠），
而 `label()` 在 stdout 里会把相对路径转成 `fixtures\ok-main.ths`（Windows）。
这是 Rust 版就有的分工，快照把它当规格钉着。

---

## 7. 诊断码与结构化输出

同一条诊断有三种渲染，读同一组字段，所以「人在终端看到的」和「编辑器 / CI 解析到的」
不可能对不上：

| 命令 | 给谁看 | 长什么样 |
|---|---|---|
| `thesis check a.ths` | 人 | `a.ths:4:1: 不能用制表符缩进` + 源码行 + `^` + hint |
| `thesis check --error-format=short a.ths` | 编辑器、make | `a.ths:4:1: error[T0101]: 不能用制表符缩进` |
| `thesis check --error-format=json a.ths` | 工具 | `{"level":"error","code":"T0101",…,"rendered":"…"}` |

JSON 的字段顺序写死；`code` / `line` / `col` / `hint` 没有值时是 `null`，不是缺字段；
`intent` / `intent_line` 也一样（只有白名单上的码会填，见下面「码表」）；
`rendered` 逐字节等于 human 那一份。非 human 的输出一律不带颜色——转义序列混进
JSON 字符串里就没法解析了，所以 `mainCli` 只在 human 上套 `st.red()`。

### 码表

`src/thesis/codes.h` 是一张 X-macro 表，`X(名字, "T0101", 标题, 说明正文)`；
`codes.cpp` 用同一张表生成 ID / 标题 / 说明三个查询，所以三者不可能互相对不上。

编号是 `T0<阶段><两位序号>`，阶段就是流水线的阶段：01 词法、02 语法、03 规则、04 类型。
一旦写进快照和文档，ID 就是契约——**文案可以重写，ID 不能变**。这条纪律来自 rustc 的
`rustc_error_codes`：518 个 E-code，二十多年只增不改。

三条规矩：

- 后端 bug 和环境错误（clang 没找到、LLVM 抛出来的东西）**不在这张表里**。它们的码是
  `DiagCode::None`，JSON 里 `code: null`，短格式里连方括号都不写——意思是「这不是你的程序的问题」。
- 表里每一项都必须真的对应一条诊断。加一条不存在的码比漏一条更糟：用户 `explain` 到的
  会是一段编译器从来不发的说明。
- 加码不许动 `format()`。`unit.cpp` 里 `code_does_not_touch_the_human_rendering`
  和 111 条快照一起守这一条。

`codes.cpp` 里另有一张**白名单** `codeQuotesIntent`：名单上的码会把出错函数自己的 `intent`
原样渲染进人读诊断（多一段 `intent:` + 原文），JSON 也多 `intent` / `intent_line` 两个字段；
名单外的码这两个字段是 `null`，快照因此不会被无关的 `intent` 行污染。目前只有两条：
`T0431`（match 漏支）和 `T0450`（`intent` 点名了 `Enum.Variant`，`match` 却没写这一支）。
加进白名单之前先问一句：这条诊断是不是在说「你没实现自己写下的意图」？不是的话，`intent` 就是噪音。

```bash
thesis codes            # 全表：定宽编号 + 标题
thesis explain T0101    # 某一条的说明和改法
```

`explain` 的理由很朴素：发现不了的东西就没法用，而用户拿到 `error[T0101]` 之后总得有个地方去。

---

## 8. 怎么加一个特性（以 `match` 为例）

编译后端加特性的代价比解释器高，因为**每个新构造都要决定它在 IR 里是什么**。
下面这条链就是 `match` 真正走的那一遍，可以直接当成模板。

1. **词法** `lexer.cpp`：`match` 加进 `kKeywords`。一行。
2. **语法** `ast.h` + `parser.cpp`：`ExprKind::Match`，分支装在 `children`。
   扁平结构的好处在这里体现——不用新增变体类型，但 `exprKindName`、`ast_json.cpp` 的
   序列化、`format.cpp` 的打印都得跟着补；漏一个不会编不过，所以靠单元测试逐个覆盖。
3. **检查** `checker.cpp`：分支必须覆盖所有变体，或者以 `otherwise` 收尾。
4. **类型** `types.cpp`：推断 `match` 的结果类型（所有分支的公共类型，规则同 `mergeResultBranches`）。
   `Ok`/`Err` 的标签在 v0.1 已经留下来了（`{ i8 tag, 成功值, 失败值 }`），所以这一层的活变成了
   「按字段穷尽」而不是「先把标签找回来」。
5. **发射** `emit.cpp`：`builder_.CreateSwitch(tag, defaultBlock, n)`。
   注意它和 `let` 一样会碰栈上地址：分支各自算出一个值，要么统一 `alloca` + `store` 再读一次，
   要么用 `phi` 归一。**`let` 已经把 `alloca` 那套铺好了**（见 §3 末尾），照抄即可；
   唯一的坑是 §4 第 1 条——`CreateSwitch` 之后不要忘了给当前块补终结指令。
6. **测试**：`unit.cpp` 测推断，`fixtures/` 放一个样本并 `THESIS_BLESS=1` 刷快照，
   再往 `../examples/` 放一个**带 example 的**程序——那才是真正验证代码生成的地方。

---

## 9. 已知限制

语言层面和 `../INTERPRETER.md` §5 相同。实现层面这几条值得记：

- **`Result` 的两个分支必须是同一类表示**（见 §3）。`Result<Int, Text>` 报错。
- **`println` 只能打标量**。`Result` 和带字段的变体在 IR 里是聚合，塞进 `printf` 是坏 IR，
  所以现在直接报一条明确的错误，而不是打出一个地址。要值请先 `match`。
- **带字段的变体只能造、只能在 `match` 里拆**。`s.radius` 读不出字段：看签名只知道它是
  `Shape`，不知道是哪一支。同理，`when r == Request.Stop` 比的是**编号**，字段不参与比较。
- **列表可以造、传、返回、索引、取长度和遍历**。`list_get` 返回 `Option<T>`，越界、负索引和空列表给 `None`（1.9 去哨兵）；`for item in items` 已经编译成列表遍历。缓冲区已带 `refs|count|elemKind` 头并走引用计数（`thesis_list_new` / `thesis_list_retain` / `thesis_list_release`，见 [../memory-design.md](../memory-design.md) §3.6 第 3 步），`let` 重赋值、作用域和循环体退出都会减一；`Text` 元素在最后一份释放时递归释放。`test` 驱动能打印列表，但元素是 `Result` / 带字段的变体 / 闭包 / 列表时会明确报「打不出来」，而不是打一个地址。
- **导入支持文件可见性与 alias 命名空间；包依赖支持本地 manifest。** `pub fn` / `pub enum` / `pub const` 开启显式导出；没有 `pub` 的旧模块保留全导出。`import lib (name) as m` 限制可见名字，支持 `m.name()`、常量、类型与枚举路径。私有 helper 保留且按模块隔离；局部绑定按作用域解析。未加 alias 的可见名冲突报 `T0301`。import 限制为当前目录及子目录，规范路径不能经链接越界，深度最多 64、模块数最多 256。`thesis.toml` 的本地依赖按拓扑顺序隐式导入导出名字；工作区边界是顶层包的父目录，入口不能离开各自包根。manifest 上限 64 KiB，包深度 64、包数 256；拒绝绝对路径、重复键、未知段。目录扫描拒绝链接，深度最多 64、文件数最多 4096。远程 registry、版本约束、独立 `namespace` 声明和向上引用仍未实现。
- **`let` 的作用域是整个函数体**，没有嵌套块，也不能遮蔽（重名直接报 `T0301`）。
  这是因为函数体是一张「条件 → 结果」的表：分支里再开作用域，就让「这个名字在这里有没有定义」
  变成要看控制流才知道的事。参数和 `let` 共用一个命名空间。
  **循环体是唯一的例外**：它自成一作用域（体里的 `let` 活那一轮），
  循环变量也在那个作用域里，但不许和外层同名。理由见 [../loop-design.md](../loop-design.md) §5。
- **循环支持整数区间和列表遍历。** `for x in a..b` 的起点含、终点不含；`for x in xs` 遍历列表。`break` 不带值，也不能带标签跳两层。
- **`let` 是唯一用 `alloca` 的构造**，所以它也是唯一会在 `thesis emit` 里看到栈槽的地方。
  O2 的 SROA/mem2reg 把它消掉，最终机器码里没有栈槽——`emit` 的输出**不是**性能依据。
- **枚举的布局按「最宽那一支」算**。一个枚举里只要有一支带 `Text` 字段，整个枚举就是
  `{ i64, ptr }`——不带字段的变体也跟着占两个机器字。这是 v0.1 为了「同一枚举的两支在
  签名位置上同宽」付出的代价，等有了泛型或按值传递的内存模型再收。
- **Text 的长度和下标按码点算。** `text_len` / `text_slice` / `text_contains` /
  `text_from_int` / `text_to_int` 五个内建的名牌在 `imports.cpp`、签名在 `types.cpp`、
  发射在 `emit.cpp`、符号在 `jit.cpp`、实现在 `runtime/text.cpp` —— 和 `path_join`
  同一条路，漏一处只在链接期或 `run` 时才炸。运行期用和 `utf8.cpp` 相同的宽度判定，
  所以 `text_len("你好") == 2`；`text_contains` 返回 `bool` 而不是 `int64_t`，
  因为 `Bool` 在 IR 里是 `i1`，返 `i64` 会在 bitcast 上被校验器拦下。
- **`Text` 带引用计数，`s = s + x` 在唯一持有时原地追加**。`+` 的结果走可增长 `Text` 的所有权移交路径（2.4），
  所以循环里追加是**摊销 O(1)**（10 万次追加新增分配 < 64 次）；字面量是 `refs == -1` 的永久块，不计。
  1.4 起 `Text`、列表、聚合字段、闭包环境与临时值都由统一的按类型 visit / 迭代释放接管，
  `test --leak-check` 逐例断言对象数与字节数回到基线。
  （`Ty::Text` 仍然是一个裸 `ptr`，头在 payload 前面，`printf` / `strcmp` 那侧一个字节都没改。）
- **集合是普通计数对象，赋值走写时复制**。`emitBind` 把构造给出的计数 1 交给槽，
  `x = map_put(x, …)` 这类更新把本地槽的所有权转移进运行时更新入口，结果再存回槽；
  唯一持有时原地修改，共享时分离一次。形参、捕获与 `const` 是只读。运行时的全局 `registry` 已在 1.8 删除。
- **源码 formatter 已实现。** `source_format.cpp` 提供 `format` 与 `format --check`，规范缩进和字符串/注释外空白，保留 intent 原文且不写源文件；详见 [FORMATTER.md](FORMATTER.md)。`format.cpp` 继续负责诊断、example 比对和 JSON 转义。Option 的类型和打印限制见 [Option 文档](docs/option.md)；`?` 已在 2026-11-11 删除（[ROADMAP.md](../ROADMAP.md) §2.2），不再有早退写法。
- **模块级 O2，别的一律不做。** 常量折叠、寄存器分配、内联都来自
  `buildPerModuleDefaultPipeline(OptimizationLevel::O2)`，发射器自己不做任何优化。
  过程间优化靠的是**链接性**而不是管线：`declareFn` 把用户函数发成 `internal`，
  模块里唯一的外部符号是 C 的 `main`，于是内联器能把它想删的函数删干净。
  等有了模块/导入、要跨 `.obj` 链接时，这条得改成「按是否被导出决定」，
  或者在链后跑一次 `-internalize-public-api-list=main`。
- **`thesis emit` 打的是优化前的 IR**，也就是前端产出的形状——那才是可调试的东西。
  想看优化后的得自己 `opt -O2`。上面那条链接性改动在 `emit` 里只多出一个
  `internal` 关键字，指令数要等 `opt` 才看得出差别，别拿 `emit` 的输出当性能依据。
- **`@main` 是 C 的入口，签名是 `i32 @main(i32 argc, ptr argv)`**，用户的 `fn main`
  叫 `@thesis_main`——用户那个 `main` 是普通函数，按模块内的链接性发出去，C 的入口
  只负责把外面世界的东西递进来。递法是**按类型**，不按位置：能力形参（`Console` /
  `Fs` / `Env` / `Clock` / `Net` / `Process`）一律拿 `null`（2.1 定的「`null` 就是真的
  OS 能力」，每个能力同一个值，所以形参怎么排都对），`List<Text>` 形参拿
  `thesis_args_list(…, argc, argv)` 造出来的真命令行参数（不含 `argv[0]`，程序名不是
  这个程序的输入；`thesis run <文件> [程序参数…]` 把文件之后的位置参数原样转发给它）。
  要取命令行就必须从 C 入口拿到 `argc` / `argv`——这是 C 标准里唯一跨平台正确的取参
  办法，代价只有两处测试性路径跟着改（`jit.cpp` 的入口约定、`unit.cpp` 的一条断言）。
  形参和返回类型的规则由 `T0463 MainSignature` 在 check 阶段把关（形参既不是能力也不是
  `List<Text>`、有两个 `List<Text>`、返回类型不是 `Unit` / `Result<Unit, E>` 三处），
  入口包装只是照着递。
- **退出码有三个来源，三个数互不相同**：`main` 返回 `Unit` 或 `Ok` → **0**；返回
  `Err(e)` → 把 `e` 渲染到 stderr 再退出 **1**（渲染复用运行期的值打印器，所以
  `AppError.Io(IoError.NotFound("x"))` 就是它原本的形状）；运行时陷阱 → **70**（1.12 定的）。
  这条契约让「程序怎么失败」变成签名和返回值能回答的事，而不是靠约定。
- **`Int` 溢出是 wrapping**。`CreateAdd` 没带 `nsw`，溢出静默回绕，
  和 JS 版会变成浮点数的行为不同——这一点是有意的。
- **除以零是运行时陷阱，不再是未定义行为**。`/` 和 `%` 先把除数和 0 比一次：非零走
  `div.ok`，零跳进只调 `thesis_trap("除以零", 文件, 行, 函数)` 的块，然后 `unreachable`。
  `thesis_trap` 往 stderr 写两行——`thesis: 除以零` 和
  `  位置 <文件>:<行>，函数 <名字>`——再 `_Exit(70)`。所以 `thesis run` 跑 `n / 0` 现在
  退出码是 70，stderr 是那两行，不再打出垃圾数。三条出路里挑的是守卫 `trap`：改动最小，
  代价是这条路径拿不到 `Result`（和「错误是值」相违）；另两条没选——定义 `x / 0 = 0`
  会把 bug 藏进 0 里，让 `/` `%` 返回 `Result<Int, DivideError>` 最符合 LANGUAGE.md §1.4，
  但要先有具名错误类型和调用方的显式处理，代价是每次除法都得处理分支。要值就先自己判
  `when b == 0 → Err(…)`，再除。`MIN / -1` 走另一条 `div.overflow` 选择臂（除数换成 1），
  因为 `sdiv` / `srem` 在那一对上是未定义行为。
- **一个文件只报第一条诊断。** 前端每一段都是 `throw`，所以修一个错才能看见下一个。
  结构化诊断（§7）是这件事的前置条件：现在一条诊断已经是数据，剩下的把 `throw` 换成
  往 `vector<ThesisError>` 里 push，加词法器不抛 + 语法器恢复点。快照一次只能钉一条，
  所以这一步得连带改 `golden.cpp` 的形状。
- **只支持 LLVM 认的目标。** 用宿主 triple 找后端，CMakeLists 里链进
  x86 / AArch64 / ARM / BPF / RISC-V / WebAssembly / NVPTX；换平台不用改代码，
  但目标三元组查不到时会明确报错而不是退化成 JIT。

---

## 10. 性能

和 Rust 版比：少了一次 `llc` 冷启动、少了一次写 `.ll` 再读回来，IR 直接住在内存里。
`test`、`build` 与 `run --aot` 通过 `clang` 链接；`run` 默认走进程内 JIT（7.1），常驻 JIT 宿主的 IPC 入口已禁用。
`check` / `emit` / `tokens` / `ast` 连 LLVM 后端都不碰。

### 10.1 链接性这一组是实测的

样本是一个 40 个函数、`main` 把 40 个全加起来的程序（`Release`，宿主 x86-64，单次计时）：

| | `emit` 出来的 IR | `opt -O2` 之后 | `.obj` |
|---|---|---|---|
| 用户函数 `ExternalLinkage`（旧） | 178 条指令 / 45 个 `define` | 83 条 / 42 个 `define` | 1913 B |
| 用户函数 `InternalLinkage`（现在） | 178 条 / 45 个 `define` | **2 条 / 1 个 `define`** | **471 B** |

优化前的 IR 一模一样——差别全在链接性上。外部符号优化器不敢动：不能内联进调用方、
不能删「没人调」的函数（它可能被别的 `.obj` 引用）、也不能按常量折叠整个调用图。
改成 internal 之后，`f0(1) + f1(1) + … + f39(1)` 真的塌成了 `printf("%lld\n", 820)`。

这一条只影响代码大小和常量折叠的机会，不影响语义：死代码里写 `x + "hi"` 照样报错——
类型检查在 `types.cpp` 里对整个程序做，优化器删不掉的东西才轮到它管，删得掉的早就在前端被检查过了。

### 10.2 常驻 JIT 的历史测量（当前禁用）

以下测量与设计说明记录**常驻宿主**那条历史路径，不代表当前 CLI 行为。7.1 之后 `run` 改走**进程内 JIT**（不需要宿主，见 §10.3）；`--jit-host` 这个宿主入口仍然拒绝启动。重新启用宿主前必须修复端点身份验证、运行时符号注册、两路输出和 Windows `/MT` flush，并通过完整回归。

「编译」和「执行」拆开看，这个 40 函数样本：

| 命令 | 真实耗时 | 里面有什么 |
|---|---|---|
| `check` | 0.05 s | 进程启动 + 前端三段，不碰 LLVM |
| `emit` | 0.04 s | 再加上建模块，仍然不优化、不出码 |
| `run`（第一次，起宿主） | ~1.0 s | 宿主进程启动 + LLVM 目标初始化 + JIT 编译 + 执行 |
| `run`（之后，复用宿主） | **~0.04 s** | 写 bitcode + 跨管道 + JIT 编译 + 执行 |

`run` 原来每次都要付「clang 驱动 + 链接器」两次进程启动（约 0.46 s）。现在这条路上
**没有链接器**：IR 直接交给常驻宿主里的 ORC JIT。冷启动约 1.0 s 只付第一次，
之后每次 `run` 比原来的 `check` 还快——因为连目标文件的读回都省了。

宿主按「可执行文件路径 + 用户」做标识（`THESIS_JIT_ID` 可覆盖），所以：
同一份 `thesis.exe` 的多次 `run` 复用同一个宿主；换一份构建就自然是另一个宿主。
空闲 120 秒后宿主自己退出，下一次 `run` 会重新起一个。

### 10.3 `run` 为什么走 JIT，以及它的代价

这条路的理由是**链接对 `run` 没有语义价值**：用户函数全是 `InternalLinkage`，模块里
唯一的外部符号是 `@main`、`printf` 和 `thesis_*`，链接器几乎没有符号要解析，它只是
把一个 `.obj` 包进 PE 外壳、贴上 CRT 启动代码。

代价必须写清楚，这些是设计的一部分：

1. **`test` 不走这条路。** JIT 代码和宿主同进程，程序崩溃会把宿主一起带走；
   一个死循环的 `example` 不能把测试器挂掉。`test` 继续用 exe 子进程（要隔离，
   也要抓 stdout）。
2. **宿主是同一个 `thesis.exe` 的 `--jit-host` 模式**，发布物仍然只有一个二进制。
   地址是 `thesis-jit-<id>`（Windows 命名管道 / Unix domain socket），`id` 由
   「可执行文件路径 + 用户」哈希而来——**不能用 pid**，因为每次 `run` 都是新进程，
   pid 永远不同，复用就不会发生。
3. **宿主不继承客户端的句柄**（`bInheritHandles=FALSE`）。否则被 PowerShell / CI
   用管道拉起来的客户端退出后，上游还要等宿主释放那根管道才能收尾。
4. **运行时符号要显式注册。** `thesis.exe` 是 /MT 静态链接，`printf` 和 `thesis_*`
   只在它自己的符号表里、不在 DLL 导出表里，`DynamicLibrarySearchGenerator` 找不到。
   `jit.cpp` 的 `runtimeSymbols` 就是把链接器当年做的那件事重新写了一遍。
5. **stdout 要抓回来**，而且宿主的 fd 1/2 要在 `attach` **之前**换成 NUL：
   `attach` 会看 fd 1 是不是控制台来决定装哪个缓冲，装成 `ConsoleStdoutBuf`
   之后它缓存的是控制台句柄，`StdioCapture` 再换 fd 也不管用——两边争同一个
   控制台，单次 `run` 会变成两分钟。

启动耗时的固定验收在 `cpp/tests/bench/perf_budget.py`（2.9 的五条预算），横向对比在 5.3 的 8 组基准里；上面是手工测的一两个样本，够用来判断方向，不够当结论。

### Header dependency encoding on Windows

`build.cmd` sets the console code page to UTF-8 and selects a stable compiler language before CMake detection. This prevents localized MSVC `/showIncludes` output from being misread by Ninja. If an older build cache recorded zero header dependencies, clean that generated cache or regenerate compiler detection before rebuilding. A fresh configure and an AST-header touch/rebuild were verified during integration; `parser.cpp.obj` tracks `ast.h` and its other frontend headers.
