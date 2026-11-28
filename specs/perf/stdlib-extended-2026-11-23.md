# 语言特性基准：闭包、Option/Result、记录与递归类型、结构相等（2026-11-23）

> 本页补上逐函数对照没有覆盖的四类语言特性，同样用 Thesis / Rust / Go / Python
> 四份同算法实现并排计时。模块源码在
> [`tools/bench/stdlib/{closure,option_result,records,equality}`](../../tools/bench/stdlib/)，
> 判据与逐函数报告一致：`Thesis / peer 中位数 ≤ 1.00×`，peer 中位数取 Rust、Go、
> Python 三者每操作耗时的中位数。

## 1. 方法

- 每个模块沿用 `tools/bench/stdlib` 的契约：`cases.py` 是唯一事实来源，同时定义夹具、
  算法、操作数与期望校验和；`.ths`、`.rs`、`.go`、`.py` 实现同一算法，任何一门语言
  校验和不一致，运行器在计时前直接失败。
- 计时在进程内：Thesis 走 `bench_tick` / `bench_finish`（Windows
  `QueryPerformanceCounter`），Rust `Instant`，Go 同一 `QueryPerformanceCounter`，
  Python `perf_counter_ns`；不含进程启动、编译与输出。夹具构造在计时区间外。
- 并发模块（`spawn`/`join` 与并行分片求和）因四种并发模型不同，单列在 §7，不与
  前四类混排。
- 每模块 2 次预热 + 11 次采样，按固定种子打乱语言顺序，取中位数；整套跑 3 遍并用
  [`merge_runs.py`](../../tools/bench/stdlib/merge_runs.py) 合并成每个用例 33 个样本
  （[合并数据](stdlib-extended-2026-11-23.json)）。
- 编译型语言的编译器可能把字面量循环折成闭式，四个模块都加了运行期不透明屏障
  （Thesis `bench_read(ffi, 63) + 1`、Rust `black_box`、Go `//go:noinline` 辅助函数、
  Python 普通变量），使计时区间内确实执行了被测量的构造/调用。

## 2. 环境

- 提交 `e70c2b1`，工作区含预先存在的未提交改动；`thesis.exe` SHA-256 前 16 位
  `79325b1d6f6360c5`。
- Windows 11 `10.0.26300`，Intel Core i7-10875H（16 逻辑核）；rustc 1.99.1、
  Go 1.27.4、CPython 3.15.2。
- 采样时间 2026-11-23 19:35–19:44。

## 3. 全表（33 样本合并）

单位 ns/操作。`Thesis / median` 用未舍入值计算。

| 模块 | 用例 | Thesis | Rust | Go | Python | peer 中位数 | Thesis / 中位数 |
|:--|:--|--:|--:|--:|--:|--:|--:|
| closure | closure_call | 8.84 | 1.22 | 0.97 | 152.18 | 1.22 | 7.26× |
| closure | closure_capture | 16.57 | 1.08 | 0.99 | 139.52 | 1.08 | 15.38× |
| closure | closure_higher_order | 26.05 | 1.49 | 1.00 | 268.97 | 1.49 | 17.48× |
| closure | closure_dyn | 90.14 | 6.15 | 21.64 | 279.52 | 21.64 | 4.16× |
| option_result | option_match | 8.68 | 1.65 | 1.74 | 182.36 | 1.74 | 4.97× |
| option_result | result_match | 10.71 | 1.64 | 1.75 | 227.64 | 1.75 | 6.12× |
| option_result | result_chain | 34.11 | 2.85 | 3.63 | 545.71 | 3.63 | 9.38× |
| records | record_field | 0.96 | 0.96 | 0.97 | 366.53 | 0.97 | 1.00× |
| records | record_nested | 0.49 | 0.49 | 0.51 | 452.50 | 0.51 | 0.95× |
| records | record_tree_build | 142.56 | 78.42 | 38.49 | 169.22 | 78.42 | 1.82× |
| records | record_tree_walk | 52.79 | 3.78 | 5.43 | 124.44 | 5.43 | 9.72× |
| equality | equal_list_hit | 349.05 | 267.03 | 403.05 | 2,853.55 | 403.05 | 0.87× |
| equality | equal_list_miss | 357.13 | 275.42 | 358.86 | 2,826.88 | 358.86 | 1.00× |
| equality | equal_result | 21.57 | 16.47 | 29.23 | 602.92 | 29.23 | 0.74× |

