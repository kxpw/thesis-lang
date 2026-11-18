# 工作包 5.3：性能基线

状态：**完成（2026-11-19）**。基线 `specs/perf/baseline-2026-11-19.json` 对应提交
`fb86d8d`（生成时工作区干净）。**只在本机 Windows 上实跑**；Linux / macOS 没有验证。

## 范围

[ROADMAP-DETAIL.md](../../ROADMAP-DETAIL.md) §7 的 5.3 三条：

| # | 测试标准 | 产物 |
|---|---|---|
| ① | 一组固定的基准与 Go、Python 并排公布，每个版本重跑 | [`tools/bench/cases/`](../../tools/bench/cases/) 的 8 组三语言实现；[`tools/bench/run.py`](../../tools/bench/run.py)；[`baseline-2026-11-19.json`](../perf/baseline-2026-11-19.json)；[`README.md`](../perf/README.md) §1/§4/§6 |
| ② | 「唯一所有者免计」之后纯标量函数的 IR 里没有计数调用 | `cpp/tests/ir_scalar.cpp` + `cpp/tests/fixtures/ir_scalar.ths`，CTest 名 `ir_scalar` |
| ③ | 任何一项基准比上一个版本慢 5% 以上要有解释 | `run.py` 的 `--compare / --threshold / --explain`；[`README.md`](../perf/README.md) §5 §6 |

按约定，本工作包**没有改** `ROADMAP.md` 与 `specs/STATUS.md`，也没有改编译器语义。
`ir_scalar` 只读 `thesis emit` 的文本，不改变发射结果。

---

## 1. ① 固定基准与三语言并排

### 1.1 交付物

- **8 个基准**：`hello`（启动）、`int_loop`、`recursion`、`list_append`、`map_set`、
  `text_ops`、`json_parse`、`csv_agg`。每个基准在
  `tools/bench/cases/<名字>/{thesis,go,python}/` 各有一份**同算法**实现。
- **固定输入**：`tools/bench/run.py` 用种子 `20261119` 生成
  `csv_agg.csv`（434,604 B）与 `json_parse.json`（228,518 B），三语言读同一份文件；
  字节数与 sha256 前 16 位写进基线 JSON 的 `inputs`。
- **正确性门**：计时前先各跑一次，三语言的校验和必须相同；不同直接报错退出，
  不进入计时。8 个基准的校验和已写进 JSON。
- **thesis 一律 AOT**：用 `thesis build` 的产物计时，不用 `thesis run`（后者含编译）。
- **人读结果**：[`README.md`](../perf/README.md) §1 的并排表，数字全部由基线 JSON 生成。

### 1.2 首份基线

`generated_at = 2026-11-19T01:40:24+08:00`，`git.commit = fb86d8d35568…`，
`git.dirty = false`，`thesis_sha256_16 = de6b6c286c92085b`。

| 基准 | thesis (ms) | go (ms) | python (ms) | thesis / Python | Go / Python | 样本数 |
|---|---:|---:|---:|---:|---:|---:|
| hello | 10.38 | 21.32 | 34.02 | 0.31× | 0.63× | 51 |
| int_loop | 24.48 | 38.46 | 379.77 | 0.06× | 0.10× | 21 |
| recursion | 28.04 | 31.24 | 306.41 | 0.09× | 0.10× | 21 |
| list_append | 28.97 | 24.29 | 241.35 | 0.12× | 0.10× | 21 |
| map_set | 106.95 | 22.15 | 38.82 | 2.76× | 0.57× | 21 |
| text_ops | 37.22 | 26.07 | 55.33 | 0.67× | 0.47× | 21 |
| json_parse | 13.08 | 23.07 | 77.21 | 0.17× | 0.30× | 21 |
| csv_agg | 25.88 | 25.30 | 49.41 | 0.52× | 0.51× | 21 |

中位数；参数 `samples=21`、`startup_samples=51`、`warmup=3`、`threshold=5.0`。
7 项 thesis 快于 Python（0.06×–0.67×）；`map_set` 慢于 Python（2.76×），
是已知的集合实现差距，本工作包不修。

