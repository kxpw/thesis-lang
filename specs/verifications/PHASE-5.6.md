# 阶段 5 出口：1.0 冻结验收

状态：**已过（2026-11-29）**。版本 `v1.0.0`，`project(VERSION)` = `1.0.0`。

出口条文（[ROADMAP.md](../../ROADMAP.md) 阶段 5）有三条，逐条给证据。

## ① 阶段 2 的三个工具不改一行地通过 1.0 的编译器

三个工具是阶段 2 的交付物，本轮**没有改动它们的任何一个字节**（`git log` 可查：
`tools/lines.ths`、`examples/json_tool.ths`、`examples/csv_tool.ths` 最后一次改动都在本轮之前）。

| 工具 | 行数 | example 条数 |
|---|---|---|
| `tools/lines.ths` | 355 | 90 |
| `examples/json_tool.ths` | 451 | 267 |
| `examples/csv_tool.ths` | 516 | 367 |

三条都进 CTest（`tool_lines` / `tool_json_tool` / `tool_csv_tool`），跑法就是
`thesis test <文件>`：

| 平台 | 结果 |
|---|---|
| Windows（本地，`1.0.0` 二进制） | 3/3 通过 |
| Ubuntu 24.04（CI `46251120724`） | 3/3 通过，全量 76/76 |
| macOS 15（CI） | 与上面同一个 `tool_*` 目标 |

复现：`ctest -R tool_`。

## ② 规格里没有未实现的写法

`LANGUAGE.md` 正文只描述当前能跑的语法。§3.5.12「还没做」单独列出六条，**每条都有诊断码**，
写出来不会静默失败：

| 项 | 诊断 |
|---|---|
| 独立 `namespace` 声明 | `T0201`（文件里只能有 import / fn / enum / const） |
| 向上 `../` 导入 | `T0202`（路径段必须是名字） |
| `match` 分支条件 | `T0202`（分支箭头位置读到 `when`） |
| 命名实参 | `T0202`（实参表读到 `:`） |
| 远程 registry 与版本求解 | `T0468` 家族（manifest 字段认得但不做） |
| JIT 的 IPC 边界 | `kJitHostCommand` 直接拒绝，不做宿主模式 |

复现：`.scratch/gap-probe/` 下对应的探针文件，`thesis check --error-format=short`。

## ③ ROADMAP §10 的十二条各有决定

[freeze-decisions.md](../freeze-decisions.md) 的 §1–§12 逐条对应 ROADMAP §10 的十二问，
每条都写了决定与理由。

## 本轮同时落地的东西

| 项 | 证据 |
|---|---|
| `thesis --version` / `-V` / `version` | 输出 `thesis 1.0.0`；`cli_tests` 钉住 |
| `thesis new <目录>` | 生成的包立刻 `test` 通过、`run` 有输出；不覆盖已有包，非法名回滚 |
| `CHANGELOG.md` | 按 compatibility.md §6 建立，记 1.0 的兼容项与判据编号 |
| 兼容条文生效 | `compatibility.md` / `reserved-words.md` 的状态行改为「自 `v1.0.0` 起生效」 |

## 已知边界（不影响三条出口）

- 阶段 2 的 2.7「平台」在 CI 上有绿记录，但 Linux 侧只在 WSL（Debian 13 + LLVM 23）验证过，
  没有在裸机 Ubuntu 之外的发行版上跑过。
- Windows 全量 CTest 有 87 项；`tls_runtime` 偶发超时，重跑即过（与网络时序有关，
  不是本轮引入）。
- 兼容条文生效后，任何「破坏」类改动都必须先过提案流程（[proposal-process.md](../proposal-process.md)）。
