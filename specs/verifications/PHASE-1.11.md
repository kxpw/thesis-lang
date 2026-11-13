# 工作包 1.11：诊断质量

状态：**完成（2026-11-13）**。实现基线 `763adff`（1.10 合并后）。三个提交：`047e81d`（T0450、中文化、行号）、`65bed4d`（夹具覆盖门）、`61cb149`（fuzz、explain 自证）。

## 规则

| 事项 | 本包之后 |
|---|---|
| `T0450` | 从错误降为**警告**（带 `intent` 原文与去重），ROADMAP §6 那个「intent 明确排除 `Shape.Rect`、代码用 `otherwise` 接住」的正当程序通过 `check`，只剩一条提示 |
| 泛型/trait 报错 | 全部改成中文，每条都带**行号**与 **hint**；新增 `Impl::genericErr` 与 `generics.cpp` 的 `raise` 兜底行号 |
| 无行号诊断 | 标准⑤：曾抛在 `line == 0` 的 21 处全部带上行号；`unit` 的 `language_diagnostics_always_carry_a_line` 守卫 |
| `codes.h` 早期说明 | `T0201/0301/0403/0407/0408/0412/0415/0418/0419/0450` 重写成当前语言；英文用户可见报错清零 |
| 码表与实现漂移 | `T0444` 改为真的报 `ListArity`；导入冲突改报 `T0442 ImportDuplicate`；删除两条无法触发的码 `T0453`（后端布局守卫）与 `T0454`（解析器先报 `T0202`） |

## 验收清单（对应 ROADMAP-DETAIL §1.11 测试标准）

- [x] ① §6 正当程序通过 `check`，只有警告：新增 `cpp/fixtures/ok-intent-warning.ths`；`unit` 的 `intent_contradiction_is_only_a_warning` 断言不抛错且 `typed.warnings[0].code == IntentContradiction`，JSON 里带 `intent`。
- [x] ② 每条码都有夹具，且由测试对照：`golden.cpp` 新增 `checkCodeCoverage`，`covered = golden diag_code ∪ 每个 fixtures/**.ths（含 phase0/phase1）实际报出的码（错误与警告都算）∪ kInlineOnlyCodes`，逐条遍历 `diagCodeAt` 并列缺失。实测 **80/80**；新增 43 个夹具。
- [x] ③ `explain` 正文里的写法抽出来确实触发/通过：新增 `tests/explain.cpp`，18 条「写法 → 最小程序 → 期望结果（该码或通过）」双向断言（说明里必须仍有这段写法，程序必须真的那样），并对全部 80 条说明断言含「改法：」。98 项检查全过。
- [x] ④ 没有英文用户可见报错：泛型/trait/imports/call/resolve/emitter/parser 的英文消息全转中文；`DEDENT/Dedent` 改成中文措辞；`grep` 复核源码里没有 ASCII 起始的诊断消息（仅剩 `cli.cpp` 的 JIT 内部消息，非语言诊断）。
- [x] ⑤ 没有行号的语言诊断数量为 0：21 处修正 + `unit` 守卫。
- [x] ⑥ 模糊测试 100 万输入：新增 `tests/fuzz.cpp`，随机器/随机字节 + 随机改写 `../examples` 与 `fixtures` 语料；`--iters 1000000 --mode check`、`--iters 1000000 --mode format` 各**零崩溃、零挂起、零无码异常**（约 23s / 21s）；给 `parseType`、`parseStmts` 补了嵌套深度保护。

## 实测结果

- **13 项 CTest 全部通过**（MSVC 285.27s；clang++ 23.1.5 268.39s）：phase3、generics、formatter、modules、collections_runtime、unit（138 条）、cli、golden（84 条快照 + 覆盖门 80/80）、typed_examples、memory、memory_jit、**fuzz**、**explain**。
- 夹具：43 个新增（21 个 lexer/parser/checker/type 码 + `T0444` + 其余），另加 `fixtures/phase1/importmod.ths` + `err-import-unknown-name.ths` 覆盖 `T0441`。
- `unit_tests` 138 条；`golden` 84 条诊断快照；`formatter` 语料仍幂等。
- 单文件行数上限仍满足；MSVC 与 clang 双编译无警告阻断。

## 未在本包内完成

- `LANGUAGE.md` 仍是旧文法描述，规格重写是 **1.13**（依赖 1.2–1.12）。
- 除零/越界陷阱与 70 号退出码是 **1.12**；trait 解冻是 **4.3**。
- fuzz 的 watchdog（挂起检测）没有加：默认迭代数在 CTest 内几秒跑完，100 万次的手动运行已完成且未观察到挂起；跨平台看门狗留待需要时常驻 CI 时再补。