**14 项里 9 项高于 peer 中位数。** 三轮单独比值基本稳定：`closure_dyn`、
`option_result` 三项、`equal_result` 的三轮极差都在 5% 以内；`closure_capture`
三轮为 13.8×–15.3×，是波动最大的一项（捕获闭包的 peer 值在 1.0–1.1 ns 附近，
分母很小）；`equal_list_miss` 在 0.99–1.02× 之间跨线，按判据算边界、不作结论；
`record_tree_build` 三轮为 1.75×/1.77×/2.31×，波动主要来自 Go 与 Rust 的分配路径。

## 4. 分项读法

### 闭包与高阶函数：两种口径要分开

- **惯用写法（`closure_call` / `closure_capture` / `closure_higher_order`）**：
  Rust 和 Go 把静态已知的闭包内联成算术，约 1 ns/op；Thesis 的闭包是运行期值
  （环境 + 间接调用），8.8–26.1 ns。这不是同一件事的公平比较：前者衡量的是
  “编译器零成本抽象”，后者是“闭包值的真实调用成本”。捕获一个 Int 使 Thesis
  从 8.8 升到 16.6 ns，说明捕获环境与间接调用是主要成本。
- **强制间接调用（`closure_dyn`）**：运行期从 4 个闭包组成的表里按 `i % 4` 选择再
  调用，四门语言都走真间接调用。Thesis 90.1 ns，peer 中位数 21.6 ns（Go 21.6、
  Rust 6.2、Python 279.5）。该用例还包含每次的表索引与 `Option` 解包，所以是
  “选择 + 间接调用”的合成成本，不能与前两项的裸调用直接横比。
- 结论：Thesis 的闭包调用比“零成本”的 Rust/Go 慢一个数量级；在真间接调用口径下
  Thesis 90.1 ns、peer 中位数 21.6 ns。但该用例每次还包含表索引与 `Option` 解包，
  未做消融，不能把 4.2× 全部归给闭包调用本身。

### Option / Result：没有原生类型的两个 peer 只能算近似对照

- Thesis 的 `Option`/`Result` 是语言类型；Rust 有原生 `Option<i64>`（无标签）与
  `Result`；**Go 没有**，用 `struct{value, present}` / `struct{value, code}` 显式
  建模；**Python 没有**，用 `None` 或 `(present, payload)` 元组。
- 因此 `option_match` 5.0×、`result_match` 6.1× 的差距里，有相当一部分是“Thesis 有
  真实标签类型、Go/Python 用更轻的替代表示”。`result_chain` 9.4× 反映的是两层
  `match` 的错误传播结构；Thesis 34.1 ns，Rust 2.9、Go 3.6 ns，Python 545.7 ns。
- 跨语言只看“同语义下这段代码多快”。若关心“Option 是否零开销”，Rust 的 niche
  优化在本题材里无对照物，结论只能限定在 Thesis 与自身表示之间。

### 记录与递归类型：字段读被标量化，树的代价是真的

- `record_field` 0.96 ns、`record_nested` 0.49 ns，三门编译型语言都接近 0.5–1 ns：
  记录构造与字段读被 LLVM 标量化，测量到的是循环本身。Thesis 1.00× / 0.95×，
  与 Rust、Go 同档。
- `record_tree_build` 1.82×：Thesis 每个 `Branch` 要分配盒子并维护引用计数，
  142.6 ns/节点，Rust 78.4、Go 38.5（Go 用 `*node` + GC）。
- `record_tree_walk` 9.72×：Thesis 52.8 ns/节点，Rust 3.8、Go 5.4。IR 里每个
  `Node`（40 字节）按值 load/store 并 retain/release，每次调用还带
  `thesis_frame_push` / `thesis_stack_check` / `thesis_drain` 插桩；Rust 用
  `&Node` 借用遍历，没有这些成本。这是本轮最值得优化的差距，已在
  [2026-11-23 递归类型与分配器优化](records-optimization-2026-11-23.md)中处理：
  walk 降到 36.2 ns/节点、build 降到 94.0 ns/节点（同机交错 A/B 为 0.42–0.62× 与
  0.51–0.71×）。

### 结构相等：Thesis 已达标

- `equal_list_hit` 0.87×、`equal_list_miss` 1.00×、`equal_result` 0.74×。
  512 元素列表比较约 349 ns（Rust 267、Go 403、Python 2,854）。
  Thesis 的结构 `==`（标签 + 载荷 + 逐字段）与手写实现同档，不需要改。

## 5. 公平性与边界

- **同算法、同校验和**：前四个模块的 14 项全部通过四语言校验和检查；`records` 的
  `record_tree_build` 与 `record_tree_walk` 用同一棵树、同一后序求和，校验和相同
  （2,147,352,576）。
