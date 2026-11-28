# 递归类型与分配器优化（2026-11-23）

> 目标来自[扩展基准 §4](stdlib-extended-2026-11-23.md)：`record_tree_walk` 52.79 ns/节点
> 是 peer 中位数的 9.72×，`record_tree_build` 142.56 ns 是 1.82×。本页记录改了什么、
> 为什么安全、以及同机复测结果。

## 1. 结论

| 用例（ns/节点） | 改前 | 改后 | 变化 | 改前 / peer | 改后 / peer |
|:--|--:|--:|--:|--:|--:|
| `record_tree_walk` | 52.79 | 36.19 | **−31%** | 9.72× | **5.21×** |
| `record_tree_build` | 142.56 | 93.97 | **−34%** | 1.82× | **0.97×** |
| `record_field` | 1.07 | 1.01 | 持平 | 1.00× | 0.95× |
| `record_nested` | 0.58 | 0.52 | 持平 | 0.95× | 0.82× |

「改前」是 2026-11-23 19:35–19:44 的三轮 33 样本合并；「改后」是 21:43 之后同口径的
三轮 33 样本合并（[数据](records-optimized-2026-11-23.json)）。两次采样之间机器负载
不同，所以另做了同机交错 A/B（§5），结论以 A/B 为准。表里的绝对数字取自
[可复现构建](reproducible-builds-2026-11-23.md)修复之前；该修复只改产物里嵌的路径与
PE 时间戳，不改代码，但会让 AOT 布局与测量环境一起变，故此处保留当时读数、以 A/B 为判据。

## 2. 改动（3 处）

| 文件 | 改动 |
|:--|:--|
| `cpp/src/thesis/emit_expr.cpp` | `match` 的被匹配值若是**本函数的按值形参**（`llvm::Argument`、不可赋值、活到帧出口），只借不拷；该 match 的字段绑定也只借、不登记释放点。 |
| `cpp/src/thesis/emit_calls.cpp` | 非收养形参的实参按纯借用传递。旧代码为「被调方会释放」而保守 `retain` 一份，但本项目的非收养形参由被调方按借用处理、从不在出口释放（`emit_functions.cpp` 只给 `adoptedParams_` 建持有槽），所以那次 retain/release 是多余的。 |
| `cpp/runtime/memory.cpp` | 小块分配改成按**精确字节数**分桶的线程本地空闲链表（8–256 B，每桶上限、每线程 2 MiB 字节预算）；原实现 16 B 分桶 + 桶内线性扫描，递归树构造时每个盒子都要扫。记账、`--leak-check`、`THESIS_MEMORY_LIMIT` 语义不变。 |

被匹配值可借用的判据刻意收窄：只认当前函数自己的形参。`let` 绑定、闭包捕获、全局、
对绑定值的嵌套 `match` 都仍走原来的拷贝语义。借用出去的绑定一旦逃逸——返回、存入
List/Map/Set、被闭包捕获、交给被收养形参、赋给 `let`——都会经 `take()` 显式
`retain`（对借用值就是 `copyValue`）。`spawn`、FFI/extern、构造器实参仍走
`take`/`emitArgument` 的保守路径，跨线程与外部调用的所有权不受影响。

## 3. IR 证据（`f__tree_sum`，`thesis emit`）

| 指标 | 改前 | 改后 |
|:--|--:|--:|
| `thesis_retain` / `thesis_release` + 描述符 retain/release 调用 | 10 | **0** |
| `thesis_drain` | 3 | **0** |
| 40 字节聚合 store | 15 | **2** |
| `alloca` | 17 | **4** |
| 函数体指令行 | 70 | **19** |

`thesis_stack_check` / `thesis_frame_line` 各 2 次保持不变：那是探栈与诊断语义，不属于
本次优化范围。每个内部节点从「约 5–6 次 40 字节拷贝 + 10 次引用计数调用」降到
「一次字段读、零引用计数」。

## 4. 语义验证

- **逃逸路径**：新增临时用例（未进版本库）覆盖四种逃逸——按值返回 match 绑定、把两个
  绑定存进 List、把绑定捕获进闭包后跨帧调用、以及普通求和。`thesis test --leak-check`
  4 个例子全部通过、**0 个不平衡**。
- **泄漏对照**：`thesis test --leak-check examples` 用改前二进制与改后二进制各跑一遍，
  两边都是 **1868 个例子 0 不平衡**，失败集合逐项相同（10 个 `fixtures/tapes` 重放用例，
  改前就失败）。输出见 `.scratch/rec-opt/leak-base.log` 与 `leak-new.log`。
- **全量测试**：Release 构建后 `ctest` **84/84 通过**（156.81 s）。
- **JIT 与 AOT**：`thesis run`（JIT）与 `thesis build`（AOT）跑同一组逃逸用例结果一致。

## 5. 同机交错 A/B

用改前二进制（SHA-256 前 16 位 `79325b1d6f6360c5`，即基线采样所用编译器）与改后二进制
交替跑 `records`，各 11 样本、2 预热：

