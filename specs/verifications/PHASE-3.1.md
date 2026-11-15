# 工作包 3.1：机器接口

状态：**完成（2026-11-15）**。诊断与逐例结果两半都落地，都被 CI 钉住。

## 已落地

| 项 | 结果 |
|---|---|
| `--format=json` | ✅ `check` / `test` / `emit` 都收；它是 `--error-format=json` 的同义词，**两种写法输出逐字节相同**（`machineApiShape` 断言） |
| `kind` 与 `schema_version` | ✅ 每条诊断行末尾多这两个字段（放在末尾，早先字段位置不动，快照 diff 只多两行） |
| 公开的 schema | ✅ [docs/schema/diagnostics.schema.json](../../docs/schema/diagnostics.schema.json)（draft 2020-12）：`level` / `code` / `message` / `file` / `line` / `col` / `hint` / `intent` / `intent_line` / `fix` / `rendered` / `schema_version` / `kind` |
| CI 校验 | ✅ `tests/cli.cpp` 的 `machineApiShape`：跑 `check --format=json`，逐行取**顶层键**，断言 ① 每个键都在 schema 文件里有条目（schema 与代码不许漂移）、② 十一个必填键都在、③ `kind` 是 `diagnostic`、`schema_version` 是 `1` |
| 结构化改法 `fix` | ⚠ **只有警告带**（1.10 起就有）。错误没有 `fix`：`ThesisError` 还没有区间字段 |

## 逐例结果（后半，已完成）

`thesis test --format=json` 现在在 **stdout** 上一行一个对象，靠 `kind` 分流：

| `kind` | 何时出现 | 关键字段 |
|---|---|---|
| `example` | 每条例子一行 | `file` / `fn` / `call` / `status`（`pass`/`fail`）/ `expected` / `actual` / `intent`；`--leak-check` 时多一个 `leak` 对象 |
| `output` | 程序自己往 stdout/stderr 写了东西 | `stream` / `file` / `text` |
| `summary` | 每次运行的最后一行 | `total` / `passed` / `failed`（以及 `leak_checked` / `leak_unbalanced`） |

设计上有两点值得记下来：

1. **程序输出不混进结果行。** 结果行是这份命令的产物，程序自己的 stdout 是它跑出来的
   副作用；两者都在 stdout 上，所以用 `kind` 分开，而不是靠「前面几行是结果」这种约定。
2. **编译不过的文件也要给出 `fail` 行。** 否则工具会看到「这个文件一条结果都没有」，
   分不清「没有例子」和「没编过」。

schema 在 [docs/schema/examples.schema.json](../../docs/schema/examples.schema.json)，
用 `oneOf` 把三种 `kind` 分开。CI 由 `cli_tests` 的 `machineExampleApi` 钉住：
每个出现的 `kind` 都在 schema 里有定义、例子行必填键齐全、`passed + failed == total`、
`total` 等于例子行条数、编译不过的文件确实给出 `failed:1`。

## 未做的两条

- **schema 版本与破坏性变更的规则**：`schema_version` 已经写进每一行，但「加字段不算
  破坏、删字段和改含义算」这句话还没有落成 5.1 的条文。
- **错误也带 `fix`**：需要给 `ThesisError` 加区间字段，并让「能自动修」的那些码填它。
  目前只有两三条警告带修复（1.10 的多余标注、1.11 的习惯写法）。

## 实测结果

- `ctest`：**18/18 通过**（`unit` 里那条 `rendered` 断言跟着改成不要求闭括号）
- `cli_tests`：通过，`machineApiShape` 在其中
- golden：**92 条**诊断快照重新 bless（只因每行末尾多了 `schema_version` 与 `kind`）
- `thesis test examples`：585 例
