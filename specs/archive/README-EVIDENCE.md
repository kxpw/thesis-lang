# 归档：2026-11-10 清理的 thesis-* 派生副本证据

`F:/` 根目录下曾有 34 个 `thesis-lang` 派生副本（worktree、clone、agent 草稿目录），
于 2026-11-10 清理，只保留 `F:/thesis-lang`。本目录保存其中**非二进制**的部分，
以便 `specs/bugs/` 和 `specs/verifications/` 中的引用仍然可查。

已删除的二进制（`*.exe`、`*.pdb`、`*.obj`、`*.lib`、`bin/`、`fresh-build/`）约占 169 MB，
可用 `cpp/build.cmd` 从当前 main 重新构建。

## 路径映射

历史文档里的 `F:/thesis-xxx` 现在对应本目录下的同名子目录：

| 文档中原路径 | 现位置 |
|---|---|
| `F:/thesis-phase3-b3-verify-tmp` | `./evidence-2026-11-10/thesis-phase3-b3-verify-tmp` |
| `F:/thesis-phase3-final-review` | `./evidence-2026-11-10/thesis-phase3-final-review` |
| `F:/thesis-final-review-B-recovery` | `./evidence-2026-11-10/thesis-final-review-B-recovery` |
| `F:/thesis-review-A-efde0df-08newknh` | `./evidence-2026-11-10/thesis-review-A-efde0df-08newknh` |
| `F:/thesis-review-A-measured-l5897f53` | `./evidence-2026-11-10/thesis-review-A-measured-l5897f53` |
| `F:/thesis-review-B-efde0df-vagirgom` | `./evidence-2026-11-10/thesis-review-B-efde0df-vagirgom` |
| `F:/thesis-phase3-review-67665a3-hc8ejggl` | `./evidence-2026-11-10/thesis-phase3-review-67665a3-hc8ejggl` |
| `F:/thesis-phase3-audit-2bf48c89-5uv3njqw` | `./evidence-2026-11-10/thesis-phase3-audit-2bf48c89-5uv3njqw` |
| `F:/thesis-all-branches-merge` | `./evidence-2026-11-10/thesis-all-branches-merge` |

`specs/bugs/*.md` 与 `specs/verifications/*.md` 中的 `F:/thesis-*` 是**当时**的绝对路径记录，
保留原样以维持证据的时间戳与可追溯性；查证时按上表换成本目录。

## unique-blobs-2026-11-10/：唯一内容

清理前已确认，所有被删副本中的源码 blob 都已存在于 main 历史中，只有以下内容不可重建：

| 文件 | 说明 |
|---|---|
| `iterators-verified__cpp_src_thesis_imports.cpp` | `d2da806` 分支上的 311 行旧版；main 现为 352 行 |
| `iterators-verified__cpp_src_thesis_types.cpp` | `d2da806` 分支上的 1663 行旧版；main 现为 2258 行 |
| `finish-formatter__build.cmd` | 加 `chcp 65001` / `set VSLANG=1033` 之前的旧版 |

需要时可直接 diff 对照，不必恢复整个分支。

## 关于 d2da806 与 d7f0c25

这两个 commit 技术上不是 main 的祖先：main 用内容等价但 SHA 不同的提交重做了一遍
（`570e853` 对应 iterators，`f0b168b` 对应 traits）。两个分支的树与 main 的对应提交
逐文件比对无功能差异，因此未保留完整 clone，只保留上面两个旧版源文件作为对照。
