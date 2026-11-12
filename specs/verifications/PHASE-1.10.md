# 工作包 1.10：一种写法

状态：**完成（2026-11-13）**。实现基线 `290fdca`（API 去哨兵、删组合子，1.9）。

## 语义

同一件事只留一种写法，习惯写法的每一步都给出一句能照着改的话。

| 事项 | 本包之后 |
|---|---|
| `Option` 的空值 | 表达式里只写 `None`。`none`、`None()`、`Option.None` 各报 `T0460`，提示写明替代写法；`match` 的模式里仍写全名 `Option.None`（那是变体位置，不是表达式） |
| 分支箭头 | `→` 与 `->` 都接受；`thesis format` 把分支里的 `->` 统一成 `→`，再格式化一次不变。函数签名与 `Fn<…>` 的 `->` 是返回类型箭头，保持不变 |
| 返回类型 | 必填。`fn f(n: Int)` 报新诊断 `MissingReturnType`（`T0204`），提示补 `-> 类型`，没有返回值就写 `-> Unit` |
| 多余的标注 | `let x: Int = n + 1` 这类「注解和推断出来的类型相同」的绑定给一条警告，带结构化修复（删除 `: 类型`） |
| 遮蔽 | 函数体里的 `let` / `const`、形参、闭包形参与**顶层 `const`** 同名：合法（内层优先），各给一条警告，写明顶层那个在第几行 |

### 习惯写法的专门报错（`T0205`）

`if` / `else`、`return`、`null` / `nil`、`try` / `catch` / `throw`、`var` / `mut`、`class` / `struct`、`async` / `await` 都进了关键字表，被当成普通名字时就报专门的那句话（如「thesis 没有 if：从几个结果里挑一个，写 `when 条件 → 结果`，最后一行 `otherwise → …`」），而不是「看不懂的 token」。

### 保留给将来的词（`T0206`）

`spawn`、`extern`、`derive`、`select`、`type`、`where` 现在是保留字（ROADMAP §10 第 7 条）：写进程序就报 `T0206`，提示「换一个名字；等这个语法落地后再用」。先占住名字，将来加语法时不会和用户已经写下的名字冲突。

### 警告基础设施

警告从「一行字符串」升级为结构化的 `Warning`：文件 / 行 / 列 / 消息 / 提示 / **可选的结构化修复**（`[fixLine:fixCol, fixLine:fixEndCol)` → `fixReplacement`）。`check`、`test`、`run` 的人读渲染不变（行尾 `(N 条警告)` + `warning: …`），`check --error-format=json` 额外逐条输出 JSON：

```json
{"level":"warning","code":null,"message":"`x` 的类型标注和推断出来的类型相同，是多余的","file":"…","line":4,"col":1,"hint":"…","fix":{"line":4,"col":9,"end_col":14,"replacement":" "},"rendered":"…"}
```

多余标注的修复只在初值**不依赖上下文**时给出（字面量、名字、运算、非空列表）；空列表、空集合、裸 `None`、分支表达式、闭包、任何调用都不提示——那些注解是必需的，不是多余的。

## 验收清单（对应 ROADMAP-DETAIL §1.10 测试标准）

