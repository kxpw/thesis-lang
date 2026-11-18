# 工作包 5.4：文档

状态：**完成（2026-11-19）**。

## 范围

[ROADMAP-DETAIL.md](../../ROADMAP-DETAIL.md) §7 的 5.4 只有两条；
[ROADMAP.md](../../ROADMAP.md) 的同一行还多一句「官网的例子可搜索」：

| 标准 | 结果 |
|---|---|
| ① 教程里每个代码块过 L7 | ✅ `docs_blocks` 从仓库文档里抽出 **92** 个 `thesis` 代码块，全部 `thesis check` 通过（教程 9 个、从 Python 7 个、从 Go 11 个、其余文档 65 个） |
| ② 每个标准库函数的参考页由它的 `intent` 和 example 生成 | ✅ 编译器侧枚举 **106** 个内建名 = `builtins.json` **91** 条正文 + **15** 条显式排除；**106** 条 example 放进合成 `.ths` 过 `check` 与 `test`；`gen_stdlib_docs.py --check` 逐字节比对 **6** 个生成页 |
| ROADMAP.md 的「官网的例子可搜索」 | ❌ 没有官网，也没有搜索。这一句不在 ROADMAP-DETAIL 的测试标准里，如实记在这里 |

L7 的定义在 [ROADMAP-DETAIL.md](../../ROADMAP-DETAIL.md) §2 的表里：
「文档里每个 `thesis` 代码块跑 `thesis check`」。

## 1. 交付物

| 文件 | 行数 | 内容 |
|---|---:|---|
| [docs/tutorial.md](../tutorial.md) | 465 | 从构建到单文件脚本的 12 节；每个 `thesis` 代码块都是**完整文件** |
| [docs/from-python.md](../from-python.md) | 352 | 语法 / 错误 / 值语义 / trait / 测试 / 包 / 能力 / 并发 / 性能九节对照 |
| [docs/from-go.md](../from-go.md) | 578 | 同样的九节，另加 struct / 零值、interface、泛型、多返回值、`defer`、`go.mod` |
| [docs/stdlib/builtins.json](../stdlib/builtins.json) | 1270 | 内建参考的唯一事实来源：91 条正文 + 15 条排除，共 106 条 example |
| [docs/stdlib/builtins.md](../stdlib/builtins.md) | 1388 | 由 `builtins.json` 生成 |
| [docs/stdlib/json.md](../stdlib/json.md) | 537 | 由 `thesis docs` 从 `examples/json.ths` 生成 |
| [docs/stdlib/tabular.md](../stdlib/tabular.md) | 1211 | 同上（`examples/tabular.ths`） |
| [docs/stdlib/matrix.md](../stdlib/matrix.md) | 245 | 同上（`examples/matrix.ths`） |
| [docs/stdlib/traits.md](../stdlib/traits.md) | 25 | 同上（`examples/traits.ths`） |
| [docs/stdlib/math.md](../stdlib/math.md) | 15 | 同上（`examples/lib/math.ths`） |
| [tools/gen_stdlib_docs.py](../../tools/gen_stdlib_docs.py) | 235 | 两种生成方式 + `--check` |
| [cpp/tests/stdlib_docs.cpp](../../cpp/tests/stdlib_docs.cpp) | 279 | 覆盖门 + 把 106 条 example 真的跑一遍 |

编译器侧只加了**只读**的名单接口，没有改任何行为：

- `cpp/src/thesis/imports.h` / `.cpp`：`builtinNames()`（合并下面两张子表；
  `builtin()` 本身改成读 `builtinNameSet()`，语义不变）。
- `cpp/src/thesis/collections.h`：内建表从函数内 `static` 数组改成
  `collectionBuiltins()` + `collectionBuiltinNames()`，`collectionBuiltin()`
  照旧。
- `cpp/src/thesis/numeric_builtins.h`：名字表从一串 `if` 改成
  `numericBuiltinNames()`，`isNumericBuiltinName()` 读这张表。
- `cpp/CMakeLists.txt`：新增 `stdlib_docs_tests` 目标与 `stdlib_docs` 测试
  （`cpp/src/lsp/json.cpp` 直接编进来，不链 `thesis_lsp`）。

**为什么名单要从编译器侧导出**：抄一份到文档脚本里，迟早会漏掉新加的那个；
现在「文档漏了」是一条会红的测试，不是一次 review 的运气。

## 2. 两条标准怎么落的

### ① L7：文档块就是可编译的文件

`cpp/tests/docs_blocks.cpp`（1.13 起就有）逐块抽出顶格 `thesis` 围栏，
写成真实 `.ths` 再跑 `thesis check`。它对文档的硬要求是：**块里必须是完整文件**，
不能是片段。所以：

- `tutorial.md` 的每一块都自带 `fn` 头（需要时带 `enum`），抽出即可检查；
- `from-python.md` / `from-go.md` 的 thesis 块照同一规则写；Python / Go 片段用
  `python` / `go` 围栏，不参与检查；
- 调用点这类**不是完整文件**的写法用 `text` 围栏，同样不参与检查（教程与两页对照
  指南里各有一处 `match` 拆 `Result` 的片段，都是这个围栏）；
