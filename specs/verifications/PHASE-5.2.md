# 工作包 5.2：提案流程（验收记录）

> 日期：2026-11-19。基线：`5cef4ab`（5.1 兼容条文合入之后）。
> 测试标准（[ROADMAP-DETAIL.md](../../ROADMAP-DETAIL.md) §7）：**一份模板；用它走完至少一个真实的提案。**
> 本记录逐条对照这条标准，列出文件、检查命令、真实结果与缺口。

## 0. 测试标准拆成三项

| # | 标准 | 本包的落点 |
|---|---|---|
| 1 | 一份模板 | [specs/proposals/TEMPLATE.md](../proposals/TEMPLATE.md) |
| 2 | 用它走完至少一个真实的提案 | [specs/proposals/0001-move-keyword.md](../proposals/0001-move-keyword.md)，状态 `rejected`，决定记入 [design-rulings.md](../../design-rulings.md) §10 |
| 3 | 流程本身写成可执行的规则（题目要求，不是 ROADMAP-DETAIL 原文） | [specs/proposal-process.md](../proposal-process.md) |

另外两条纪律也在这三项里被引用：

- [ROADMAP.md](../../ROADMAP.md) §7：**新语法先有设计稿**，格式照 [const-design.md](../../const-design.md)。
- [ROADMAP.md](../../ROADMAP.md) §4：每个决定回答两问（哪条原则变弱；有没有让卖点更强）。
- [compatibility.md](../compatibility.md) §5/§6/§7：I1–I12 清单、T1–T5 工具、1.0 前的破坏台账。

## 1. 交付物

| 文件 | 内容 | 状态 |
|---|---|---|
| `specs/proposal-process.md` | 目的、何时需要、角色、状态机、步骤、记录位置、5.1 冻结/`edition` 关系、两条快捷路径 | 新增 |
| `specs/proposals/TEMPLATE.md` | 照 const-design.md 的结构 + ROADMAP §4 两问 + B/G/S/D/L/I 分类 + 验收 + 已知不做 + 重开条件 | 新增 |
| `specs/proposals/0001-move-keyword.md` | 真实提案：显式转移关键字 `move x`；结论 **拒绝** | 新增 |
| `specs/proposals/0001-fixtures/baseline.ths` | 0001 §1.3 的基线夹具（今天合法、自动 last-use 的形状） | 新增 |
| `design-rulings.md` §10 | 0001 的决定记录（日期、链接、决定、理由、重开条件） | 追加 27 行，未改既有各节 |
| `specs/verifications/PHASE-5.2.md` | 本文件 | 新增 |

**没有改**：`ROADMAP.md`、`specs/STATUS.md`、`specs/compatibility.md`。见 §2.6。

## 2. 逐条检查

### 2.1 模板：结构照 const-design.md，且包含要求的六样东西

**命令**：

```text
grep -F "## 4. ROADMAP §4 的两问" specs/proposals/TEMPLATE.md
grep -F "### 5.3 G / S / D / L 编号" specs/proposals/TEMPLATE.md
grep -F "## 6. 验收标准" specs/proposals/TEMPLATE.md
grep -F "## 7. 已知不做" specs/proposals/TEMPLATE.md
grep -F "## 8. 什么会重开它" specs/proposals/TEMPLATE.md
```

**真实结果**：五条全部命中（`OK`）。模板另含 §1 问题、§2 候选、§3 选择、§9 决定记录，
与 const-design.md 的「问题 / 候选 / 选择 / 已知不做 / 验收」骨架对应。

**对 compatibility.md 的覆盖**：

| compatibility.md 的分类 | 模板里的位置 | 是否显式 |
|---|---|---|
| B1–B3 | §5.2 的勾选表 | 是 |
| G1–G10 | §5.3 的 G 行 | 是（编号占位） |
| S1–S12 | §5.3 的 S 行 | 是（编号占位） |
| D1–D7 | §5.3 的 D 行 | 是（编号占位） |
| L1–L9 | §5.3 的 L 行 | 是（编号占位） |
| I1–I12 | §5.1 与 §5.3 的 I 行 | 是（含 I10 方向、I1 语法边界） |
| T1–T5 | §5.4 的表 | 是 |

### 2.2 真实提案：用模板走完，结论与既有设计稿一致

**文件**：`specs/proposals/0001-move-keyword.md`，状态 `rejected`，决定日期 2026-11-19。

**必须有的段落，逐条对照**：

