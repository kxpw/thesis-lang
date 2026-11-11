# 工作包 1.0：拆文件、最小 CI、许可证

日期：2026-11-11。拆分前基线：`848eb0f`。不改变语言语法、类型规则或运行时语义，六条原则均不削弱；拆分为后续核心正确性工作提供独立落点。

## 实现

- `types.cpp` 拆成公共入口、类型解析、泛型、相容性、函数体规则、表达式推断、调用检查；`types_internal.h` 仅共享私有状态和声明。
- `emit.cpp` 拆成模块入口、LLVM 类型、运行时与计数、表达式、调用、函数体、测试驱动；`emit_internal.h` 仅共享私有布局、状态和声明。
- 全部 `cpp/src/thesis/*.{cpp,h}` 均不超过 1000 行，Windows CI 同时检查此限制。
- 新增 `.github/workflows/windows.yml`：Windows 2025 + MSVC，固定 LLVM 23.1.5 并校验官方发布资产的 SHA-256，构建、CTest、全部 example；根 README 增加主分支状态徽章。
- 沿用编辑器扩展的 MIT 许可证，根目录增加 `LICENSE`，版权归 thesis-lang contributors。

## 验收证据

- 拆分前：9/9 CTest 通过；195/195 example 通过。
- 统一 Release 构建通过；全部新增类型检查编译单元也已独立通过 MSVC 编译。
- 拆分前后递归遍历 `examples/**/*.ths` 的 **29 份原始 `thesis emit` stdout 字节完全相同**，包括 `examples/lib/math.ths`；全部退出码为 0。
- 仓库中可复验脚本：`python cpp/tests/verify_ir_equivalence.py --before <旧编译器> --after <新编译器>`。旧编译器需在改动前构建，脚本不规范化换行或 IR 内容。
- 机械校验：65 个 Emitter 类外方法文本不变；类型检查各段文本保持，原 Call 分支仅提取为函数并将该分支出口改成 return。
- `actionlint 1.7.12 .github/workflows/windows.yml` 无诊断；`git diff --check` 无空白错误。
- 拆分后：**9/9 CTest 通过**（107.27 秒），**195/195 example 通过**。基线与结果的测试数量一致。

## 远端验收

GitHub Actions 必须在推送或 PR 后运行。本次只修改本地仓库，没有向远端发布；因此暂未验证远端 Windows job 的绿灯，也不把 workflow 静态校验当成远端构建通过。路线图保留这一验收项。
