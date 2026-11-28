# Text / Regex 性能优化（2026-11-21）

针对 [逐函数基线](stdlib-2026-11-21.md) 里最慢的几项：`text_len`、`text_trim`、
`text_upper/lower`、`regex_match/find/replace`。目标不变：`Thesis / peer 中位数 ≤ 1.00x`。

## 1. 前后对照

同一台机器、同一套四语言基准；优化前是 9 样本 / 2 预热，优化后是 9 样本 / 2 预热。
绝对时间单位 ns/次；倍数是本次运行内 Thesis / Rust、Go、Python 三者的中位数。

| 用例 | 优化前 | 优化后 | 绝对提速 | 优化前倍数 | 优化后倍数 |
|---|---:|---:|---:|---:|---:|
| `text_len` | 74,768.75 | 52,325.00 | 1.43× | 24.41× | **15.95×** |
| `text_trim` | 430.44 | 166.07 | 2.59× | 16.37× | **7.31×** |
| `text_upper` | 223,256.25 | 26,462.50 | 8.44× | 17.41× | **2.06×** |
| `text_lower` | 219,275.00 | 26,568.75 | 8.25× | 17.54× | **2.08×** |
| `regex_match` | 9,566.53 | 1,688.76 | 5.66× | 31.61× | **5.37×** |
| `regex_find` | 12,691.53 | 4,046.46 | 3.14× | 17.91× | **5.25×** |
| `regex_replace` | 31,053,950.00 | 15,325,425.00 | 2.03× | 3.58× | **1.70×** |

优化后全量 75 个用例中 45 个高于 peer 中位数（优化前 46 个）。Text/Regex 的改善
被同一次运行里其他模块的几百 ns 级抖动抵消了一部分；看上表的同用例前后对比更直接。
`text_chars` 仍是 4.49×，本轮**没有**改它的分配模型（见 §3）。

原始样本：[优化前](stdlib-2026-11-21.json)、[优化后](stdlib-2026-11-21-optimized.json)。

## 2. 改了什么

### 2.1 `thesis_text_len`：单趟宽度计数（`runtime/text.cpp`）

旧实现每个码点调一次 `cpWidth`，`cpWidth` 里用 lambda 做逐续字节的边界检查。
新实现把 lead byte 判宽和续字节检查摊平到 `countCodepoints` 一个循环里：

- ASCII 直接 `++count; ++i`；
- 多字节只做一次 `i + width <= n`，再检查 1–3 个续字节；
- 非法/截断序列仍按 1 个码点消费 1 字节，和 `cpWidth` 的规则逐条一致。

没有改成「数非续字节」：那对合法 UTF-8 更快，但会破坏
`thesis_text_len` 对非法字节的既有契约（`cpp/tests` 里有非法输入用例）。
在 16,384 码点、2/5 ASCII + 3/5 CJK 的夹具上，绝对时间从 74.8 µs 降到 52.3 µs。

### 2.2 `thesis_text_trim`：ASCII 字节剥边 + 直接分配（`runtime/text_ops.cpp`）

旧实现先把整串解码进 `std::vector<uint32_t>`，在 vector 上找首尾，再为码点下标
重扫一遍字节，最后 `thesis_text_from_utf8` 再拷一次。新实现：

- 两端先按字节剥 `\t\n\v\f\r` 和空格；全 ASCII 时直接 `memcpy` 到结果；
- 含非 ASCII 时退回单趟 `decodeOne`，记下第一个/最后一个非空白码点的字节区间，
  不再建 vector、不再为码点下标重扫；
- 新增 `thesis_text_alloc_uninit(length)`，让 trim/upper/lower 的 ASCII 路径直接写
  结果缓冲区，省掉中间 `std::string` 和一次整体拷贝。

`text_trim` 从 430 ns 降到 166 ns。剩下的 166 ns 里主要是每次调用都要分配一个新
`Text`：Rust/Go 的 `trim` 返回原字符串的子串视图，不分配；Thesis 的 `Text` 是拥有
所有权的扁平缓冲区，没有子串视图这个表示。

### 2.3 `text_upper` / `text_lower`：一趟映射（`runtime/text_ops.cpp`）

旧实现 `decode` 整串到 vector → 逐码点 `upperOf/lowerOf` → `encodeTo` 到
`std::string` → `thesis_text_from_utf8` 再拷一次。新实现：

- ASCII 输入：分配长度相同的 `Text`，逐字节查 ASCII 大小写，直接写结果；
- 非 ASCII 输入：`decodeOne` + `upperOf/lowerOf` + `encodeTo` 一趟完成，
  不再建 `vector<uint32_t>`；
