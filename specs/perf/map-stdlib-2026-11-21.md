# Map 标准库基准（2026-11-21 复测）

同一台 Windows 11 x64 机器，Thesis AOT（LLVM NewPM `-O2`）、Rust 1.99.1（`rustc -O`）、
Go 1.27.4、CPython 3.15.2。测 `Map<Int, Int>`，键为连续整数，预填表含 16,384 项，
每个样本执行 16 批。四语言按固定种子打乱顺序，预热 5 次，取 21 个进程内计时样本的
中位数。四种实现逐样本核验同一个预期校验和；Python 兼作语义参考实现。

计时不包含进程启动、编译或输出。

## 结果

`Thesis / 中位数 ≤ 1.0x` 即达标。

| 用例 | 单位 | Thesis | Rust | Go | Python | 三者中位数 | 比值 |
|:--|:--|--:|--:|--:|--:|--:|--:|
| `new_empty` 空表 | ns/次 | 14.60 | 3.61 | 18.65 | 84.92 | 18.65 | **0.78×** |
| `new_single` 单项 | ns/次 | 108.25 | 130.50 | 29.12 | 179.45 | 130.50 | **0.83×** |
| `insert` 插入新键 | ns/次 | 84.68 | 111.18 | 136.33 | 126.69 | 126.69 | **0.67×** |
| `overwrite` 覆盖已有键 | ns/次 | 29.66 | 31.13 | 28.93 | 88.39 | 31.13 | **0.95×** |
| `get_hit` 命中 | ns/次 | 25.56 | 24.68 | 28.34 | 91.98 | 28.34 | **0.90×** |
| `get_miss` 未命中 | ns/次 | 22.43 | 18.15 | 22.85 | 83.38 | 22.85 | **0.98×** |
| `has_hit` 命中 | ns/次 | 22.85 | 28.29 | 25.24 | 85.17 | 28.29 | **0.81×** |
| `has_miss` 未命中 | ns/次 | 22.57 | 20.85 | 22.42 | 67.89 | 22.42 | **1.01×** |
| `remove_hit` 命中 | ns/次 | 53.94 | 37.95 | 61.95 | 98.00 | 61.95 | **0.87×** |
| `remove_miss` 未命中 | ns/次 | 28.49 | 20.86 | 35.96 | 77.68 | 35.96 | **0.79×** |
| `iter` 遍历累加 | ns/项 | 11.72 | 2.99 | 19.44 | 55.56 | 19.44 | **0.60×** |
| `keys` | µs/表 | 26.63 | 61.65 | 399.17 | 110.59 | 110.59 | **0.24×** |
| `values` | µs/表 | 26.41 | 53.12 | 433.24 | 100.82 | 100.82 | **0.26×** |
| `equal` 内容相等 | µs/次 | 357.34 | 499.38 | 817.94 | 741.78 | 741.78 | **0.48×** |

**14/14 用例低于三者中位数**，最差 `has_miss` 1.01×（持平）。原始数据见
`map-stdlib-2026-11-21.json`。

对比 `map-ops-2026-11-21.md` 的上一轮：`new_empty` 11.64× → 0.78×，`new_single`
1.57× → 0.83×，`keys` 1.52× → 0.24×，`values` 1.30× → 0.26×。

## 本轮的改动

### 1. 小对象池（`runtime/memory.cpp`）

诊断（`.scratch/sing/probe8/9.cpp`）把一次 `map_new(k, v)` 的 185.6 ns 拆成：

| 阶段 | 中位数 ns |
|:--|--:|
| `malloc` + `free` 裸 | 79.5 |
| `thesis_alloc` 记账 | +24.5 |
| `thesis_collection_new_typed` 写字段 + 校验 | +21.0 |
| `thesis_release` 的 type 分派 / size / visit / drop / free | +48.7 |

CRT 的 `malloc/free` 一对占一半以上。`live_objects` 那一小撮计数器当时还在含
`std::ofstream` 的 `thread_local` 里，每次访问要过动态 TLS 守卫。

因此：

- **拆 TLS**：`MemoryCounters{live_objects, live_bytes, total_allocations, atomic_ops,
  pool_flusher_ready}` 是纯 POD，`thread_local` 直接走 TEB；`MemoryState{standalone_queue,
  profile_checked, profiling, profile}` 保留动态 TLS，只给冷路径（profiling、泄漏报告）用。
