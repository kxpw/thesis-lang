# 容器四语言性能对照（2026-11-21）

目标：对各负载，先分别取 Rust、Go、Python 的样本耗时中位数，再取这三个数的中位数；Thesis 耗时不高于该值即达标。

| 负载 | Thesis 优化前 (ms) | Thesis 优化后 (ms) | Rust (ms) | Go (ms) | Python (ms) | 三者中位数 (ms) | 优化后 / 目标 |
|---|---:|---:|---:|---:|---:|---:|---:|
| `list_append` | 75.25 | 43.90 | 29.75 | 57.71 | 603.07 | 57.71 | 0.76× |
| `map_set` | 28.59 | 28.01 | 24.01 | 48.12 | 86.88 | 48.12 | 0.58× |
| `map_put` | 23.17 | 29.44 | 24.04 | 50.07 | 96.40 | 50.07 | 0.59× |
| `set_add` | 25.10 | 28.32 | 25.08 | 51.16 | 94.85 | 51.16 | 0.55× |

四项均达标。`list_append` 的 Thesis 耗时降低约 42%；Map 和 Set 在本次优化前已达标。后测 Map 和 Set 单项的绝对时间更高，比较语言的单项耗时也都上升，此数据不足以判定索引改动带来的净收益或回归。

- `list_append` 追加一百万个整数再求和。`map_put` 和 `set_add` 将既有混合用例拆开，各做一万次写入（五千个不同键）。四语言分别通过相同的结果校验。Go、Rust 在原生容器上用容量提示；Thesis 以空容器开始，按需增长。
- Windows 11 x64，MSVC Release 构建 Thesis，LLVM 23.1.5；Rust 1.99.1（`rustc -O`）、Go 1.27.4、CPython 3.15.2。各语言交替采样，每项预热 5 次，计时 21 次。Thesis 用 AOT 产物。计时包括进程启动，不包括构建；短负载中不能据此推断容器操作本身的耗时。
- [优化前原始样本](collections-before-2026-11-21.json)及[优化后原始样本](collections-after-2026-11-21.json)。两次均使用同一工作区中的源码，包含本任务前已有的未提交变更；优化前基线已补齐缺失的释放队列声明。

```sh
python tools/bench/run.py --only list_append,map_set,map_put,set_add --langs thesis,go,python,rust --samples 21 --warmup 5
```
