# 工作包 5.1：规格冻结

状态：**完成（2026-11-20）**。① 的条文由主线先合入（本记录只核对）；
②③④ 在本次工作包里落地。**只在 Windows 上实跑过**；Linux / macOS 没有验证。

## 范围

ROADMAP-DETAIL 5.1 的 ①–④：

| # | 测试标准 | 产物 |
|---|---|---|
| ① | 兼容承诺写成条文：语法、语义、诊断码、标准库各算什么是破坏 | [compatibility.md](../compatibility.md)（已合入） |
| ② | 保留字表定稿 | [reserved-words.md](../reserved-words.md) + `ctest -R reserved_words` |
| ③ | ROADMAP §10 的十二条各有写下来的决定 | [freeze-decisions.md](../freeze-decisions.md) |
| ④ | 回归语料：收集到那时为止所有公开 thesis 代码，之后每个版本都必须能编译 | [regression-corpus/](../regression-corpus/) + `ctest -R corpus` |

按任务约定，本工作包**没有改** `ROADMAP.md` 与 `specs/STATUS.md`（由主线统一更新），
也**没有改**编译器语义或词法行为。词法层唯一的改动是**只读枚举接口**（见 §2）。

---

## 1. ① 兼容承诺条文（核对，不是本次新写）

`specs/compatibility.md` 在主线的 `5cef4ab` 里已合入。本工作包做的是核对：

```sh
cd specs
wc -l compatibility.md
for p in G S D L I T; do printf "%s " $p; grep -cE "^\| \*\*${p}[0-9]+\*\*" compatibility.md; done
```

真实结果：

```text
306 compatibility.md
G 10
S 12
D 7
L 9
I 12
T 5
```

与文件 §8 自报的「合计 **58 条可判定条文**」（B1–B3 + 五个观察量、G10、S12、D7、L9、I12、T5）
一致。交叉引用也逐个对上了：

- **G8**（保留字方向性）→ [reserved-words.md](../reserved-words.md)，本工作包 ② 写完；
- **T4**（回归语料）→ [regression-corpus/](../regression-corpus/)，本工作包 ④ 写完；
- **T1/T2** 的边界：`api-diff` 判不了 S1–S12、D1–D7、L8，这一点在文里写明；
- **I11**（模块展开方式是实现细节）→ ROADMAP §10 第 10 条，与 ③ 第 10 条一致。

**没做到的部分**：§7「1.0 之前已经发生的破坏台账」是文档事实，没有逐条回放历史提交去验证；
B2（行为变了）本来就只能由 `thesis test` / `api-diff` 的 example 重跑判，本次没有对旧版本跑
example。条文承诺的是判定口径，不是「已经判过一遍」。

---

## 2. ② 保留字表定稿

### 2.1 文档

[reserved-words.md](../reserved-words.md)，357 行。先说清 ROADMAP-DETAIL §9 的
**「现有 24 个」已经过时**：1.0 前实际是 **27 个真关键字**（多出 `extern` / `library` /
`symbol`，4.1 引入），该文件与 `lexer.cpp` 才是权威。四个类别：

| 类别 | 个数 | 例子 | 能不能当普通标识符 |
|---|---:|---|---|
| 真关键字 | 27 | `fn` `intent` `example` `extern` `library` `symbol` | 不能 |
| 为报错保留的外来写法 | 14 | `if` `else` `return` `var` `async` `await` | 不能（报错带改写建议） |
| 为将来语法保留 | 5 | `spawn` `join` `channel` `send` `recv` | 不能（报错说「等语法落地」） |
| 内建类型名 + 能力名 | 16 + 7 | `Int` `List` `Result` / `Console` `Fs` `Net` | **能**（是普通标识符） |
| 构造名 | 4 | `Some` `None` `Ok` `Err` | **能**（不是关键字） |