| 要求 | 位置 | 内容 |
|---|---|---|
| 问题 | §1 | `move x` 想解决「编译器保守、用户知道安全」；但 2.10 未接进发射器，没有可复现的失败程序 |
| 候选（自动 last-use / `move x` / 默认全部转移） | §2 | A 自动 last-use、B `move x`、C 默认全部转移；另列 D 借用检查器作为排除项 |
| 决定（拒绝） | §0、§3、§9 | `rejected`，三处一致 |
| 两问答案 | §4.1、§4.2 | 问一：原则 01（其次 06）；问二：没有，example 看不见拷贝次数 |
| 兼容分类（若接受是 G5；与 I1 的关系） | §5 | G5 + 条件；关键字形状叠加 G8/B1；S3；D3；I1 关系单独一段 |
| 验收（若接受会怎么写测试） | §6 | 正例 3 条、反例 4 条、命令、回归清单 |
| 已知不做 | §7 | 借用检查器、move-only 类型、`move` 闭包、析构承诺、默认全转移等 |
| 什么会重开它 | §8 | 自动 last-use 真实失败、第二实现/FFI、`edition` 所有权语义、上下文关键字 + 真实用户请求 |

**与既有设计稿一致**：`specs/last-use-design.md` §4 原文（第 203 行）：

```text
为什么不要求用户标注（`move x`）。这是「同一件事的第二种写法」——原则 01。
```

0001 的 §3、§4.1、§9 引用并复述了这条理由；结论同为**拒绝**。没有把拒绝写成接受，也没有在
「验收」里偷偷把 `move` 当作已接受的语法。

**流程状态**：

```text
draft ──reject──► rejected ──record──► design-rulings.md §10
```

`accepted → implemented → frozen` 这一段**没有被 0001 走到**，因为它是拒绝；见 §3 缺口 1。

### 2.3 流程文档：题目要求的六项

**命令**：

```text
grep -F "## 1. 什么时候需要提案" specs/proposal-process.md
grep -F "## 2. 角色" specs/proposal-process.md
grep -F "## 3. 状态机" specs/proposal-process.md
grep -F "## 4. 步骤" specs/proposal-process.md
grep -F "## 5. 记录位置" specs/proposal-process.md
grep -F "## 6. 与 5.1 冻结" specs/proposal-process.md
grep -F "### 7.1 实现细节" specs/proposal-process.md
grep -F "### 7.2 紧急修复" specs/proposal-process.md
```

**真实结果**：八条全部命中（`OK`）。对应关系：

| 题目要求 | 位置 |
|---|---|
| 目的 | §0、§10 |
| 何时需要（对照 compatibility.md §5） | §1（I1–I12 表；I10 方向；I1 语法边界；S2 修 bug） |
| 角色（提案人 / 评审 / 决定人） | §2 |
| 状态机（draft → accepted / rejected / deferred / withdrawn） | §3（另列 implemented / frozen 作为决定后的生命周期） |
| 步骤（写提案 → 两问 → 兼容分类 → 验收 → 实现 → 冻结记账） | §4.1–§4.7 |
| 记录位置（`specs/proposals/NNNN-*.md` 与 `design-rulings.md`） | §5 |
| 与 5.1 冻结/`edition` 的关系 | §6 |
| 紧急修复与实现细节的快捷路径 | §7.1、§7.2 |
| 不写日期承诺 | §0、§10；`grep -n "2026" specs/proposal-process.md` 无输出 |

### 2.4 文档代码块：`thesis check`

**扫描命令**（与 `cpp/tests/docs_blocks.cpp` 相同的围栏规则：只认顶格的 thesis 围栏，
`thesis-sketch` 不检查）：

```text
python - <<'PY'
# 从三个新文件抽出 thesis 代码块，逐个写临时 .ths，跑 thesis check
PY
```

**真实结果**：

```text
thesis blocks: 1
specs\proposals\0001-move-keyword.md:51 -> exit 0
failures: 0
```

夹具本身也单独跑了一遍：

```text
$ thesis check specs/proposals/0001-fixtures/baseline.ths
ok    specs\proposals\0001-fixtures\baseline.ths

1 个文件通过
```

块数统计：

| 文件 | `thesis` 块 | `thesis-sketch` 块 |
|---|---|---|
| `specs/proposal-process.md` | 0 | 0 |
| `specs/proposals/TEMPLATE.md` | 0 | 0 |
| `specs/proposals/0001-move-keyword.md` | 1 | 2 |

唯一一个 `thesis` 块是 §1.2 的 `with_marker` 基线（今天合法、自动 last-use 的形状）；
两个 `thesis-sketch` 块是 `move xs` 的假设正例/反例，**不是**今天能编译的语法，因此没有
伪装成 `thesis` 块。

