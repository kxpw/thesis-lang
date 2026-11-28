# Numeric 性能优化（2026-11-21）

针对 [逐函数基线](stdlib-2026-11-21.md) 的 Numeric 模块：Decimal 乘除、BigInt
全套算术、FloatArray 读写/字节视图、Float 文本解析。目标不变：
`Thesis / peer 中位数 ≤ 1.00x`。

## 1. 前后对照

同机、同四语言夹具，9 样本 / 2 预热；绝对时间 ns/次，倍数是本次运行内
Thesis / Rust、Go、Python 三者中位数。

| 用例 | 优化前 | 优化后 | 绝对提速 | 优化前倍数 | 优化后倍数 |
|---|---:|---:|---:|---:|---:|
| `decimal_mul` | 701.76 | 41.69 | 16.8× | 20.97× | **1.23×** |
| `decimal_div` | 627.85 | 39.52 | 15.9× | 16.19× | **1.01×** |
| `bigint_compare` | 303.32 | 88.28 | 3.4× | 35.61× | **10.41×** |
| `bigint_add` | 714.18 | 296.38 | 2.4× | 6.17× | **2.53×** |
| `bigint_mul` | 726.87 | 301.95 | 2.4× | 5.68× | **2.42×** |
| `bigint_div` | 1,478.61 | 494.64 | 3.0× | 7.65× | **2.56×** |
| `bigint_rem` | 1,480.88 | 506.26 | 2.9× | 7.29× | **2.48×** |
| `bigint_negate` | 491.75 | 214.65 | 2.3× | 6.25× | **2.69×** |
| `bigint_from_int` | 376.25 | 181.36 | 2.1× | 7.99× | **3.78×** |
| `floatarray_get` | 25.58 | 8.52 | 3.0× | 13.37× | **4.45×** |
| `floatarray_set` | 11.77 | 3.82 | 3.1× | 8.14× | **2.64×** |
| `floatarray_bytes_view` | 1,931.25 | 156.25 | 12.4× | 11.88× | **0.96×** |
| `text_to_float` | 211.23 | 55.91 | 3.8× | 4.66× | **1.21×** |
| `decimal_compare` | 11.55 | 9.47 | 1.2× | 4.63× | **3.81×** |

原始样本：[优化前](stdlib-2026-11-21.json)、[优化后](stdlib-2026-11-21-optimized.json)、
[Numeric 专项优化后](numeric-optimized-2026-11-21.json)。

## 2. 改了什么

### 2.1 Decimal 乘除：128/64 硬件除法（`runtime/numeric_ops.h`）

旧 `divU128ByU64` 是 128 次逐位恢复余数长除法；`decimalMul` / `decimalDiv`
每一步都走它。新实现先判 `hi < divisor`（商能装进 64 位的充要条件），然后：

- MSVC x64：`_udiv128(hi, lo, divisor, &remainder)`；
- GCC/Clang：`unsigned __int128` 的 `/` 与 `%`；
- 其它编译环境保留原逐位实现。

`hi >= divisor` 直接返回 false（商 ≥ 2^64，必然超过 Decimal 上界），和旧实现
「商高 64 位非零就失败」等价。`decimal_mul` 701.76 → 41.69 ns，
`decimal_div` 627.85 → 39.52 ns，两者都进入 1.0–1.2×。

### 2.2 Decimal 比较/相等：发射器内联（`src/thesis/emit_expr.cpp`、`emit_equality.cpp`）

Decimal 是 `{lo, hi}` 的二补码 128 位纯值。比较不再落两个 alloca、调
`thesis_decimal_compare`，而是直接：

- `hi` 有符号比较；相等时 `lo` 无符号比较（128 位二补码序）；
- `==` 是 `lo == lo && hi == hi`。

`decimal_compare` 11.55 → 9.47 ns；剩余主要是基准循环里的 `list_get` /
`Option<Decimal>` 解包，不是比较本身。

### 2.3 BigInt：紧凑载荷直接运算（`runtime/numeric.cpp`）

旧路径每个操作都把两个载荷 `readBigInt` 成 `std::vector`，算完再
`writeBigInt` 拷回载荷；25 位数字只有 3 个 limb，vector 的分配/复制占主导。
新增：

- `writeBigIntRaw`：规范化后**精确大小**分配一次，直接拷 limb；
- `compareBigIntPayload` / `bigintAddPayload` / `bigintMulPayload` /
  `bigintNegatePayload`：在载荷上直接算；
- `LimbBuffer`：≤64 个 limb 用栈数组，超过才退到 vector；
- `thesis_bigint_from_int` / `to_int`：直接在 2-limb 栈缓冲上构造/读取；
- 小操作数除法：被除数 ≤4 limbs（≤128 位）、除数 ≤2 limbs（≤64 位）时，
  拼成 128/64 走同一套硬件除法，跳过 Knuth D 的三个 vector 复制；