每个类别都写了：当前清单、引入版本 / 工作包、G8 方向性、新增词的规则。G8 的方向性在
真关键字上有一个必须说清的细节：释放一个**真关键字**是破坏（它在语法里有位置），
只有「在旧版本里从不合法」的两类（外来写法、为将来保留）才能按兼容释放。这条写在 §2.3。

### 2.2 机器可读镜像

`cpp/src/thesis/lexer.h` 新增只读接口（不改变任何词法行为，`isKeyword`/`isReservedWord`
只是改成经由 `wordClassOf` 实现，结果与原来相同）：

```cpp
enum class WordClass { None, Keyword, ForeignAdvice, ReservedForFuture };
const std::vector<std::string> &keywordWords();
const std::vector<std::string> &foreignAdviceWords();
const std::vector<std::string> &reservedWords();
WordClass wordClassOf(const std::string &word);
```

内建类型名与能力名也导出成函数，供 §5 的双向测试用：

- `thesis::builtinTypeNames()`（`imports.h`，23 个：16 类型 + 7 能力）；
- `thesis::Ty::capabilityNames()`（`ty.h`）。

`imports.cpp` 里原来的局部 `builtins` 集合改为调用 `builtinTypeNames()` 派生的
`isBuiltinType()`，**行为不变**（`Map` / `Set` 仍走 `Ty::isCollectionName`，与改前一致）。

### 2.3 一致性测试

`cpp/tests/reserved_words.cpp`，注册名 `reserved_words`。它解析 `specs/reserved-words.md`
的表格，做**双向**断言：文档里每个词都在编译器集合里，编译器集合里每个词都在文档里；
§5 与 `builtinTypeNames() ∪ Ty::capabilityNames()` 双向比对；§6 只断言四个构造名**不是**
关键字（`builtin()` 把函数和构造名混在一起，没有单列的构造名接口，这是本期没有做机器
对拍的一处）。另有 `isKeyword` / `isReservedWord` / `foreignKeywordAdvice` 的抽查。

```sh
cd cpp/build
ctest -R reserved_words --output-on-failure
```

真实结果：

```text
1/1 Test #31: reserved_words ...................   Passed    1.83 sec
```

程序输出（`cd cpp && ./build/bin/reserved_word_tests.exe`）：

```text
§2 真关键字：27 个词，双向一致
§3 外来写法：14 个词，双向一致
§4 为将来保留：5 个词，双向一致
§5 内建类型名与能力名：23 个词，双向一致
§5 内建类型名与能力名：23 个，双向一致；§6 构造名：4 个，都不是关键字
保留字表：27 真关键字 + 14 外来写法 + 5 为将来保留，与文档逐词一致
```

行为抽查（`thesis check`，真实输出）：

| 输入 | 结果 |
|---|---|
| `let if = 1` | `thesis 没有 if：… 写 when 条件 → 结果 …` + hint「把 if / else 改写成 when / otherwise 分支表」 |
| `let spawn = 1` | `` `spawn` 保留给将来的语法，现在还不能当名字用 `` + hint「换一个名字；等这个语法落地后再用」 |
| `let fn = 1` | `这里应该是 IDENT，但读到了关键字 fn` |
| `let Int = 1` / `let Console = 2` / `let Some = 3` | 通过（只有「main 没有 example」的警告）；构造名与内建名都不是关键字 |
| `→ none` | `None 只有一种写法：这里写的是 none` |
| `→ None()` | `` None 只有一种写法：这里写的是 None `` |

---

## 3. ③ ROADMAP §10 的十二条

[freeze-decisions.md](../freeze-decisions.md)，351 行。开篇写明这是 **1.0 冻结记录**，
之后要改必须走**提案流程**（5.2 落地的 `specs/proposal-process.md`；本工作包**没有创建**
这个文件，compatibility.md 已经引用它，5.2 必须补上）。十二条每条四栏：**决定 / 理由 /
现状 / 什么会重开它**。逐条点名了依据：

