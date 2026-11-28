# 工作包 6.4：派生

状态：**完成（2026-11-19）**——`Eq` / `Show` 已落地，`Json` **只有语义设计、
实现明确未落地**（写 `derive Json` 报 `T0478`，不生成空实现）。

> **2026-11-28 补记**：`Json` 编码/解码已经落地——`Json.encode(self) -> Text` 由派生生成，
> 解码走内建 `json_decode::<T>(text) -> Result<T, JsonDecodeError>`，只支持非泛型具名枚举。
> 本页下面的状态行、§3 的夹具说明与 §4 保留 11-19 验收时的记录，现行语义以
> [derive-design.md](../derive-design.md) §4 为准。
设计稿 [derive-design.md](../derive-design.md) 先于实现合入；冻结决定见
[freeze-decisions.md](../freeze-decisions.md) §3。

## 范围

`ROADMAP.md` §3 阶段 6 的 6.4：「没有宏，JSON 编解码、相等、打印、数据库行映射
怎么来」；依赖 4.3（trait 解冻）。结论是**编译器内建固定派生**（`ROADMAP.md`
§10 第 3 条），只做 `Eq` / `Show` / `Json` 三样，不开放自定义。

`ROADMAP-DETAIL.md` §4.3 的三条测试标准逐条对照：

| 标准 | 结果 |
|---|---|
| ① trait 进 [LANGUAGE.md](../../LANGUAGE.md)，代码块过 L7 | **过**：§3.5.11 是正式条目，其中的代码块由 `docs_blocks` 编译 |
| ② 报错全部中文、带行号 | **过**：所有派生错误都是中文 + 行号 + hint，见下面 §3 的夹具 |
| ③ 派生出来的 JSON 编解码与 2.6 手写的结果一致 | **未做**：Json 实现未落地。这是**设计决定**，不是遗漏，理由见 §4 |

## 1. 落地的东西

| 层 | 改动 |
|---|---|
| 词法 | `derive` 从保留词升格为**真关键字**（`kKeywords`），从 `kReservedWords` 移出 |
| 语法 | `enum IDENT [类型参数] derive Eq, Show`，子句在声明行末尾；块里出现 `derive` 报 `T0478` |
| 类型检查 | `Impl::prepareDerives()`：校验名字 / 重复 / 泛型 / 字段前提，合成 `trait Eq` / `Show` 与每个 `(枚举, 派生)` 的 `impl`；派生方法标 `FnDecl::derived`，跳过 AST 函数体推断 |
| 发射 | `Emitter::emitDerivedFunction`：`Eq` 调 `equalityFor`（和 `==` 同一 helper），`Show` 调 `valuePrinterFor`（和 example 报告同一渲染器）并收成 `Text` |
| 运行期 | 新增 `thesis_format_sink_new` / `thesis_format_sink_finish`；JIT 符号表接线 |
| 导入 | `Eq` / `Show` 在合并前没有声明，解析器对这两个名字放行，留给 `prepareTraits()` 判定 |
| 文档 | LANGUAGE.md §3.5.11、reserved-words.md、freeze-decisions.md、本设计稿 |

## 2. 语义钉在哪

- **Eq 与 `==` 同一个 helper**：`Eq.equal(a, b)` 直接转调 `equalityFor(枚举类型)`，
  所以「不同变体先比标签、同一变体逐字段比较、递归枚举递归比较」不需要第二份定义。
  测试里 `examples/derive.ths` 的 `point_equal` / `tree_equal` 与 `==` 的 result 对齐。
- **Show 与 example 报告同一个渲染器**：`Show.show` 造 sink、调 `valuePrinterFor`、
  收成 `Text`。所以输出与报告里的值逐字相同：`Point.Make(1, 2)`、
  `Tree.Node(Tree.Leaf(1), Tree.Leaf(2))`。**这不是序列化格式**，形状随报告改进而变。
- **分发是普通的静态分发**：派生生成的是普通 trait 声明与 impl，`fn agree<T: Eq>`
  能约束到派生实现；保留 trait 名（用户声明同名 `trait Eq`）报 `T0478`。

## 3. 测试怎么钉的

