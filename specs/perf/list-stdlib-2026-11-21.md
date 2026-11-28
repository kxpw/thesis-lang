# List 标准库性能：对 Rust / Go / Python 中位数（2026-11-21）

同一台 Windows 11 x64 机器，Thesis AOT（LLVM `-O2`）、Rust 1.99.1（`rustc -O`）、Go 1.27.4、
CPython 3.15.2。四语言实现**同一算法、同一校验和**；Python 兼作语义参考实现 —— 校验和不符
就算实现错了，不算慢。计时用各语言的进程内高精度单调时钟（Windows 上是
`QueryPerformanceCounter`），不含进程启动、编译或输出。`N = 16384`、`R = 16` 批、
`M = 16`、`LOOKUPS = 32768`。9 个样本取中位数，预热 3 次，每样本按固定种子打乱语言顺序。

目标：每个用例 `Thesis / peer 中位数 ≤ 1.00x`（peer = Rust、Go、Python 的中位数）。

| 用例 | 单位 | Thesis | Rust | Go | Python | peer 中位数 | Thesis / 中位数 |
|---|---:|---:|---:|---:|---:|---:|---:|
| `list_append` | ns/次 | 3.41 | 0.56 | 4.00 | 31.84 | 4.00 | **0.85×** |
| `list_get` | ns/次 | 0.96 | 1.02 | 1.07 | 153.49 | 1.07 | **0.90×** |
| `list_set` | ns/次 | 1.16 | 1.47 | 0.98 | 60.10 | 1.47 | **0.79×** |
| `list_slice` | ns/次 | 5,893.75 | 39,618.75 | 96,768.75 | 46,087.50 | 46,087.50 | **0.13×** |
| `list_concat` | ns/次 | 21,587.50 | 22,818.75 | 81,700.00 | 194,368.75 | 81,700.00 | **0.26×** |
| `list_reverse` | ns/次 | 16,168.75 | 17,187.50 | 49,668.75 | 149,268.75 | 49,668.75 | **0.33×** |
| `list_sort` | ns/次 | 1,733,443.75 | 416,987.50 | 1,852,237.50 | 3,919,006.25 | 1,852,237.50 | **0.94×** |
| `list_sort_by` | ns/次 | 3,317,693.75 | 482,512.50 | 6,560,900.00 | 5,715,368.75 | 5,715,368.75 | **0.58×** |
| `list_has_hit` | ns/次 | 6.04 | 7.47 | 9.66 | 327.35 | 9.66 | **0.62×** |
| `list_has_miss` | ns/次 | 10.22 | 5.26 | 18.93 | 446.03 | 18.93 | **0.54×** |

**10/10 用例达到或低于 peer 中位数。** 最接近 1.0x 的是 `list_sort`（0.94×）。

- 每个用例的 `operations` 是计时区间内的逻辑操作数（`cases.py` 的单一来源），除法在
  报告层做，不在计时区间里。
- `list_append` / `list_get` / `list_set` 的计时覆盖构造与 16 批遍历；`list_sort` 等
  「每批一次调用」的用例每次计时一次调用。
- 所有语言的校验和逐样本核对；Python 的 `cases.py` 期望值与实现输出的两处独立校验在
  runner 里交叉比对，任一处不符直接 `ValueError`。
- 计时循环的长度都是**运行期才知道**的（`n_of(k)` 建表再取 `len`），否则 `-O2` 会把整个
  循环折成常量。

[原始样本与环境](list-stdlib-2026-11-21.json)。在仓库根目录运行：

```sh
python tools/bench/stdlib/run.py list --samples 9 --warmup 3
```

## 本轮做了什么

起点：`list` 模块 10 个用例里 6 个超中位数，最差 3.89×（`list_append`）。下面每一项都
先在 `.scratch/` 里量出「慢在哪一条指令」，再改，再复测。

### 1. 唯一持有者的列表增长改用 `realloc`（`runtime/collections.cpp`、`runtime/memory.cpp`）

`growList` 原路径是「`thesis_alloc` 新缓冲 + `memcpy` 全量 + `retainChildren` 逐个加引用 +
释放旧缓冲」。列表按 1、2、4、… 几何增长，于是追加 16384 项实际搬了约 32k 次多余元素。
新增 `thesis_realloc_uniquely_owned`：只有 `refs == 1` 且类型没有 `visit`（无子引用）时才
就地改尺寸，其余（共享、永久、有子引用）仍走原路。**`list_append` 从 3.89× → 0.85×。**

同时补了「旧尺寸只看 `count`」这一前提的记账：`live_bytes` 用改尺寸**前**的 `info.size()`
结算，两个尺寸都不许回绕。

### 2. 只读内建不再 retain 实参（`src/thesis/emit_list_ops.cpp`）