- 输出长度由 `std::string` 自己长（非法字节映射到 U+FFFD 时可能从 1 字节变 3 字节，
  所以非 ASCII 路径没有假设输出等长）。

`text_upper` 223 µs → 26.5 µs，`text_lower` 219 µs → 26.6 µs。两者现在只比
Rust/Python 的 ASCII 快路径慢约 2×：Thesis 仍要分配并拷贝一个结果 `Text`。

### 2.4 Regex：模式缓存 + 线程内工作区复用（`runtime/regex.cpp`）

`regex_*` 的 API 只收 pattern 文本，没有「预编译模式」对象；旧实现每次调用都
解析 pattern、构造 Thompson 程序、再新建 VM。三处改动：

1. **有界模式缓存**：`thread_local` 的 16 项缓存，键是 pattern 字节 + `whole`
   （`regex_match` 会把 pattern 包成 `^…$`，和 `find/replace` 不共用程序）。
   命中时只做一次长度 + `memcmp`；非法 pattern 不缓存，仍每次报同一个
   `InvalidPattern`。语义不变，缓存只省重复编译。
2. **输入解码缓冲复用**：`thread_local` 的 `vector<uint32_t>` / `vector<int64_t>`
   按线程复用，不再每次匹配分配两个 vector。
3. **VM 工作区复用**：`VmScratch` 持有线程列表、捕获槽池、`visited` 代标记和
   `addThread` 的工作栈；`Vm` 只引用它们，每次 `search` 做 `clear/assign`。
   `Outcome` 的捕获槽改为指向 `foundCaps_` 的指针，不再为每个匹配拷贝一个 vector。

`regex_match` 9.57 µs → 1.69 µs，`regex_find` 12.69 µs → 4.05 µs，
`regex_replace` 31.05 ms → 15.33 ms。剩余差距见 §3：缓存只消除「每次重新编译」，
没有改变每次调用仍要解码输入并跑 Pike VM 这个事实。

## 3. 剩余空间

- **`text_len` 15.95×**：绝对 52.3 µs / 16,384 码点（约 3.2 ns/码点）。Rust 的
  `chars().count()` 对合法 UTF-8 能折成非续字节计数并被向量化（约 0.2 ns/码点）。
  Thesis 保留非法字节契约，当前是单趟分支循环；要再快需要 SIMD UTF-8 验证/计数，
  本轮没做。
- **`text_trim` 7.31×**：绝对 166 ns，其中很大一部分是「分配一个新 Text」。除非给
  `Text` 增加子串视图表示（会牵动所有权、释放、哈希、比较），否则很难接近 Go/Rust
  的 14–23 ns。
- **`text_upper/lower` 2.06×/2.08×**：ASCII 快路径已与 Rust/Python 同量级；剩余是
  结果 `Text` 的分配和拷贝。
- **`text_chars` 4.49×**：每个码点一个 `Text`，16,384 次小对象分配；本轮没有改，
  因为把多个 `Text` 塞进一个分配块会破坏每个对象独立释放/引用计数的前提。
- **`regex_match/find` 5.25–5.37×**：Rust/Go/Python 在计时区间外编译一次模式，
  Thesis 的缓存已消除重复编译；每次调用仍要解码输入、跑 Pike VM。绝对 1.69 µs /
  4.05 µs 对 10–20 字符输入仍偏高，下一步可以看 ASCII 输入的字节级快速路径，
  或给语言加一个显式的「编译后模式」类型。
- **`regex_replace` 1.70×**：90 KB 文本的替换已接近 peer；剩余是输出拼接和
  `$n` 展开的成本。

## 4. 验证

- `thesis.exe test ../examples`：**1878 个例子通过、0 失败**。
- `collections_runtime_tests.exe`：rc=0（含 `text_runtime.cpp` 的 trim/大小写/
  chars/非法 UTF-8 用例）。
- `regex_tests.exe`：rc=0（含 `(a*)*b` 在 100,000 字符上的 ReDoS 回归，0.026 s）。
- 逐函数全量：75/75 用例四语言校验和一致；优化后 45/75 高于 peer 中位数。
- 构建：MSVC Release，LLVM 23.1.5；`thesis.exe` 为当前工作区源码的 AOT 编译器。

## 5. 复现

```sh
python tools/bench/stdlib/run_all.py --samples 9 --warmup 2 \
    --output specs/perf/stdlib-<date>-optimized.json
```

只测 Text / Regex：

```sh
python tools/bench/stdlib/run.py text  --samples 11 --warmup 3
python tools/bench/stdlib/run.py regex --samples 11 --warmup 3
```

模块契约见 [tools/bench/stdlib/README.md](../../tools/bench/stdlib/README.md)。
