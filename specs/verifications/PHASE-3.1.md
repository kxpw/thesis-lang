# 工作包 3.1：机器接口

状态：**部分完成（2026-11-15）**。诊断那一半落地并被 CI 钉住；逐例结果那一半未做。

## 已落地

| 项 | 结果 |
|---|---|
| `--format=json` | ✅ `check` / `test` / `emit` 都收；它是 `--error-format=json` 的同义词，**两种写法输出逐字节相同**（`machineApiShape` 断言） |
| `kind` 与 `schema_version` | ✅ 每条诊断行末尾多这两个字段（放在末尾，早先字段位置不动，快照 diff 只多两行） |
| 公开的 schema | ✅ [docs/schema/diagnostics.schema.json](../../docs/schema/diagnostics.schema.json)（draft 2020-12）：`level` / `code` / `message` / `file` / `line` / `col` / `hint` / `intent` / `intent_line` / `fix` / `rendered` / `schema_version` / `kind` |
| CI 校验 | ✅ `tests/cli.cpp` 的 `machineApiShape`：跑 `check --format=json`，逐行取**顶层键**，断言 ① 每个键都在 schema 文件里有条目（schema 与代码不许漂移）、② 十一个必填键都在、③ `kind` 是 `diagnostic`、`schema_version` 是 `1` |
| 结构化改法 `fix` | ⚠ **只有警告带**（1.10 起就有）。错误没有 `fix`：`ThesisError` 还没有区间字段 |

## 未完成

**逐例结果的机器接口。** ROADMAP-DETAIL §3.1 要求 `thesis test --format=json` 每行一个
`{"kind":"example", …}`，带 `call` / `status` / `expected` / `actual` / `intent`。
现在的 `cmdTest` **不解析**测试结果：它把子进程的输出原样转发，而结果是那个子进程写进
`results.bin` 的二进制协议（`runtime/test_report.h`）。要做完必须：

1. 在父进程里按协议解析 `results.bin`（现在的渲染在 `test_report.cpp` 里，与解析器对称）；
2. 把每条记录渲染成一行 JSON，`kind` 用 `example`；
3. schema 加一个 `docs/schema/examples.schema.json`，并把 `machineApiShape` 扩成两份都校验。

这条路不复杂，但它是「协议两侧各写一遍」的活，本轮预算不够，**不做半成品**。

## 未做的另外两条

- **schema 版本与破坏性变更的规则**：`schema_version` 已经写进每一行，但「加字段不算
  破坏、删字段和改含义算」这句话还没有落成 5.1 的条文。
- **错误也带 `fix`**：需要给 `ThesisError` 加区间字段，并让「能自动修」的那些码填它。
  目前只有两三条警告带修复（1.10 的多余标注、1.11 的习惯写法）。

## 实测结果

- `ctest`：**18/18 通过**（`unit` 里那条 `rendered` 断言跟着改成不要求闭括号）
- `cli_tests`：通过，`machineApiShape` 在其中
- golden：**92 条**诊断快照重新 bless（只因每行末尾多了 `schema_version` 与 `kind`）
- `thesis test examples`：585 例
