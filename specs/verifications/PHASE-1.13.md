# 工作包 1.13：规格

状态：**完成（2026-11-13）**。实现基线 `4ad6b42`（1.12 合并后）。

## 规则

- **LANGUAGE.md 是唯一规格。** 新增 §3.5「实现现状」，把已经实现但规格没写的部分补齐：泛型函数/泛型枚举、记录与递归类型、`Float`、集合值语义与 `for k, v`、trait/impl（冻结到 4.3）、1.10 的「一种写法」、1.11 的诊断质量、1.12 的陷阱与退出码 70。
- **文档代码块分两种。** ` ```thesis ` 必须通过 `thesis check`（进 CI）；` ```thesis-sketch ` 是方向示意、不检查。程序片段（签名、表达式、文法）改用 ` ```text `，不伪装成可运行的程序。
- **被取代的设计稿加状态标记。** `memory-design.md`、`design-rulings.md`、`const-design.md`、`const-patch.md`、`loop-design.md`、`concurrency-memory-design.md`、`INTERPRETER.md` 开头都写明「以 LANGUAGE.md 与 ROADMAP 为准」。`INTERPRETER.md` §5（早期待办清单）删除。
- **文档不再叙述已删除的码。** 现行文档里 `T0453`/`T0454` 的引用（1.11 已删）清掉；`T0425`→`T0426`（注解不符）等含义漂移按码表改正。

## 修复的真实缺陷

`ROADMAP.md` §6 最后一条：用户 `fn text() -> Int` 被前端接受，发射器却按内建 `text` 调用，返回 0。现在**用户声明优先于内建同名**——`fn text() -> Int ... otherwise → 7` 的 example 真的返回 7。§6 的「未修」条目至此清零（标准⑤的条件之一）。

## 验收清单（对应 ROADMAP-DETAIL §1.13 测试标准）

- [x] ① 新测试目标抽出所有 `.md` 的 ` ```thesis ` 块逐个 `check`：`cpp/tests/docs_blocks.cpp`（CTest `docs_blocks`）。扫仓内 `*.md`、排除被 gitignore 的 `specs/archive`，抽出 **38** 个块，全部通过；并断言块数 ≥ 30（防止扫描器失效把测试变成空转）。
- [x] ② LANGUAGE.md 的 ` ```thesis-sketch ` 数量为 **0**（`grep -c` 实测 0）。固有片段（签名、元文法、body 片段）改为 ` ```text `；招牌例子、`import lib/math`、组合子块改成现行规则下能编译的自足程序。
- [x] ③ 文档里的诊断码都在码表里：`cpp/tests/docs_codes.cpp`（CTest `docs_codes`）扫现行文档 13 个文件、**80** 处引用，全部 `codeFromId` 命中；历史文档（ROADMAP 状态列、`specs/verifications`）不参与，因为它们按设计要叙述已删除的码。
- [x] ④ 文法产生式都有用户：`cpp/tests/grammar.cpp`（CTest `grammar`）直接读 ROADMAP-DETAIL §2 的 ` ```text ` 文法块，收集 **25** 条产生式，每条一个能 `parse` 的最小程序；`spawn`/`extern` 断言被保留词拦下（`T0206`）。文法块少于 20 条也会红。
- [x] ⑤ 阶段 1 四条出口：①LANGUAGE 代码块全过（`docs_blocks`）；②§6 状态列没有「未修」（本轮清零）；③三步失败不用 `?` 写成 `match` 嵌套（`examples/result_payloads.ths`，`test` 通过）；④百万轮 RSS 走平（1.4 实测，500 采样后恒定）。

## 实测结果

- **17 项 CTest 全部通过**（MSVC 186.77s；clang++ 23.1.5 188.65s）：原 14 项 + `docs_blocks`（38 块）、`docs_codes`（13 文件/80 处）、`grammar`（25 产生式）。
- `docs_blocks` 抓到的 14 个失败块全部处理：11 个片段改 ` ```text ` / ` ```thesis-sketch `（`concurrency-memory-design` 的 `spawn` 块），2 个（招牌例子、`load` 组合子）改写成能编译的程序。
- `ROADMAP.md` §6 的「未修」从 8 条降到 **0**；阶段 1 进度 12/14 → **13/14**。

## 未在本包内完成

- LANGUAGE.md 的散文仍是原有的结构 + 新增的 §3.5，没有做一次彻底的编辑重排；§2「设计思想」、§8「与 Rust/Python/Go 的关系」保持原样。
- 文法现在有三个落点（ROADMAP-DETAIL §2、`parser.h` 头注释、本文件）；`parser.h` 的注释仍停在 v0.6（没有泛型/trait）。彻底统一文法文本属于后续文档工作，本包用测试钉住了「§2 的产生式都有用户」。
- `trait` 仍按 ROADMAP §2 冻结到 4.3：语法和语义都在，但规格只在这里登记，不再扩范围。