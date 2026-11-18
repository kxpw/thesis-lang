# 独立工作包：线性时间正则三内建

状态：**完成（2026-11-19）**。设计依据 [stdlib2-design.md](../stdlib2-design.md) §5；
4.5 只定义了接口，本包把引擎、三个内建、测试与文档一起落地。

## 范围

`regex_match` / `regex_find` / `regex_replace` 三条**纯函数**内建，加一个自带的
正则引擎。没有能力形参，没有第三方依赖，没有网络。

```text
enum RegexError
  InvalidPattern(pattern: Text, at: Int)

enum RegexMatch
  RegexMatch(start: Int, end: Int, groups: List<Text>)

fn regex_match(pattern: Text, text: Text) -> Result<Bool, RegexError>
fn regex_find(pattern: Text, text: Text) -> Result<Option<RegexMatch>, RegexError>
fn regex_replace(pattern: Text, text: Text, to: Text) -> Result<Text, RegexError>
```

## 1. 为什么是自己写的引擎

本机没有 RE2 / PCRE / Oniguruma，也不联网取。更重要的理由是语义：回溯引擎的
最坏情况是指数级（ReDoS），而 thesis 的立场是「`example` 必须确定、可重放」。
一个「同一输入可能跑 1 ms 也可能跑 1 小时」的正则库不该进标准库。

实现是 **Thompson 构造 + Pike VM**（[runtime/regex.cpp](../../cpp/runtime/regex.cpp)）：
每个输入位置最多保留「程序里每条指令一个线程」，同一条指令在同一位置不可能有
两条线程。于是时间 O(n·m)、空间 O(m · 捕获组数)，**没有回溯可退化**。

三层各认一层事实：

| 层 | 输入 → 输出 | 不认识的构造在哪暴露 |
|---|---|---|
| 解析 | 码点序列 → AST（`Node`） | 解析期抛 `PatternError{at}`，不猜语义 |
| 构造 | AST → 指令数组（`SPLIT` / `CHAR` / `SAVE` / `BOL` / `EOL` / `MATCH`） | 超上限时带**原子**的位置 |
| 执行 | 指令数组 + 文本 → 捕获槽 | 不产生错误，只产生「匹配 / 不匹配」 |

优先级（左优先语义，和回溯引擎一致）由 `SPLIT` 的两支顺序决定：`a|ab` 在
`"ab"` 上取 `a`；`a*` 取最长。`regex_match` 用的是「把 pattern 包成 `^…$`」，
而不是「看 find 的区间是否覆盖全串」—— 否则 `a|ab` 在 `"ab"` 上会被误判为不匹配。

## 2. 支持的子集（引擎清单，别靠猜）

| 构造 | 写法 | 备注 |
|---|---|---|
| 字面量 | 任意码点 | UTF-8 输入按**码点**匹配 |
| 任意码点 | `.` | 除 `\n` 以外 |
| 字符类 | `[abc]` `[a-z]` `[^...]` `[a-]` | 末尾 `-` 是字面量 |
| 预定义集 | `\d` `\w` `\s` | ASCII 范围 |
| 单字符转义 | `\n` `\t` `\r` `\\`、`\.` `\*` 等标点自转义 | 非 ASCII 转义是 `InvalidPattern` |
| 锚点 | `^` `$` | 只认整个文本的开头 / 结尾 |
| 分组 | `(...)` | 捕获，编号按 `(` 出现顺序，最外层是 1 |
| 选择 | `a|b` | 左优先 |
| 量词 | `*` `+` `?` | 贪婪 |
| 有界量词 | `{m}` `{m,}` `{m,n}` | `m ≤ n ≤ 1000` |

**不支持**（解析器拒绝，`at` 是第一个看不懂的码点的下标）：

- 反向引用 `\1` … `\9`；
- `(?` 开头的任何东西（lookaround、非捕获组、命名组、注释组）；
- `\b` `\B` 边界断言、`\A` `\z` `\G`、`\uXXXX`；
- 递归、条件；
- 原子之后不成有界量词的未转义 `{`（想匹配字面 `{` 写 `\{`）；
- 量词套量词（`a**`）。

解析器拒绝的是**看不懂**的结构，不是「可能很慢」的结构 —— 后者在 Pike VM 里
不存在。所有拒绝都走同一条错误通道：`Err(RegexError.InvalidPattern(pattern, at))`。

## 3. 语义裁定（写下来，不靠猜）

1. **下标按码点**，和 `text_len` / `text_slice` 一致；非法 UTF-8 的字节按一个
   U+FFFD 计（和 `thesis_text_len` 的 `cpWidth` 同一张表）。`RegexMatch` 的
   `start` / `end` 是左闭右开，`end - start` 就是匹配到的码点数。