- 生成的库页面把裸 `example` 行围在 `text` 围栏里（`thesis docs` 原本发
  `thesis` 围栏，脚本逐行换掉）——那些行不是完整文件，不换就会被 L7 判失败。

`docs_blocks` 还顺手守住 3.2 的上限：`docs/AGENT-ONE-PAGER.md` 实测 **2199**
词元（上限 4000）。

### ② 参考页由 `intent` 和 example 生成

两种来源，两条路：

1. **五个用 thesis 自己写的库**（`json` / `tabular` / `matrix` / `traits` / `math`）。
   `tools/gen_stdlib_docs.py` 为每个库临时搭一个 `thesis.toml` + `src/main.ths`
   的包目录，跑 `thesis docs`，把输出规范化（换行、行尾空白、连续空行）后落盘。
   页面的每一节都来自源码里的 `intent` 与 `example`，没有手写段落。
2. **内建函数**。`docs/stdlib/builtins.json` 是唯一事实来源；`builtins.md` 由
   `tools/gen_stdlib_docs.py` 从它生成。JSON 不直接可信 —— 它要被
   `cpp/tests/stdlib_docs.cpp` 对着编译器名单核对，并且每条 example 都真的跑。

覆盖门（`stdlib_docs` 测试）逐条：

| 门 | 怎么判 |
|---|---|
| 编译器认识的每个名字有恰好一条记录 | `thesis::builtinNames()` 106 个名字；每个名字在正文里出现 0 次或 1 次、在排除表里 0 次或 1 次，不能两边都有、不能重复 |
| 两边都不在 = 漏了 | `内建 X 既没有正文也没有排除理由（文档漏了）` |
| 正文必须有非空 `signature` / `intent` | `asString` 检查；`signature` 必须含 ` -> ` |
| 正文至少一条 example | `examples` 非空；每条有非空 `call` / `expected` |
| 能力只能是五种之一（或 null） | `Console` / `Fs` / `Env` / `Clock` / `Process` |
| 生成页覆盖每个名字 | 正文名在 `builtins.md` 里有 `## 名字`；排除名在排除表里有反引号 |
| example 真的成立 | 106 条 example 合成一份 `.ths`（一条 example 一个 `probe_NNN` 函数），先 `check` 再 `test` |

合成文件里，能力函数默认传 `fake_*`（`fake_console()` / `fake_fs()` /
`fake_env()` / `fake_clock(0)` / `fake_process()`），JSON 里可以用 `fake` 字段
覆盖成预置了数据的假能力；`example_type` 给那些返回类型推断不出来的条目
（`map_new()` 这类无参构造）补类型。**期望值不是抄的：`thesis test` 会真的算一遍。**

## 3. 实测

构建（在 `cpp/` 下）：

```bash
export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
cmd //c build.cmd stdlib_docs_tests docs_block_tests thesis
```

```
[1/2] Building CXX object CMakeFiles\stdlib_docs_tests.dir\tests\stdlib_docs.cpp.obj
[2/2] Linking CXX executable bin\stdlib_docs_tests.exe
```

相关测试：

```bash
cd cpp/build
".../CMake/bin/ctest.exe" -R "stdlib_docs|docs_blocks|docs_codes" --output-on-failure
```

```
1/3 Test #18: docs_blocks ......................   Passed    9.56 sec
2/3 Test #19: docs_codes .......................   Passed    0.03 sec
3/3 Test #21: stdlib_docs ......................   Passed    0.30 sec

100% tests passed, 0 tests failed out of 3
```

直接跑测试二进制，拿到的数字：

```bash
cpp/build/bin/stdlib_docs_tests.exe cpp/build/bin/thesis.exe
# 内建 example：106 条全部通过 check 与 test
# 标准库参考：编译器名单 106 个，正文 91 条，排除 15 条

cpp/build/bin/docs_block_tests.exe cpp/build/bin/thesis.exe
# 一页说明：约 2199 个词元（上限 4000）
# 文档代码块：92 个 ```thesis 块全部通过 check
```

生成器自查：

```bash
python tools/gen_stdlib_docs.py --check
# 生成页一致：6 个文件        （退出码 0）
```

`--check` 真的是逐字节的。人为往 `docs/stdlib/math.md` 末尾加一个换行后：

```
以下生成页与生成器不一致（重新运行 python tools/gen_stdlib_docs.py）:
  docs/stdlib/math.md