机器（基线 JSON 原样）：Windows 11 `10.0.26200`、AMD64、16 逻辑核、
`Intel64 Family 6 Model 165 Stepping 2, GenuineIntel`；Python 3.15.2；
Go 1.27.4 windows/amd64；LLVM 23.1.5（JSON 的 `llvm_root` 记为 `unknown`，
因为生成基线时没有导出环境变量；二进制哈希 `de6b6c28…` 可以复核）。

### 1.3 「每个版本重跑」

写成 [`README.md`](../perf/README.md) §6 的发布惯例：发布前跑全量并存
`specs/perf/baseline-<版本或日期>.json`；下一版用
`--compare` 对上一版；超过 5% 必须用 `--explain` 写解释；旧基线只增不删。
按任务约定**没有接 CI**。

---

## 2. ② 纯标量函数的 IR 计数门

`cpp/tests/ir_scalar.cpp` 调用 `thesis emit tests/fixtures/ir_scalar.ths`，
逐函数统计三类计数调用：

1. 直接调用 `@thesis_retain` / `@thesis_release` / `@thesis_alloc`；
2. 类型包装 `@__thesis_value_retain_N` / `@__thesis_value_release_N`
   （以及 `__thesis_edge_*`）；
3. 堆分配入口 `@thesis_list_alloc` / `@thesis_collection_new_typed` / `@thesis_concat`。

前 6 个函数是纯标量（`Int` / `Bool` / `Float`，无 `Text`、无集合）：`add`、
`is_even`、`scale`、`fib`、`sum_to`、`classify`，断言 retain / release / alloc
**全部为 0**。后 3 个堆值函数（`keep` / `pack` / `tally`）只打印实测计数、
不断言，作为 last-use（2.10）的对照基线。

直接运行（`cd cpp`）：

```text
纯标量函数（门槛：retain / release / alloc 都为 0）
  函数             retain  release    alloc   直接调用
  f__add                  0        0        0   retain=0 release=0 alloc=0
  f__is_even              0        0        0   retain=0 release=0 alloc=0
  f__scale                0        0        0   retain=0 release=0 alloc=0
  f__fib                  0        0        0   retain=0 release=0 alloc=0
  f__sum_to               0        0        0   retain=0 release=0 alloc=0
  f__classify             0        0        0   retain=0 release=0 alloc=0

堆值函数（只记录，不断言：last-use / 唯一所有者免计仍归 2.10）
  函数             retain  release    alloc   直接调用
  f__keep                 1        0        0   retain=0 release=0 alloc=0
  f__pack                 2        0        1   retain=0 release=0 alloc=0
  f__tally                1        2        1   retain=0 release=0 alloc=0

纯标量 IR 门通过：6 个函数，计数调用 0
```

CTest：

```text
1/1 Test #21: ir_scalar ........................   Passed    0.11 sec

100% tests passed, 0 tests failed out of 1
Total Test time (real) =   0.13 sec
```

**边界**：本分支（基于 `276cb82`）**没有合入** 2.10 的 last-use / 唯一所有者免计
（`feat/2.10-last-use` 仍是独立分支）。这个门断言的是「纯标量函数 IR 里没有计数
调用」这一**可观察结果**，不是「优化器已经实现了唯一所有者分析」；纯标量值本来
就不是堆值，所以今天直接为 0，门的作用是把它钉住，防止以后改动把堆路径混进标量
路径。堆值函数仍有计数（`keep` 1 次 retain、`pack` 2 retain + 1 alloc、
`tally` 1 retain + 2 release + 1 alloc），本工作包不把它们设成门。

---

## 3. ③ 5% 回归门槛

`run.py --compare <旧 JSON> --threshold 5` 对 `8 基准 × 3 语言 = 24` 项逐项算
`(本次 - 基线) / 基线`。超过阈值的项列在 stderr：