- [x] ① 习惯写法每行一个反例夹具：`err-foreign-{if,return,null,try,var,class,async}.ths` 七个夹具断言的是专门那句话，`diag_code` 为 `T0205`；`err-reserved-word.ths` 断言 `T0206`。`None` 的三种错写另有 `err-none-{spelling,call,path}.ths`（`T0460`），返回类型另有 `err-missing-return-type.ths`（`T0204`）。`unit` 里的 `foreign_habit_keywords_get_their_own_message` 遍历全部 14 个习惯词，`reserved_words_are_rejected_as_names` 遍历全部 6 个保留词。
- [x] ② 写成 `->` 的分支经 `thesis format` 之后是 `→`，再格式化一次不变：`formatter.cpp` 新增 `when`/`otherwise` 与 `match` 分支两条 `exact()` 用例（含签名 `->` 不变）；`sameTokens` 对 `->`/`→` 视为等价。
- [x] ③ 仓库里全部 `.ths` 在新规则下通过或已改写：`examples/**`（33 文件）、`editor/vscode/samples/**`（10 文件）、`cpp/fixtures/**` 全过。17 个 `fn main()` 补 `-> Unit`；`examples/option.ths` 的 `none` / `Option.None` 表达式改写为 `None`。`specs/archive/**` 是冻结的历史证据快照，不参与构建与检查，未改动。
- [x] ④ 多余标注的警告在 JSON 里带结构化修复，应用修复之后 `check` 没有这条警告：`unit` 的 `redundant_annotation_warns_with_a_fix` 断言 `formatJson()` 的 `fix` 字段、应用修复后 `warnings.empty()`、以及「上下文必需的标注不提示」；`cli` 的 `warning_json_carries_a_structured_fix` 走真实 `check --error-format=json`，断言修复区间与替换文本，写完修复文件重跑不再有警告。
- [x] ⑤ 遮蔽三种情况各一条夹具，断言是警告不是错误且带行号：`ok-shadow-{let,const,param}.ths`（正夹具，`ok`）与 `unit` 的 `shadowing_a_top_level_const_warns_in_three_places`（断言行号与「第 N 行」文案）。同一作用域里的重名仍是 `T0301` 错误。

## 实测结果

- **11 项 CTest 全部通过**（约 196 秒）：`phase3`、`generics`、`formatter`（33 文件语料、14019 项检查）、`modules`、`collections_runtime`、`unit`（**137** 条，1.9 为 132）、`cli`、`golden`（**43** 条诊断快照，新增 15 条）、`typed_examples`、`memory`、`memory_jit`。
- **官方例子 33 文件、277 条断言全部通过**；`thesis test --leak-check ../examples` 为 **0 个不平衡**。
- 新增 15 个夹具：7 个习惯写法 + 1 个保留词 + 3 个 `None` 写法 + 1 个返回类型 + 3 个遮蔽（`ok-`）。`golden` 的 `fixture 清单完整` 断言通过。
- `thesis check ../examples`、`../editor/vscode/samples` 全部通过（仅有既有的「没有 example」提示）。
- 单文件行数上限仍满足：把表达式解析拆到新文件 `parser_expr.cpp`，全部 `cpp/src/thesis/*.{cpp,h}` 最长 `host.cpp` 891 行（`parser.cpp` 788、`parser_expr.cpp` 259）；无英文的用户可见新诊断。

## 迁移

- **`-> Unit`**：`examples/{import,interp,list,match,stdlib,text,when}.ths`、`editor/vscode/samples/{import,interp,list,match,when}.ths`、`cpp/fixtures/{interp,list,match,whenexpr}.ths`、`cpp/fixtures/mod/main.ths` 共 17 处 `fn main()` 补返回类型。
- **`None` 写法**：`examples/option.ths` 三处（`→ none`、`→ Option.None`、`absent_arg(none)`）与一条 intent 文案。
- **测试源码**：`unit.cpp` 的 `fn_with_null_intent_and_ret` 改为验证 `-> Unit` 的 JSON 形状 + `MissingReturnType`（`ret: null` 已不可能由语法产生）；`option_inference_and_typed_payloads` 与两条诊断用例、`modules.cpp` 的 `Option.None`/`none` 表达式改写为 `None`（`Option.None` 仅保留在模式位置）。

## 未在本包内完成

- **`LANGUAGE.md` 仍是旧文法的描述**（`none`、可选返回类型）。规格重写是 **1.13** 的工作项，本包只改实现与夹具，未提前改规格。
- 诊断码降级（`T0450`）、`codes.h` 早期说明重写、每码一个夹具、模糊测试属于 **1.11**；除零 / 越界陷阱与 70 号退出码属于 **1.12**。
