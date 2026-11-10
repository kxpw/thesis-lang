# Phase RC 状态

> 短状态页：引用计数（RC）落地到哪一步、哪些已提交、哪些仍在工作区、哪些还漏。
> 设计理由与判据不在这里，在 [memory-design.md](../../memory-design.md) §0.5 与 §3.6。
> 快照时间与 measure 方式见文末；第 2–3 步一旦提交，本页的「未提交」标记要跟着改。

环境：Windows x64 · MSVC 14.51 · LLVM 23.1.5 · Release。

## 落地进度（memory-design.md §3.6）

| 步骤 | 内容 | 状态 |
|---|---|---|
| 1 | 句柄表安全释放：`thesis_collection_release` 先 `registry.erase` 再销毁 | **已提交**（`4487a17`） |
| 2 | `Text`：`refs\|size` 头，字面量 `refs == -1` 不计 | **已实现，未提交** |
| 3 | 列表缓冲：`refs\|count\|elemKind` 头，`thesis_list_new` / `thesis_list_retain` / `thesis_list_release`，递归释放元素；集合句柄同时接上 `thesis_collection_retain` / `thesis_collection_release` 计数 | **已实现，未提交** |
| 4 | 闭包 env 递归释放 | 未做 |
| 5 | 唯一所有者免计（可用性分析） | 未做 |
| 6 | 压力样例：长循环跑 100 万轮，RSS 走平 | 未做 |

两条容易漏读的改动：

- `thesis_list_allocate(count, size)` 已改名为 **`thesis_list_new(count, size, elemKind)`**（新增 `elemKind`）。
- `thesis_collection_retain` / `thesis_collection_release` 现在也对句柄计数，`registry` 从永久登记册
  变成**临时表**；`thesis_collection_live()` 供测试断言它回到 0。

## 仍然泄漏（明确列为剩余工作）

- 闭包体内的 `Text` `let`：语言上不可达（闭包体只能是表达式），`thunkFor` 的 owned 作用域只是前置铺垫，不是能观察到的泄漏点；
- 装在返回的 `Result` / `Option` / 枚举里的 `Text`（`ownValue` 不处理聚合）；
- 临时（非 `let`）的 `Text`（`thesis_concat` 的结果没有对应 release）；
- 闭包环境本身（捕获清单那块 env 只分配不释放）；
- 迭代器状态（`Iter` 不是 registry 句柄，`emitIterator` 显式跳过）；
- 自环图的环（按设计泄漏，见 memory-design.md §4）；
- `Text` 拼接仍是 O(n²)。

## 测得的套件规模

`ctest` 不在 PATH 上，下面是直接跑 `build\bin\<name>.exe <thesis.exe>`（工作目录 `cpp`）的结果：

| 目标 | 规模 |
|---|---|
| unit | 104 条，全过 |
| cli | 14 条 |
| golden | 28 条诊断快照 + fixture 清单 |
| phase3 | 131 条 |
| generic | 65 条 |
| iterator | 45 条 |
| module | 69 条回归 |
| formatter | 6595 项检查（26 文件语料） |
| collections_runtime | 集合运行时（句柄 / 列表 / `Text` 引用计数） |

另外 `thesis test ../examples`：25 个顶层 `.ths`、126 条 example 断言通过。

## 相关健壮性修复（同一批未提交改动）

- parser 对表达式嵌套设上限 256（`parser.h` 的 `kMaxNesting`），超过报语法错而不是栈溢出。
- Windows 崩溃退出码（如 `0xC0000005`）现在显示成 `十进制 / 0x十六进制` 的可读形式（`describeExitCode`），
  不再让用户对着一个看不出来源的数猜。**注意**：`thesis run` / `test` 的父进程是否真拿到
  高位为 1 的值取决于 `main.cpp` 的返回写法，这一条没有专门跑一个崩溃样本核实。
- `/utf-8` 改为 CMake 目录级 `add_compile_options`。