- 没有 `--explain`：**退出码 1**；
- 给了 `--explain "…"`：退出码 0，解释写进结果 JSON 的 `comparison.explain`，
  markdown 表也带一行「解释：…」。

### 3.1 实测：同一提交、同一二进制的全量重测

2026-11-19，在基线同一个工作区、同一个 `thesis.exe`（sha256 前 16 位仍是
`de6b6c286c92085b`）上执行：

```sh
python tools/bench/run.py --skip-build \
    --samples 21 --startup-samples 51 --warmup 3 \
    --compare specs/perf/baseline-2026-11-19.json --threshold 5 \
    --json tools/bench/build/self-compare-21.json
```

结果：**17 / 24 项超过 5%，退出码 1**。17 项全列：

```text
| 基准 | 语言 | 基线 (ms) | 本次 (ms) | 变化 |
| hello | thesis | 10.38 | 11.19 | +7.76% |
| hello | go | 21.32 | 23.42 | +9.86% |
| hello | python | 34.02 | 37.43 | +10.04% |
| int_loop | thesis | 24.48 | 25.92 | +5.88% |
| int_loop | go | 38.46 | 40.63 | +5.65% |
| int_loop | python | 379.77 | 400.85 | +5.55% |
| recursion | go | 31.24 | 33.31 | +6.64% |
| list_append | thesis | 28.97 | 35.60 | +22.89% |
| list_append | go | 24.29 | 29.99 | +23.48% |
| list_append | python | 241.35 | 303.88 | +25.91% |
| text_ops | go | 26.07 | 29.97 | +14.95% |
| json_parse | thesis | 13.08 | 16.00 | +22.35% |
| json_parse | go | 23.07 | 27.23 | +18.02% |
| json_parse | python | 77.21 | 89.90 | +16.44% |
| csv_agg | thesis | 25.88 | 32.46 | +25.42% |
| csv_agg | go | 25.30 | 32.05 | +26.64% |
| csv_agg | python | 49.41 | 65.04 | +31.63% |
```

**三语言同向、并且越到后面越慢**，说明是整机负载 / 节流，不是 thesis 实现回归。
这正是门槛要拦下来让人解释的情形。

### 3.2 实测：带 `--explain` 放行

只跑 `hello` / `int_loop`，其余参数同上，并给解释：

```sh
python tools/bench/run.py --skip-build --only hello,int_loop \
    --samples 21 --startup-samples 51 --warmup 3 \
    --compare specs/perf/baseline-2026-11-19.json --threshold 5 \
    --explain "同一提交、同一二进制、同一机器的重复采样；thesis/go/python 同向变化，判定为机器噪声" \
    --json tools/bench/build/self-compare-explain.json
```

真实输出（退出码 **0**）：

```text
| 基准 | 语言 | 基线 (ms) | 本次 (ms) | 变化 |
| hello | thesis | 10.38 | 10.57 | +1.78% |
| hello | go | 21.32 | 21.35 | +0.14% |
| hello | python | 34.02 | 35.77 | +5.16% |
| int_loop | thesis | 24.48 | 28.39 | +15.98% |
| int_loop | go | 38.46 | 45.31 | +17.80% |
| int_loop | python | 379.77 | 454.61 | +19.71% |

[compare] 4 项超过阈值，已按 --explain 放行
```

`hello` 的 thesis 只差 +1.78%；`int_loop` 三语言一起慢 16%–20%，与 3.1 的
后半段一致。

### 3.3 门槛算术与 0%

拿同一份 JSON 与自身比较（`run.compare`，24 项）：

```text
comparisons: 24 regressions: 0
max |delta_pct|: 0.0
```

24 = 8 基准 × 3 语言，`0.00%` 全部通过，确认公式与边界。**但这不是两次测量的
可复现性**：同一提交在同一台机器上重测，`hello` 已经能漂 +1.78%，`int_loop`
能漂 +16%–20%。所以验收结论是：门槛机制可用、能拦人能放行，但本机短时间重复
测量不足以支撑「±5% 内可复现」的更强承诺。

---