**没有跑**：完整的 `ctest -R docs_blocks`。原因见 §3 缺口 3：本 worktree 没有 `cpp/build/`，
用的是主工作区已构建的 `F:/thesis-lang/cpp/build/bin/thesis.exe`；本包不改编译器，但这不是
一次完整的 CI 运行。

### 2.5 文档链接

**命令**：一段临时 Python（遍历五个文件的 Markdown 链接，按文件所在目录解析相对路径，
忽略 `http(s)`、`mailto:` 与纯锚点）。

**真实结果**：

```text
checked 42 relative links in 5 files; missing=0
```

五个文件：`specs/proposal-process.md`、`specs/proposals/TEMPLATE.md`、
`specs/proposals/0001-move-keyword.md`、`specs/verifications/PHASE-5.2.md`、`design-rulings.md`。

**compatibility.md 自己的链接**（只查不改）：

```text
compatibility.md links 6 missing ['reserved-words.md', 'reserved-words.md', 'regression-corpus/']
```

这三处缺失是 **5.1 的已知缺口**（保留字表与回归语料都还没做），不是本包造成的；
`compatibility.md` 对 `proposal-process.md` 的两处引用现在都能解析。约束要求不改
compatibility.md 的条文，所以这里只记录，不补文件。

### 2.6 约束文件没有被改

**命令**：

```text
git diff --name-only
git status --short
```

**真实结果**（提交前）：

```text
M design-rulings.md
?? specs/proposal-process.md
?? specs/proposals/
?? specs/verifications/PHASE-5.2.md
```

`ROADMAP.md`、`specs/STATUS.md`、`specs/compatibility.md` 都不在 `git diff --name-only` 里。
`design-rulings.md` 的 diff 只有末尾 27 行新增（§10），既有各节未改。

### 2.7 提交与工作区

见 §4 的提交表。工作区在最后一个提交后应为空（`git status --short` 无输出）。

## 3. 缺口（按重要性）

1. **`accepted → implemented → frozen` 没有被走。** 0001 是拒绝提案，流程走到
   `rejected` + design-rulings 记账就结束了。5.2 的标准「用它走完至少一个真实的提案」在
   **决定层面**成立；如果审阅者把「走完」理解为「接受并实现」，那本包还差一个被接受的提案。
   建议下一个真实提案（例如 5.1 的保留字表定稿）用模板走一遍 accepted 分支，把 §4.6/§4.7
   的实现与冻结记账也跑一遍。
2. **没有 CI 门。** 模板段落齐全、提案状态、相对链接这些检查目前是**一次性脚本**；
   `docs_blocks` 只检查 thesis 代码块，不检查提案是否填了分类、是否把拒绝写成了接受。
   建议后续加一个 `proposal_lint` CTest：编号连续、状态合法、`accepted/rejected` 必须在
   design-rulings 里有对应节、相对链接可达。未做。
3. **没有完整构建。** 本 worktree 没有 `cpp/build/`；`thesis check` 用的是主工作区已构建的
   `thesis.exe`。本包不改编译器/运行期，风险低，但 `ctest` 与 `docs_blocks` 全量没有在
   本 worktree 里跑过。建议合入前在主工作区跑一次 `ctest`。
4. **评审是自审。** 0001 的「评审」是单作者仓库里的逐条对照，不是独立的第二个人。
   流程 §2 允许这种形式，但 5.2 的「真实提案」如果要求外部评审，这里不够。
5. **`move` 的 G8 判定只有源码检查。** 本包用 `cpp/src/thesis/lexer.cpp` 的
   `kKeywords` / `kReservedWords` / `kForeignAdvice` 确认 `move` 不是关键字/保留字，
   但没有加一个 `let move = 1` 的夹具去实测「今天合法、作关键字后 B1」。这是提案 §5 的
   证据强度缺口；不影响拒绝结论，但重开时应该补夹具。
6. **5.1 的既有缺链仍在。** `compatibility.md` 指向的 `reserved-words.md` 与
   `regression-corpus/` 不存在；5.1 的保留字表与回归语料未完成。本包不补（约束禁止改
   compatibility.md 的条文），但它是 5.2 的「冻结记账」将来要落地的两个位置。
7. **`STATUS.md` 与 ROADMAP 仍写 5.2 未做。** 约束明确不让改这两个文件；需要主线在合入后
   统一更新状态列。本包只提供验收记录，不自行宣称阶段 5 完成。

## 4. 提交

| 提交 | 内容 | 哈希 |
|---|---|---|
| 1 | 提案流程、模板、0001、design-rulings §10 | `f663f5b` |
| 2 | 本验收记录 | `<待填：第二个提交>` |

> 哈希在提交后由报告补上；本文件不自我引用第二个提交的哈希，避免循环。
