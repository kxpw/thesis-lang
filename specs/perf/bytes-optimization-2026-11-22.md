# Bytes 性能优化（2026-11-22）

针对 [逐函数基线](stdlib-2026-11-21.md) 的 Bytes 模块：`text_from_bytes_range`
（6.45×）、`text_from_bytes`（2.07×）、`text_from_codepoint`（2.29×）。目标不变：
`Thesis / peer 中位数 ≤ 1.00x`。

## 1. 前后对照

同机、同四语言夹具，9 样本 / 2 预热；绝对时间 ns/次，倍数是本次运行内
Thesis / Rust、Go、Python 三者中位数。

| 用例 | 优化前 | 优化后 | 绝对提速 | 优化前倍数 | 优化后倍数 |
|---|---:|---:|---:|---:|---:|
| `text_from_bytes_range` | 40,881.25 | 3,156.25 | 13.0× | 6.45× | **0.52×** |
| `text_from_bytes` | 403,987.50 | 217,943.75 | 1.85× | 2.07× | **1.12×** |
| `text_from_codepoint` | 216.42 | 192.19 | 1.13× | 2.29× | **2.03×** |
| `bytes_at` | 6.74 | 7.19 | — | 0.51× | **0.54×** |
| `bytes_slice` | 1,781.25 | 1,675.00 | — | 0.54× | **0.52×** |
| `bytes_len` | 31.25 | 37.50 | — | 0.19× | **0.23×** |
| `text_bytes` | 53,550.00 | 47,525.00 | — | 0.47× | **0.47×** |

Bytes 模块从 3 项高于 peer 中位数降到 2 项；最差 2.03×。
原始样本：[优化前](stdlib-2026-11-21.json)、
[优化后全量](stdlib-2026-11-22-optimized.json)、
[Bytes 专项优化后](bytes-optimized-2026-11-22.json)。

## 2. 改了什么

### 2.1 `validatedText`：ASCII 8 字节跳过 + lead 宽度表（`runtime/text_ops.cpp`）

旧校验器对每个字节都走一遍「是不是 ASCII / `(b & 0xE0)` / `(b & 0xF0)` /
续字节循环 / 过度长 / 代理对 / 越界」的分支链。16 KB 的 ASCII 切片要 40.9 µs。

新实现：

- 先按 8 字节一个字读，检查 `0x8080808080808080`；全 ASCII 时直接 `i += 8`；
  剩余尾部再逐字节跳过 ASCII；
- 非 ASCII 用一张 `constexpr std::array<uint8_t,256>` 的 lead 宽度表
  （ASCII=1，`C2–DF`=2，`E0–EF`=3，`F0–F4`=4，其余=0），把宽度判断从
  三连分支变成一次查表；
- 按 width 分成 2/3/4 字节三段直接检查续字节、解码码点、判过度长/代理对/越界，
  不再走通用的 `for (k=1; k<width;...)` 循环；
- 失败时仍把 `*at` 写成**序列首字节**下标，和旧实现及 `text_runtime.cpp` 的
  非法输入用例逐条一致。

`text_from_bytes_range` 40.9 µs → 3.16 µs（13.0×），`text_from_bytes`
404 µs → 218 µs（1.85×）。范围用例的夹具是纯 ASCII，所以直接吃到 8 字节跳过的收益；
全量用例是 `"abc你好"` 循环，仍有 3 字节 ASCII + 6 字节 CJK 的混合，提升较小。

### 2.2 `text_from_codepoint`：直接写 Text 缓冲区（`runtime/text_ops.cpp`）

旧实现每次 `std::string out; encodeTo(out, cp); thesis_text_from_utf8(...)`：
一次 `std::string` 分配 + 一次 Text 分配 + 一次整体拷贝，还套了 `boundary`
的 try/catch。新实现：

- 先校验 `0 ≤ cp ≤ 0x10FFFF` 且不是代理对；
- 按宽度分配一个精确大小的 `Text`（`thesis_text_alloc_uninit`），直接把 1–4 个
  UTF-8 字节写进去；
- 不建 `std::string`，也不套 `boundary`（这条路径没有可能抛异常的 C++ 操作）。

`192.19 ns`，从 2.29× 降到 2.03×。剩下的主要是每次小对象分配本身：
Go 的 `string(rune)` / Rust 的 1–4 字节分配约 30–95 ns。

## 3. 剩余空间

- **`text_from_codepoint` 2.03×（192 ns）**：1–4 字节 Text 的分配/释放是主成本。
  再往下需要给常见码点做**驻留缓存**（immutable Text 可以安全共享），但那会引入
  一张全局/线程内缓存和它的生命周期管理；本轮没做。
- **`text_from_bytes` 1.12×（218 µs / 117,964 字节，约 1.85 ns/字节）**：
  夹具是混合 ASCII + CJK；ASCII 段已用 8 字节跳过，CJK 仍逐码点查表/验续字节。
  再快需要 SIMD UTF-8 校验或 DFA；本轮没做。
- `bytes_at` / `bytes_slice` / `bytes_len` / `text_bytes` 已在 0.23–0.54×，
  不再处理。

## 4. 验证

- `thesis.exe test ../examples`：**1878 个例子通过、0 失败**。
- `collections_runtime_tests.exe`：rc=0；其中 `text_runtime.cpp` 覆盖
  `text_from_bytes` / `text_from_bytes_range` 的合法输入、非法 UTF-8 首字节下标、
  截断序列、代理对和范围夹取。
- 逐函数全量 75 个用例：四语言校验和一致；优化后 44/75 高于 peer 中位数。

## 5. 复现

```sh
python tools/bench/stdlib/run.py bytes --samples 9 --warmup 2 \
    --output tools/bench/build/stdlib/bytes-final.json
```

模块契约见 [tools/bench/stdlib/README.md](../../tools/bench/stdlib/README.md)。