## 4. 构建与测试命令

```sh
export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
cd cpp && cmd //c build.cmd ir_scalar_tests thesis
```

输出（目标已是最新，因此没有重新编译）：

```text
-- Found LLVM 23.1.5 at F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc\lib\cmake\llvm
-- Configuring done (0.6s)
-- Generating done (0.5s)
-- Build files have been written to: .../cpp/build
ninja: Entering directory `build'
ninja: no work to do.
```

`ctest`（不在 PATH，用 VS 自带的）：

```sh
cd cpp/build
"/e/Microsoft Visual Studio/18/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe" \
    -R ir_scalar --output-on-failure
```

```text
1/1 Test #21: ir_scalar ........................   Passed    0.11 sec
100% tests passed, 0 tests failed out of 1
```

`thesis.exe` 的 sha256 前 16 位与基线 JSON 的 `machine.thesis_sha256_16`
（`de6b6c286c92085b`）一致，说明基线不是用另一个编译器跑出来的。

---

## 5. 边界与没做到

- **平台**：只在 Windows 11 本机（MSVC / LLVM 23.1.5）跑过；Linux / macOS 没有
  基线，也没有交叉验证。`run.py` 用 `os.name` 切 exe 后缀，理论上可移植，但没有
  实跑证据。
- **机器噪声**：没有绑核、没有关后台程序、没有多次全量取最优；只取中位数。
  3.1 / 3.2 的结果说明同一提交在同一台机器上也会有整机级漂移，逐项可达
  +5%～+30%，并且越到一次运行的后半段越明显。5% 门槛在这台机器上会误报，
  解释必须看「是不是三语言同向」。
- **样本数**：compute 21 次、startup 51 次，只报中位数，没有分位数、没有置信
  区间；样本数写进 JSON，换样本数的结果不能直接与本基线比较。
- **`map_set` 比 Python 慢 2.76×、比 Go 慢 4.83×**：这是已知的集合实现差距，
  本工作包只公布数字，没有优化。
- **② 与「唯一所有者免计」**：2.10 的 last-use / 唯一所有者分析没有合入本分支；
  这个门钉的是纯标量函数 IR 中计数为 0 的可观察结果，不证明该优化已经存在。
  堆值函数只记录、不断言。
- **③ 的比较范围**：`--compare` 对三语言都判，不只 thesis；Python / Go 版本
  或机器变化也会触发。没有接 CI（任务允许只写文档），没有自动的「发布前必须
  跑」门。
- **基线生成时的 `llvm_root` 是 `unknown`**：生成脚本没读到环境变量；靠
  `thesis_sha256_16` 与构建目录复核，JSON 本身没有记录 LLVM 路径。
- **重测 JSON 的 `git.dirty = true`**：3.1 / 3.2 两次重测时 `specs/perf/` 还没有
  入库（`README.md`、本记录刚写完）；源码提交仍是 `fb86d8d`，`thesis.exe` 的
  sha256 也与基线相同。基线 JSON 本身是 `dirty = false`。
- **`tools/bench/build/` 下的结果 JSON / exe 没有入库**：`.gitignore` 的
  `build/` 与 `*.exe` 已覆盖（`git check-ignore` 确认）。本次入库的只有
  `specs/perf/`（基线 JSON + README）、本记录，以及 `tools/bench/run.py`
  里一处注释路径的修正。

---

## 6. 重跑这一包

```sh
# 1. 构建（在仓库根目录）
export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
cd cpp && cmd //c build.cmd ir_scalar_tests thesis

# 2. IR 门
cd build && "/e/Microsoft Visual Studio/18/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe" \
    -R ir_scalar --output-on-failure

# 3. 全量基线（回到仓库根目录）
cd ../.. && python tools/bench/run.py \
    --json specs/perf/baseline-$(date +%F).json

# 4. 与首份基线比较（超出 5% 时按需加 --explain）
python tools/bench/run.py --skip-build \
    --compare specs/perf/baseline-2026-11-19.json --threshold 5 --explain "…"
```