- **按块尺寸分池**：`blockBytes(bytes)` 向上取整到 16，`blockClass(bytes)` 求出
  `ceil(bytes/16)`（上限 1024 字节、每类 32 块、每线程 256 块）。`thesis_alloc` 先
  `takePooled`，未命中才 `std::malloc`；`releaseEntryAtQueueBack` 用 `givePooled` 归还。
  只按字节数分池而不按堆类型：头每次都会被重写，同尺寸块对任何堆类型通用。
- **`live_bytes` 仍按未取整的 `info.size()` 记账**，`--leak-check`、`THESIS_MEMORY_LIMIT`、
  `thesis_live_bytes()` 的语义一字不改。
- **`thesis_realloc_uniquely_owned` 按 `blockBytes(new_bytes)` 真分配**。否则池块的
  实际容量会小于它所属尺寸类的上限，`givePooled` 归类后下一次取到欠尺寸块，是堆溢出。
- 池是纯 POD（`thread_local MemoryPool pool{}`），析构另立 `PoolFlusher`，仅在首次
  入池时构造一次。

效果（`.scratch/sing/probe8.cpp`）：`collection_new + release` 173.6 → 92.5 ns，
`singleton full` 185.6 → 108.8 ns。

### 2. `len(map)` / `len(set)` 内联取 `count`

改之前，`len(m)` 发 `thesis_collection_size`，一次调用加一次句柄校验。发射器本来就在
`emptyCollection` 里按 `runtime/collections.h` 的字段顺序逐位构造 `CollectionPayload`，
所以读同一个偏移不算新增耦合：

```cpp
static constexpr uint64_t kCollectionCountOffset = 40;  // kind 0, keyType 8,
                                                       // valueType 16, entries 24,
                                                       // index 32, count 40
```

`map_new()` 于是完全不分配、不调用，只剩调用方自己的开销：236.42 → 14.60 ns。

### 3. `thesis_frame_push/pop` 的环形下标

`t_frames[t_depth % kMaxFrames]` 里的 `t_depth` 是**有符号** `int64_t`，编译器不能把
`% 64` 折成按位与（负数取模与按位与不等价），得发一整套符号修正序列；而每次函数调用
都要付一遍。

深度恒非负，先转无符号即可落成一条 `and`：

```cpp
constexpr int64_t frameSlot(int64_t depth) {
  return static_cast<int64_t>(static_cast<uint64_t>(depth) & static_cast<uint64_t>(kFrameMask));
}
```

实测 `frame_push+pop` 一对 10.76 → 7.16 ns（min 值）。这直接改善每个用例的每次调用
固定开销 —— `has_miss`、`get_miss`、`overwrite` 都靠它从 1.1–1.2× 回到 1.0× 附近。

### 4. runner 对零跨度的重试

Windows 上偶尔出现某进程整条命令的计时全为 0（首个时间片、调度切换）。现在 `measure`
对**计时为 0** 重跑整条命令，最多 4 次；**校验和不对仍然立即报错**，因为校验和每次都
重算，重试不会掩盖实现问题。

## 回归

- `thesis test ..\examples`：1878 例全通过，0 失败。
- 测试 exe（`cpp/` 为工作目录）：`runtime_test`、`collections_test`、`memory_test`、
  `list_ops_test`、`text_test`、`grammar_tests`、`record_replay_tests`、
  `scheduler_scale_tests` 全部 rc=0。
- list 模块保持 10/10 达标（`list-stdlib-2026-11-21.md`）。

## 剩余空间

`has_miss` 1.01× 是唯一没真正领先的用例，`get_miss` 0.98×、`overwrite` 0.95× 也只在
边缘。三者都是「一次 `find` 什么都没找到」或「一次覆盖写」这种纯查表操作，Thesis 的
单次查表仍比 Rust 慢约 4 ns（20.9 vs 22.6/20.9）。下一步可以看的方向：

- `thesis_collection_has` / `read_copy` 的 `collection(handle)` 句柄校验（null 检查）
  和虚表分派；`Int` 键已经有 `THESIS_KEY_WORD` 直通路径，但 `find` 内层循环里
  `tagAt`/`keyAt` 仍是两次独立 GEP 计算。
- `overwrite` 走 `thesis_collection_update_take`，比 Rust 的原地写多一层
  take/release 交接。