| 项 | 内容 |
|---|---|
| `grammar` | 新增 `deriveClause` 行：`enum Box derive Eq, Show` 必须能 parse |
| `reserved_words` | `isKeyword("derive")` 为真、`isReservedWord("derive")` 为假；`fn derive()` 报 `TokenExpected` 且 message 含「关键字 derive」 |
| `unit` 正路径 | `derive_clauses_become_eq_and_show`：AST 保留两个派生名；推断后出现 `trait Eq` / `Show` 与带 `DerivedKind` 的 impl |
| `unit` 负路径 | `derive_rejections_use_one_diagnostic`：`Json` 未实现、`FloatArray` 字段、重复、未知名字、泛型枚举、写进变体块——六种全部断言 `DiagCode::DeriveUnsupported` |
| `unit` 发射 | `derived_show_reuses_the_example_renderer`：IR 里出现 `thesis_format_sink_new/finish` 与 `__thesis_equal_` |
| 夹具 | `fixtures/err-derive-json.ths`、`fixtures/err-derive-field.ths`；`golden` 快照 92 → **94 条**，两条都记 `T0478` |
| 例子 | `examples/derive.ths`：Eq 正/反、递归 Eq、Show、递归 Show、泛型 `T: Eq` 共 **8 条 example** |
| 内存 | `thesis test --leak-check examples/derive.ths`：8 个例子，0 个不平衡 |

实测（Windows，MSVC + 仓库内 LLVM 23.1.5）：

| 命令 | 结果 |
|---|---|
| `build.cmd`（全量） | 成功 |
| `ctest` | **37/37 通过** |
| `thesis test examples/` | **1033 条通过**（基线 1025 + `derive.ths` 的 8） |
| `thesis check --format=short fixtures/err-derive-json.ths` | `error[T0478]: derive Json 还没有实现` |
| `thesis explain T0478` | 正常给出一条码的解释 |

另外手工验证了 `pub enum` + `import` 的派生保留（导入的枚举 `Eq.equal` / `Show.show`
在调用方可用），但没有把它做成自动化用例，见 §5。

## 4. 边界：Json 未落地是设计决定

写 `derive Json` 在 `check` 阶段报 `T0478`，**不生成任何空实现**。理由：一个运行期
什么都不做的假派生会让「编解码已经接好了」成为谎话，错误推迟到数据坏掉才出现。

没有现在实现 Json 的硬理由：验收标准③要求与 2.6 手写实现一致，而 2.6 的
`Json` / `JsonError` 是 [examples/json.ths](../../examples/json.ths) 里的**用户级枚举**，
编译器没有稳定的内建目标类型可引用。先把 JSON 数据形状提升为编译器/标准库承诺的
类型（或定义一份双方都认的形状），派生 Json 才有可验收的落点；否则只能做出
「看起来像 JSON」的东西。重开的前置条件写在 [derive-design.md](../derive-design.md) §4。

其他边界：

- 只能派生**非泛型枚举**（4.3 不做泛型 impl）；
- 派生集合固定为 `Eq` / `Show` / `Json`，没有字段级配置、没有宏；
- `Show` 的文本不承诺稳定，机器可读格式留给 Json 或手写函数；
- `FloatArray`、闭包、能力不是可派生字段，在 enum 声明行就报错。

## 5. 遗留风险

1. **标准③仍然欠着**：Json 未实现，`ROADMAP-DETAIL.md` §4.3 的第三条验收没有关闭。
   在 JSON 目标类型定下来之前，不应把 6.4 标成「验收全过」——本记录明确区分
   「Eq/Show 完成」与「Json 未落地」。
2. **Show 与报告渲染器耦合**：报告渲染格式一改，`Show.show` 的输出跟着改，
   `examples/derive.ths` 会红。这是有意的（两处必须一致），但改报告时要预期这笔成本。
3. **异常路径的 sink 生命周期**：`thesis_format_sink_new` 的 builder 在正常路径由
   `finish` 释放；中途 trap 会漏掉一份，与 example 报告路径的既有行为一致，
   只在不正常退出时发生。
4. **导入派生的自动化缺口**：`pub enum` + `import` 的派生只做了手工验证，
   `fixtures/` 里没有对应夹具；将来若导入合并顺序变化，这条路径没有回归网。
5. **诊断码编号**：`T0475`–`T0477` 归 6.1（资源逃逸），6.4 用 **`T0478`**；
   6.1 合并时不要动这三个号，也不要复用 `T0478`。

## 6. 未完成项

- `derive Json` 的实现与「与 2.6 手写一致」的一致性测试（阻塞于 JSON 目标类型）；
- 导入枚举派生的自动化夹具（手工已过）；
- 数据库行映射派生：`ROADMAP.md` §10 第 3 条提过，但不在固定集合里，本包不做。