| # | 决定 | 依据 | 状态 |
|---|---|---|---|
| 1 | `Text` 带长度 UTF-8 + `Bytes`，转换返回 `Result` | 2.3 / 2.4 | 已定 + 已实现 |
| 2 | 只有 `Int` / `Float`；`Decimal` / `BigInt` / `FloatArray` 内建；无隐式转换 | 1.7 / 7.4 | 已定 + 已实现 |
| 3 | 无宏；编译器内建固定几样派生，不开放自定义 | 6.4 设计 | 已定 + 实现待做 |
| 4 | 包用带来源的全名 | 4.2 | 已定 + 已实现 |
| 5 | 能力少而粗的七种；`Net` 未实现 | 2.1 / 4.5 | 已定 + 部分实现 |
| 6 | `edition` 字段只取 `"2027"` | 4.2 | 已定 + 已实现 |
| 7 | 关键字冻结 | 本工作包 ② | 已定 + 已实现 |
| 8 | example 只有「调用 ⇒ 期望值」；数据准备用顶层 `const` + 假能力；不做表格、不做 `forall` | [benchmark-design.md](../benchmark-design.md) 的三条决定 | 已定 + 语法已实现，文档待 5.4 |
| 9 | 原因用变体字段携带；调用栈只在运行时输出，不进类型 | 4.6 的约定 | 已定 + **实现待做** |
| 10 | 编译单元是包；接口 = 签名 + `intent` + `example` | 4.2 的编译单元接口决定 | 已定 + 增量编译待 6.8 |
| 11 | 结构化并发；函数不分两种颜色；§2.3 三态计数；资源是二等值 | 4.4 设计稿 | 已定 + 实现待 6.1 |
| 12 | 静态 trait；不做关联类型 / 泛型 impl；派生内建 | 4.3 | 已定 + 已实现 |

核对命令与结果：

```sh
grep -c "^## [0-9]" specs/freeze-decisions.md               # 12
grep -c "^\*\*决定\*\*：" specs/freeze-decisions.md         # 12
grep -c "^\*\*理由\*\*：" specs/freeze-decisions.md         # 12
grep -c "^\*\*现状\*\*：" specs/freeze-decisions.md         # 12
grep -c "^\*\*什么会重开它\*\*：" specs/freeze-decisions.md # 12
```

12 / 12 / 12 / 12 / 12，全部对上（不带冒号的 `^\*\*决定\*\*` 会多出一处：附录里的
「**决定**，不是『已经全部跑起来』」是正文，不是标题）。**没做到的部分**：第 8 条引用的
`specs/benchmark-design.md` §7 是设计稿状态，example 形态的正式文档条文要到 5.4
（文档）才补齐；第 9、10、11 条的决定是设计稿级的，对应实现分别在 4.6 / 6.8 / 6.1，
本次只写决定，没有实现。

---

## 4. ④ 回归语料

### 4.1 内容与冻结

[regression-corpus/](../regression-corpus/)，47 个 `.ths`，**按原相对目录**存放
（`files/examples/`、`files/tools/`、`files/benchmark/`），`examples/lib/math.ths`
与 `examples/import.ths` 的相对 import 结构保持原样。

| 来源 | 个数 | 说明 |
|---|---:|---|
| `examples/**/*.ths` | 45 | 全部公开示例（含 `lib/math.ths`） |
| `tools/*.ths` | 1 | 7.6 的 `build.ths` |
| `specs/benchmark/reference/thesis/wc-lines/solution.ths` | 1 | 基准包里唯一拼好的完整程序 |

`manifest.json` 记录每个文件的 `files/...` 相对路径与 sha256，冻结日期 2026-11-20。
[README.md](../regression-corpus/README.md) 写了政策：只增不改、不许删、路径就是导入结构、
按原结构追加、更新 manifest 后跑测试；失败分四类（哈希不一致 / 编译不过 / 条数不符 /
cwd 不对）并给出处理方式。**不含故意报错的夹具**：本目录的断言是「每个文件退出码 0」，
混进一个该失败的文件会把信号搅乱。