| 轮次 | 用例 | 改前 Thesis | 改后 Thesis | 改后/改前 | 改前 / peer | 改后 / peer |
|:--|:--|--:|--:|--:|--:|--:|
| 1 | record_tree_walk | 58.46 | 36.12 | **0.62** | 9.71× | 5.72× |
| 1 | record_tree_build | 148.77 | 105.99 | **0.71** | 1.71× | 0.98× |
| 1 | record_field | 0.97 | 1.04 | 1.08 | 0.99× | 0.92× |
| 1 | record_nested | 0.48 | 0.56 | 1.15 | 0.90× | 0.80× |
| 2 | record_tree_walk | 60.91 | 25.47 | **0.42** | 7.81× | 4.62× |
| 2 | record_tree_build | 151.89 | 77.95 | **0.51** | 1.71× | 0.95× |
| 2 | record_field | 0.98 | 0.97 | 1.00 | 0.93× | 0.99× |
| 2 | record_nested | 0.50 | 0.49 | 0.97 | 0.95× | 0.88× |

`record_field` / `record_nested` 在 1 ns 附近，A/B 两轮方向相反，属于噪声；
树的两个用例两轮都是明确下降。

补充一次配对 A/B（`tools/bench/stdlib/ab.py`，改前/改后编译器各构建一次，15 轮
`A,B / B,A` 交替，同一台带背景负载的机器）：

| 用例 | A(p25) | B(p25) | p25 B/A | 配对比值中位数 | B 更快的轮次 |
|:--|--:|--:|--:|--:|--:|
| record_tree_walk | 143.28 | 64.54 | **0.450** | **0.396** | **93%** |
| record_tree_build | 563.33 | 392.55 | 0.697 | 0.822 | 60% |
| record_field | 1.14 | 1.13 | 0.991 | 0.975 | 53% |
| record_nested | 0.62 | 0.63 | 1.016 | 1.004 | 47% |

walk 的改善在 93% 的轮次里方向一致、远高于同轮空对照的噪声（±12%），成立；
build 方向正确但只有 60% 轮次一致，属于「有改善、幅度需在安静机器上复核」。
同一轮的空对照与噪声底线见[可复现构建 §6](reproducible-builds-2026-11-23.md)。

## 6. 全量回归（75 项 + 扩展 14 项）

改后同口径跑了原 75 项与扩展 14 项各三轮 11 样本，合并后 33 样本/项：

| 数据集 | 改前（同轮 peer 比值） | 改后 | 高于 peer 中位数 |
|:--|--:|--:|--:|
| 原 75 项 | 34/75 达标 | 39/75 达标 | 34 → **39** |
| 扩展 14 项 | 9/14 达标 | 8/14 达标 | 9 → 8 |

**跨会话的绝对 ns 不能直接比**：两次采样之间机器负载明显不同（同一轮里 Python 端的
耗时能差 2×，Rust/Go 却基本不变）。按「同轮 Thesis/peer 比值」做负载归一化后，75 项里
25 项比值改善 >10%、36 项在 ±10% 内、14 项 >10% 变差；变差的全部是 1–20 ns 的廉价
用例（`floatarray_get`、`decimal_compare`、`int_from_float`、`list_has_hit` 等），
其中 `int_from_float` 与 `floatarray_slice` 在两对交错 A/B 里方向一致但幅度只有
1.1–1.2×，低于下面测出的构建级噪声。

### 构建不确定性与测量噪声（对判读的影响）

- **构建已经可复现**：本次优化之后另做了一轮修复（见
  [可复现构建](reproducible-builds-2026-11-23.md)）——产物里曾嵌着构建路径、PE 头里
  曾嵌着链接时间，现在跨目录/跨 checkout 的 exe 逐字节相同。A/B 从此只反映代码差异。
- **运行间噪声仍在**：两个**完全相同**的二进制交替各跑 10 次，`closure` 的 1–10 ns
  用例中位数也能差 16%（最小值一致）。因此小差距要看 min/p25 或多对交错的符号一致性。
- 本页 §5 的交错 A/B（`closure` 三项确认为同 IR 后归为噪声；记录树改善 30–44%，
  远大于该噪声，且 IR 与关池对照都能解释）因此成立。

## 7. 复现

```sh
python tools/bench/stdlib/run_all.py --modules records --samples 11 --warmup 2 \
    --output specs/perf/records-optimized-2026-11-23-run1.json   # run2 / run3 同理
python tools/bench/stdlib/merge_runs.py \
    specs/perf/records-optimized-2026-11-23-run1.json \
    specs/perf/records-optimized-2026-11-23-run2.json \
    specs/perf/records-optimized-2026-11-23-run3.json \
    --output specs/perf/records-optimized-2026-11-23.json
```

## 8. 边界

- 本项目没有「借用形参」的公开语法：按值形参在语言层仍是值语义，本次只是不再为它多拷
  一份、不再多做一对引用计数。语义边界（逃逸即拷贝）在 §2 列出。
- 分配器池只缓存 8–256 B 的已释放块，线程退出时全部还给 CRT；它不改变「活对象/活字节」
  记账，因此不改变内存上限与泄漏判据。
- 未改基准夹具、`cpp/tests` 断言、`examples`；仓库外无文件改动。