2. **`regex_match` 是整串匹配**。`^…$` 写不写都一样，没有第二套语义。
3. **`groups` 只装捕获组 1..n**，整串匹配由 `start` / `end` 表示；没参与的组是
   空串（`(a)(b)?` 匹配 `"a"` 给 `["a", ""]`）。
4. **`at` 的定位**：`\q` 报反斜杠的位置（转义整体是从那里开始的），`a**` 报第二个
   `*`，未闭合的 `(` / `[` 报开括号，`{m,n}` 的 `m > n` 报 `{`。指令数超上限
   （pattern 大到荒谬）报 0。
5. **`regex_replace` 替换所有不重叠匹配**，从左到右；替换文本里 `$0`–`$9` 是捕获组
   （`$0` = 整串），`$$` 是字面 `$`，其它 `$x` 原样保留，`$n` 超出组数给空串。
6. **空匹配的替换**按 Python 3.7+ 的规则推进：`regex_replace("a*", "baa", "-")`
   给 `"-b--"`。
7. **上限**：AST / 指令各 20000 个、分组嵌套 200、捕获组 64、重复上界 1000。
   超了是 `InvalidPattern`，不是崩溃 —— 数字写死并写进引擎头文件。

## 4. 接线

| 位置 | 改动 |
|---|---|
| `runtime/regex.h` / `runtime/regex.cpp` | 引擎与三个 `thesis_regex_*_raw` 原语（新）；错误只回报 `-1` / null + `at`，不认识枚举布局 |
| `src/thesis/imports.cpp` | 三个名字进 `builtinNameSet`（纯内建，不进 `isIoBuiltinName`） |
| `src/thesis/parser.cpp` | 需要时注入 `RegexError` / `RegexMatch` 两个声明（和 `net` 的注入同一套写法） |
| `src/thesis/types_call.cpp` | 三条签名与参数检查 |
| `src/thesis/emit_calls.cpp` | 分发到 `emitRegex` |
| `src/thesis/emit_regex.cpp` | `Result` / `Option` / `RegexMatch` 的 IR 组装（新） |
| `src/thesis/jit.cpp` | 注册三个原语地址（JIT 就是链接器） |
| `docs/stdlib/builtins.json` → `docs/stdlib/builtins.md` | 三条条目，由 `tools/gen_stdlib_docs.py` 生成（不手改生成页） |
| `examples/regex.ths` | 59 条可重放的例子 |

## 5. 验收

命令（在 `cpp/` 下；`LLVM_ROOT` 用绝对路径）：

```bash
export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
export CMAKE_BUILD_PARALLEL_LEVEL=2
cmd //c build.cmd

./build/bin/thesis.exe test ../examples
"E:/Microsoft Visual Studio/18/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe" \
  --test-dir build -R "regex|stdlib_docs|golden" --output-on-failure
```

真实数字（2026-11-19，本机）：

| 项 | 结果 |
|---|---|
| 构建 | 176/176 通过，无警告新增 |
| `regex_tests`（CTest `regex`） | 通过，CTest 记 0.03 s |
| ReDoS 回归 `(a*)*b` / 10 万字符 | **0.044 s**（预算 1 s；回溯引擎在这个输入上不会结束） |
| `stdlib_docs` | 通过；122 条内建 example 全部 check + test |
| `golden` | 通过（80 s 量级，含文档与快照比对） |
| `thesis test ../examples` | **1148 个例子通过**（基线 1089 + 本包 59） |

`cpp/tests/regex.cpp` 覆盖：字面量、`.`、字符类（区间 / 取反）、转义、锚点、分组与
嵌套编号、选择、三种量词与 `{m,n}`、`match` 的整串语义、`find` 的左闭右开、
`replace` 的 `$0`–`$9` / `$$` / 空匹配推进、UTF-8 码点下标、空 pattern / 空输入、
18 条非法 pattern 的 `at` 精确值（三个入口一致），以及上面那条 ReDoS 回归。

## 6. 没做 / 留给后续

- 不做零宽断言（`\b`、lookaround）与反向引用 —— 前者可以线性实现，但要先定
  「零宽匹配的 `end` 怎么算」；后者根本不能进线性引擎（要回溯或双向外加）。
- 工作包内的引擎不上 JIT 缓存：pattern 每次调用重新解析。热点是解析而不是匹配时，
  再考虑按 `(pattern 内容)` 缓存 `Program`；这需要先有「字符串内容哈希 + 上限」的设计。
- 大文本（GB 级）没有流式接口：`regex_find` 要求整段 `Text` 在内存里。