**没有收基准的 `thesis-src/`**：那 66 个文件是打包器的输入片段，不是独立模块。实测只有
`fragments/common.ths` 能单独通过 `thesis check`，其余 65 个缺依赖（`wc.ths` 引用
`common.ths` 里的 `bigger`）或按拼接后缩进写（`io.ths` 单独解析报 DEDENT）。收进来只会
得到「语料坏了」的假信号；打包后的 `reference/thesis/<task>/solution.ths` 才是完整程序，
本次只收了已有的 `wc-lines` 一份，将来 3.5 补齐参考实现时按「追加」加入。

### 4.2 测试

`cpp/tests/corpus.cpp`，注册名 `corpus`，工作目录 `cpp/`。断言顺序：

1. manifest 能解析、`files` 非空；
2. 磁盘 `.ths` 与 manifest 双向一致（清单有、磁盘也有）；
3. 每个 sha256 是 64 位小写十六进制，且重算结果与 manifest 一致；不一致时打印两侧哈希与
   「**语料是冻结快照，不要改它**。要加新代码，复制进 files/ 并在 manifest.json 追加一项。」；
4. 每个文件 `thesis check <绝对路径>` 退出码 0；非零时打印前 8 行 stderr。

不依赖网络，只起 `thesis check` 子进程。

```sh
cd cpp/build
ctest -R corpus --output-on-failure
```

真实结果：

```text
1/1 Test #32: corpus ...........................   Passed    4.37 sec
```

程序输出（`cd cpp && ./build/bin/corpus_tests.exe build/bin/thesis.exe`）：

```text
回归语料：47 个 .ths 全部通过 check，sha256 与 manifest 一致
```

**负向验证**（2026-11-20）：临时往 `files/examples/let.ths` 末尾加一个换行，
测试按预期失败并打印「语料是冻结快照，不要改它」；随后恢复原字节，测试重新通过。
当前工作区的 47 个文件与 manifest 一致。

---

## 5. 全量回归

构建：

```sh
export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
cd cpp && cmd //c build.cmd
```

新增的 `reserved_word_tests` / `corpus_tests` 编进 `cpp/build/bin/`，`thesis.exe` 正常链接。

`docs_blocks`（文档代码块检查）：

```sh
cd cpp/build
ctest -R docs_blocks --output-on-failure
```

```text
1/1 Test #18: docs_blocks ......................   Passed    6.16 sec
```

全量 ctest（32 个测试）：

```sh
cd cpp/build
ctest --output-on-failure
```

真实结果：**32/32 通过，0 失败，总耗时 待填**（下表为各测试实际耗时，按 ctest 输出抄录）。

<!-- FULL_CTEST_TABLE -->

---

## 6. 没做到 / 没验证的

- **平台**：只在本机 Windows（MSVC 14.51 / LLVM 23.1.5）构建并跑测试；Linux、macOS 没跑。
  `corpus.cpp` 用 `std::filesystem` 与绝对路径，理论上跨平台，但没有实跑证据。
- **① 的条文**不是本次工作包新写的（主线先合入），本次只核对条数与交叉引用；
  §7 历史破坏台账没有逐条回放。
- **② §6 构造名**没有单列的机器接口，测试只断言「4 个构造名都不是关键字」，
  没有做「编译器构造名集合 ↔ 文档」的双向对拍。
- **③ 第 8 / 9 / 10 / 11 条**是设计稿级决定，实现分别在 5.4 / 4.6 / 6.8 / 6.1，
  本次没有实现；`specs/proposal-process.md` 尚不存在（5.2 才创建，本工作包按约定不创建）。
- **④ 基准语料**只收 1 个完整程序（`wc-lines`），其余 63 份参考实现还没齐（3.5 之后的
  工作）；`thesis-src/` 的 66 个片段没有收，理由见 §4.1。
- **B2 / L2 / L3 / D1–D7** 不由语料判；本次没有对上一个发布跑 `api-diff`（还没有上一个发布）。
- 全量 ctest 的 `cli` 等测试会起子进程、依赖本机环境；本次在干净工作区跑，结果见 §5。