（退出码 1）
```

还原后回到 0。CRLF 也会被算成不一致：生成器统一写 `\n`，比对前不做平台换行折算。

全量回归：

```bash
cd cpp/build && ".../CMake/bin/ctest.exe" --output-on-failure
# 100% tests passed, 0 tests failed out of 31
# Total Test time (real) = 297.83 sec
```

31 个目标全部通过（基线 30 + 新增 `stdlib_docs`）。

## 4. 发现并修掉的问题

1. **覆盖门的统计数字是假的。** `stdlib_docs.cpp` 用 `std::map::operator[]`
   查一个名字「在正文里出现几次」——`operator[]` 在键不存在时会**插入**一条默认
   值。于是 `documented` 和 `excluded` 在核对循环之后都被撑到 106 条，最后打印
   「正文 106 条，排除 106 条」，而 JSON 里实际是 91 + 15。门本身没有漏
   （`inDocs` 取到 0 仍然会报「漏了」），但**报告出来的数字对不上账**，而且以后
   有人按这个数去查会查错。改成 `find` 之后是真数：91 / 15。这条写在这里是因为
   它正是「文档生成」最该防的那类错误：看起来绿了，数字是假的。
2. **两处对 `Process` 的陈述过期。** `tutorial.md` §7 与 `from-python.md` §7 都还
   写着「`Net` / `Process` 只有名字、没有实现」，而 4.5 已经实现了 `Process`
   （`run_process` + `fake_process`）。已改成「五种能力可用（含 `Process`），
   `Net` 只有类型名」。`from-python.md` §9 的「没有 GC」也改成「没有**追踪式**
   GC；引用计数还在落地，有已知泄漏点」，与 `INTERPRETER.md` §2 一致。

## 5. 已知缺陷（没修，绕行 + 复现）

**`thesis check` 在 `Result<Bytes, E>` 的 example 期望值上段错误。** 最小复现：

```text
fn read_missing(fs: Fs) -> Result<Bytes, IoError>
  intent "读一个不存在的文件。"
  example read_missing(fake_fs()) => Err(IoError.NotFound("missing.txt"))
  otherwise → fs_read_bytes(fs, "missing.txt")
```

`thesis check` 没有诊断，进程直接崩（退出码 139）。`Ok(...)` 那一支不是崩溃，
而是 `ExampleNotConstant`——`Bytes` 没有字面量，也没有可折叠的构造，所以
`Result<Bytes, E>` 的期望值**两条路都写不出来**。

所以 `fs_read_bytes` 这一条在 `builtins.json` 里用 `probe` 覆盖：

- 文档正文与 `调用 => 期望` 保持原样（`fs_read_bytes(fs, "missing.txt") =>
  Err(IoError.NotFound("missing.txt"))`）；
- 测试改用同一个调用折成 `Bool`：`match fs_read_bytes(fs, "missing.txt")`，
  `Ok` → `true`、`Err` → `false`，期望 `false`。

这是**已知编译器缺陷的绕行**，不是把这一条静默漏掉：覆盖门仍然要求它在正文里、
`intent` 非空、调用真的跑过。没有在 5.4 里修的原因：改 example 的常量折叠属于
类型检查器的语义改动，要单独的工作包和全量回归，不该混在文档提交里。

**后续（阶段 5 合流时修掉）**：根因不在常量折叠，而在发射层——`emit_runtime.cpp`
从未声明 `thesis_format_bytes`，而 `valuePrinterFor` 在发射 example 驱动时按名字
取它，`mod_.getFunction` 返回 null、`CreateCall(nullptr)` 直接段错误（与 7.4 三个
数值格式化文档里记的是同一类 bug）。修复提交 `0b08675`：补声明、JIT 符号表补
`thesis_bytes_equal` / `thesis_format_bytes`，并新增 positive 夹具
`cpp/fixtures/phase1/ok-example-bytes.ths`。上面的 `probe` 绕行暂时保留；
下一次重生成标准库参考时可以改回直接写 expected。

## 6. 没做的

- **官网与例子搜索**（ROADMAP.md 那一句）：没有站点，也没有索引。生成器只产
  markdown；`thesis docs --output-format=html` 存在，但没有拿来生成页面。
- **按库的参考页只覆盖五个库**：`json` / `tabular` / `matrix` / `traits` / `math`。
  `examples/` 里其余文件（`files.ths`、`text.ths`、`collections.ths`、`numeric.ths`…）
  没有单独页面；它们用到的函数只出现在 `builtins.md` 的内建条目里。
- **两页对照指南的 example 没有逐个跑**：L7 只要求 `check`，92 个文档块全部过了
  `check`；`thesis test` 只在 `stdlib_docs` 里对这 106 条内建 example 跑。
  教程与对照指南里的 `example` 行通过了类型检查，但没有独立的「文档 example 全跑」
  门。
- **教程里的命令输出块（`text` 围栏）是手抄的**，没有自动比对。
- **没有生成 HTML / PDF**，也没有翻译版本。
- `docs/from-go.md` 的 Go 片段是按 Go 语义写的，**没有用 `go run` / `go vet`
  跑过**（本机没有 Go 工具链）；它们只作对照阅读，不是可执行测试。

## 7. 重跑这一包

```bash
# 1. 构建
export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
cd cpp && cmd //c build.cmd stdlib_docs_tests docs_block_tests thesis

# 2. 相关测试
cd cpp/build && ".../CMake/bin/ctest.exe" -R "stdlib_docs|docs_blocks|docs_codes" --output-on-failure

# 3. 生成器自查
cd ../.. && python tools/gen_stdlib_docs.py --check

# 4. 全量
cd cpp/build && ".../CMake/bin/ctest.exe" --output-on-failure
```