- **表示差异是结论的一部分**：Go/Python 没有 Option/Result，Rust 的 `Option<i64>`
  无标签，Thesis 的记录/递归类型自动装盒。跨语言数字只在“同一段语义代码”这个
  口径下成立。
- **优化屏障**：没有屏障时，`record_field`/`record_nested` 被折成闭式（约 0 ns/op），
  等于什么都没测；屏障只挡住整段常量折叠，不改变循环顺序与校验和。
- **Python 的绝对值不可比**：解释器每步都有对象模型开销，`option_match` 182 ns、
  `equality` 2,853 ns 都是解释器成本；peer 中位数取三家里位数，避免被 Python 的
  慢值主导。
- **未覆盖**：文件、网络、HTTP、压缩、加密的成本由 OS 或外部库主导，不进本表；
  泛型是编译期实例化，没有稳定的运行期计时口径；`Channel` 收发未测（`concurrency`
  模块只覆盖 `spawn`/`join` 与并行分片求和），见 §7。

## 6. 复现

```sh
# 三轮采样（每轮约 4 分钟）
python tools/bench/stdlib/run_all.py \
    --modules closure,option_result,records,equality \
    --samples 11 --warmup 2 \
    --output specs/perf/stdlib-extended-2026-11-23-run1.json   # run2 / run3 同理

# 合并成每用例 33 个样本
python tools/bench/stdlib/merge_runs.py \
    specs/perf/stdlib-extended-2026-11-23-run1.json \
    specs/perf/stdlib-extended-2026-11-23-run2.json \
    specs/perf/stdlib-extended-2026-11-23-run3.json \
    --output specs/perf/stdlib-extended-2026-11-23.json

# 并发模块（单列，见 §7）
python tools/bench/stdlib/run_all.py --modules concurrency \
    --samples 11 --warmup 2 \
    --output specs/perf/stdlib-concurrency-2026-11-23-run1.json
python tools/bench/stdlib/merge_runs.py \
    specs/perf/stdlib-concurrency-2026-11-23-run{1,2,3}.json \
    --output specs/perf/stdlib-concurrency-2026-11-23.json
```

## 7. 并发：spawn/join 与并行分片求和（单独口径）

并发模块 [concurrency](../../tools/bench/stdlib/concurrency/) 的 2 个用例也跑了三轮 11 样本合并
（33 样本），但它的数字**只能在本节内横比**：四门语言的并发模型不同，Python 受 GIL
限制，Rust 的 `std::thread` 要求 `'static`，Go 是 goroutine，Thesis 是固定 worker 池
（Windows fiber + 工作窃取，主线程投递到全局队列）。

| 用例 | Thesis | Rust | Go | Python | peer 中位数 | Thesis / 中位数 |
|:--|--:|--:|--:|--:|--:|--:|
| spawn_join（ns/任务） | 32,856.64 | 158,580.86 | 3,482.81 | 400,086.33 | 158,580.86 | 0.21× |
| parallel_sum（ns/元素） | 1.93 | 1.50 | 0.75 | 19.95 | 1.50 | 1.29× |

- `spawn_join` 每轮 8 个任务、32 轮，operations = 256 次 spawn+join；三轮比值
  0.19×/0.20×/0.23×。Thesis 约 32.9 µs/任务，远快于 Rust（每任务一个 OS 线程，
  158.6 µs）与 Python（400.1 µs），但慢于 Go 的 goroutine（3.5 µs）。peer 中位数
  被 Rust/Python 抬高，所以 0.21× 不代表“接近 Go”。
- `parallel_sum` 把 1,000,000 个整数切成 8 段并行求和，每元素 1.93 ns，peer 中位数
  1.50 ns（Rust 1.50、Go 0.75、Python 19.95）。Go 的 0.75 ns 反映 goroutine 真并行
  加低调度成本；Thesis 1.29× 属于同一档。
- **公平性**：Rust 为满足 `'static` 在计时外泄漏了一份输入 Vec（只发生一次，O(1)）；
  Python 的线程受 GIL 限制不会真并行，19.95 ns/元素是解释器 + GIL 的成本，不能当作
  “Python 并发慢”的语言结论；Thesis 的 `spawn` 只能写在函数体最外层 `let` 初值，
  所以每轮 8 个 spawn 在辅助函数里固定展开，语义与其它三门的循环 spawn 相同。
- **校验和**：四语言独立确认 `spawn_join` = 32,896、`parallel_sum` =
  3,999,996,000,000，三轮一致；求和顺序由分片索引固定，与线程交错无关。