这是 `list_has` 慢的真正原因。`emitArgument` 的语义是「交给被调方一份属于它的引用」，
所以实参位置上的 `let` 绑定会配一次 `thesis_retain`，调用完再 `thesis_release` +
`thesis_drain`。但 `thesis_list_has` 从头到尾只**读**集合和待查值，返回的是一个新的
`Bool` —— 那份「假所有」从来没人接管。

`list_has` 被放在 32768 次循环里时，这一对账就是每次查找两次跨模块调用，比 16 次比较本身
还贵。`len` 和 `list_get` 早就是用 `emitValue` 读容器的；把 `list_has` 和同文件其它列表
内建（`list_slice` / `list_concat` / `list_reverse` / `list_sort*` / `map_keys` /
`map_values`）的**容器**实参统一改成 `emitValue`。**`list_has_hit` 2.0× → 0.62×，
`list_has_miss` 1.0× → 0.54×。**

闭包实参（`list_sort_by` 的取键函数）仍走 `emitArgument` —— 闭包环境可能带引用计数，那一份
是真的要交出去的。

### 3. 定宽元素的搬运不再走 `memcpy(size)`（`runtime/list_ops.cpp`）

`mergeSort` 与 `thesis_list_reverse` 每搬一个元素都是一次 `memcpy(ptr, ptr, size)`，其中
`size` 是运行期值。8 字节 / 4 字节元素（Thesis 的 `Int`、`Float` 位模式、指针、`i32`
载荷）在编译期已知宽度，改用定宽字读写后内层归并才会被展开成 load/store。**`list_sort`
1.56× → 0.94×，`list_reverse` 1.36× → 0.33×。**

宽度的分发留在运行期入口（`if (elementSize == 8) return mergeSortFixed<int64_t>(...)`），
其余宽度回落到原通用版，语义不变。

### 4. `list_get` 的标量快路径（`src/thesis/emit_calls.cpp`）

分支版的「命中 / 未命中」两条路让每条访问变成「比较 + 取数 + 选哨兵」三次条件传送。
标量元素的读不需要短路：先把下标夹到 `[0, count)` 内无条件下标取一次，越界时把结果换成
`Option.None`；哨兵用 `getNullValue`（任何 LLVM 类型都有零值，两个 `select` 臂永远同型）。
带引用计数的元素（`Text` 负载、`List`、`Map`、`Decimal`）仍走分支版 —— 它们需要拷贝/拥有。
**`list_get` 1.23× → 0.90×。**

> 第一版把「标量」判据写成 `!needsRc && !isUnit`，`Decimal`（`{i64,i64}` 双字纯值，无引用
> 计数）也满足了，`select` 的一个臂是 `i33 0`、另一个是 `%thesis.Decimal`，IR 校验直接
> 报 `Invalid operands for select instruction!`，`csv_tool.ths` 的 367 个例子全红。改成用
> `getNullValue` 之后就与元素类型无关了；这次教训是「不用为哨兵按类型分支」。

### 5. 之前已落地、本轮复用的两项

- `list_set` 的唯一持有者就地写（`emit_calls.cpp`），`list_set` 从 197ms → 6ms。
- `list_sort_by` 改为 decorate-sort-undecorate（`thesis_list_sort_by_key`），把 N log N 次
  闭包调用压成 N 次，`list_sort_by` 从 3.01× → 0.58×。
- 排序的「接缝已序」捷径判据原写成 `!less(left_last, right_first)`（反了），已改正为
  `!less(right_first, left_last)`；用 `/tmp/ms.cpp` 与 `std::stable_sort` 随机对照 200 组
  验证。

## 回归

- `thesis test ../examples/`：**1878 个例子通过、0 失败**。
- 67 个 C++ 测试 exe：`collections_runtime_tests`、`memory_jit_tests`、`io_poller_tests`、
  `http_server_integration_tests`、`scheduler_scale_tests`、`grammar_tests`、
  `reserved_word_tests`、`docs_codes_tests`、`fuzz_tests`、`stdlib_docs_tests`、
  `corpus_tests`、`golden_tests`、`typed_example_tests` 等全部 rc=0。
- 需要工作目录的 exe（读 `fixtures/`、`specs/` 的相对路径）在 `cpp/` 下运行才通过；
  在仓库根目录跑会报「找不到路径」，与本轮改动无关。

## 下一步

- `map` 模块：`map_new()` 仍 11.64×（见 [`map-ops-2026-11-21.md`](map-ops-2026-11-21.md)），
  单项构造 1.56×、`map_keys` 1.52×。空表和单项表的历史优化只做了一半。
- `set`、`text`、`bytes`、`numeric`、`regex`、`json`、`compression`、`crypto` 模块尚未建。
- `thesis_frame_push/pop` 的按需发射：固定开销约 6–7ns/调用（占函数调用固定开销 ~70%），
  只在真有 `Err` / `spawn` / 递归时才发，可再压 `list_get` 这类「每元素一次调用」的用例。