- `thesis_bigint_compare` / `equal` 不再套 `boundary`（纯比较、不分配）。

BigInt 四则从 5.7–7.7× 降到 2.4–2.6×；`bigint_compare` 从 35.6× 降到 10.4×。

### 2.4 FloatArray：内联读写 + 零拷贝 Bytes 视图

- **`floatarray_get`**：布局已知（`[i64 count][i64 capacity][double items]`），
  发射器直接发「`count` 加载 + 下标夹紧 + 无条件加载 + select 成 None」，
  不再走运行期的 boundary/校验/out 参数。`floatarray_new(0)` 现在保留一格
  （`capacity=1`，`count` 仍为 0），保证空数组的夹紧读落在分配内。
  25.58 → 8.52 ns。
- **`floatarray_set`**：发射器内联「`refs == 1` 且在界内」的快路径，直接 store；
  共享/越界才调 `thesis_floatarray_set_take`。运行期热路径也去掉了 boundary。
  11.77 → 3.82 ns。
- **`floatarray_bytes_view`**：新增内置堆类型 `THESIS_HEAP_BYTESVIEW`
  （`[i64 length][const char *data][void *owner]`）和 `thesis_bytes_view`。
  视图 O(1) 创建，retain 数组作为 owner；视图活着时 `floatarray_set` 看到
  refs > 1 会写时复制，所以视图内容不会被原地改写。`1,931.25 → 156.25 ns`，
  从 11.88× 降到 0.96×。这是本轮最大的单项收益。

### 2.5 Float 文本解析：短十进制快路径（`runtime/float_format.h`）

`text_to_float` 的旧路径每次都进 `std::from_chars`。新实现先尝试：
可选正负号、纯十进制（无指数）、尾数 ≤ 2^53、小数位 ≤15 位；此时尾数和
`10^k` 都是 binary64 精确整数，IEEE 除法给的就是正确舍入结果。指数、
inf/nan、长尾数、>15 位小数回落到 `from_chars`。

用 2,991,695 条随机短十进制（含正负号、0–17 位小数）与 `from_chars` 做逐位
（`memcmp`）对照，全部一致。`text_to_float` 211.23 → 55.91 ns，4.66× → 1.21×。

## 3. 剩余空间

- **`bigint_compare` 10.41×（88.28 ns）**：基准循环每步还有一次
  `list_get(rights, index)` 的 retain/unwrap；Rust/Go/Python 直接数组索引。
  运行期比较本身已经没有分配，是一个符号/长度/limb 循环。要再降，要么改夹具
  （固定右操作数），要么给 List 加 zip/借用索引；不是 `bigint_compare` 本身。
- **`floatarray_get` 4.45×（8.52 ns）**：内联后剩 `Option<Float>` 的构造和
  基准里的 `float_value` 解包；peer 是裸数组索引。
- **`decimal_compare` 3.81×（9.47 ns）**：同上，比较已内联，剩 `list_get` +
  `Option<Decimal>` 解包。
- **`bigint_from_int` 3.78×（181.36 ns）**：每次分配一个 BigInt 载荷再追加到
  List；Python 的 `int` 本来就是任意精度，这一侧是恒等操作（47 ns）。
- **`floatarray_set` 2.64×（3.82 ns）**：唯一性检查/边界分支还在；peer 是裸
  store。
- **`decimal_add` 2.34×、`decimal_from_text` 2.46×**：本轮没改。前者是运行期
  调用 + 两个 16 字节操作数落栈；后者是解析器逐字节扫描。
- **`floatarray_from_list` 2.00×、`floatarray_slice` 1.89×、`bigint_from_text`
  1.88×、`text_from_bigint` 2.11×**：拷贝/格式化成本，未在本轮重点内。

## 4. 验证

- `thesis.exe test ../examples`：**1878 个例子通过、0 失败**。
- `numeric_tests.exe`（对 `examples/numeric.ths` 的 105 个验收例）：
  **0 failures**；内存检查 105 例、0 不平衡。
- `numeric_runtime_tests.exe`：rc=0，结束 `live_objects=0 live_bytes=0`
  （覆盖 Bytes 视图的 retain/release）。
- `numeric_ops_tests.exe`：0 failures。
- 浮点快路径与 `from_chars` 的 299 万条随机逐位对照：全部一致。
- 逐函数 Numeric 29 个用例：四语言校验和全部一致。

## 5. 复现

```sh
python tools/bench/stdlib/run.py numeric --samples 9 --warmup 2 \
    --output tools/bench/build/stdlib/numeric-final.json
```

模块契约见 [tools/bench/stdlib/README.md](../../tools/bench/stdlib/README.md)。
