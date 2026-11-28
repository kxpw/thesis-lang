# 性能基线（工作包 5.3）

一组固定的基准，thesis / Go / Python 三份**同算法**实现并排计时。首份基线
`baseline-2026-11-19.json` 生成于 2026-11-19，提交 `fb86d8d`（生成时工作区干净）。
之后每个发布版本都应重跑一份，并用 `--compare` 与上一份比较（见 §4、§5）。

List、Map、Set 的四语言专项对照见 [2026-11-21 容器基准](collections-2026-11-21.md)；
标准库逐函数对照（List/Set/Text/Bytes/Decimal/BigInt/FloatArray/regex）见
[2026-11-21 逐函数基准](stdlib-2026-11-21.md)；优化后的重跑见
[2026-11-22 逐函数基准](stdlib-2026-11-22.md)（3 × 11 样本合并）；其中 Text/Regex 的优化前后见
[2026-11-21 Text/Regex 优化](text-regex-optimization-2026-11-21.md)，Numeric 见
[2026-11-21 Numeric 优化](numeric-optimization-2026-11-21.md)，Bytes→Text 见
[2026-11-22 Bytes 优化](bytes-optimization-2026-11-22.md)。
语言特性维度（闭包/高阶函数、Option/Result、记录与递归类型、结构相等）的四语言对照见
[2026-11-23 扩展基准](stdlib-extended-2026-11-23.md)，其中并发（spawn/join、并行分片求和）
单列为同一页的 §7；递归类型与分配器的优化记录见
[2026-11-23 递归类型与分配器优化](records-optimization-2026-11-23.md)；
AOT 产物跨目录可复现的修复与证据见
[2026-11-23 可复现构建](reproducible-builds-2026-11-23.md)；WSL/Linux 构建修复与
两个平台的测量噪声对照见
[2026-11-24 WSL/Linux 构建与噪声](wsl-linux-build-and-noise-2026-11-24.md)。
这些专项都不改变默认基准集。

## 1. 首份基线结果

中位数，单位毫秒；倍数一栏是相对 Python（越小越快）。样本数：`hello` 51，
其余 21。三语言对每个基准输出同一个校验和，校验和不一致时运行器直接失败，
不进入计时。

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

读法：

- **thesis 快于 Python 的 7 项**：`int_loop` 0.06×、`recursion` 0.09×、
  `list_append` 0.12×、`json_parse` 0.17×、`hello` 0.31×、`csv_agg` 0.52×、
  `text_ops` 0.67×。
- **thesis 慢于 Python 的 1 项**：`map_set` 2.76×（106.95 ms 对 38.82 ms）。
  这是已知的集合实现差距，不在本工作包里修；下一版如果继续变慢，按 §5 记录解释。
- **与 Go 比**：4 项快于 Go（0.49×–0.90×），3 项慢于 Go（1.02×–1.43×），
  `map_set` 差距最大，4.83×（106.95 ms 对 22.15 ms）。
- 绝对时间包含进程启动（三语言都按「启动进程、算完、退出」计时）；启动本身的
  底噪由 `hello` 单独给出。`hello` 的中位数 10.38 ms 里主要是 Windows 进程创建
  与 thesis 运行时初始化。

## 2. 基准集

定义在 [`../../tools/bench/run.py`](../../tools/bench/run.py) 的 `CASES`，
实现分别在 `tools/bench/cases/<名字>/{thesis,go,python}/`：

| 基准 | 负载 | 输入 |
|---|---|---|
| hello | 进程启动 + 打印一行 | 无 |
| int_loop | 5,000,000 次整数取模累加 | 无 |
| recursion | `fib(30)` × 3（朴素递归） | 无 |
| list_append | List 追加 1,000,000 个整数后求和 | 无 |
| map_set | Map / Set 各写入 10,000 次（5,000 个键） | 无 |
| text_ops | 20,000 行 split / join / 查找 | 无 |
| json_parse | 解析 20,000 个元素的平铺 JSON 数组 | `json_parse.json`（228,518 B） |
| csv_agg | 聚合 20,000 行 CSV（id / value） | `csv_agg.csv`（434,604 B） |

输入由运行器用固定种子 `20261119` 生成，三语言读同一份文件；文件字节数与
sha256 前 16 位写进基线 JSON 的 `inputs`。**thesis 一律用 `thesis build` 的 AOT
产物计时，不用 `thesis run`**（后者把编译时间也算进去）。

## 3. 机器与参数

来自 `baseline-2026-11-19.json` 的 `machine` / `params`：

| 项 | 值 |
|---|---|
| OS | Windows 11（`Windows-11-10.0.26200-SP0`） |
| 架构 | AMD64 |
| CPU | `Intel64 Family 6 Model 165 Stepping 2, GenuineIntel`，16 逻辑核 |
| 编译器 | `cpp/build/bin/thesis.exe`，sha256 前 16 位 `de6b6c286c92085b` |
| LLVM | `clang+llvm-23.1.5-x86_64-pc-windows-msvc`（基线 JSON 里记为 `unknown`，因为生成时没有导出 `LLVM_ROOT`；构建输出与二进制哈希可复核） |
| Python | 3.15.2（`E:\Scoop\apps\python\current\python.exe`） |
| Go | go1.27.4 windows/amd64 |
| 采样 | compute 21 次、startup（hello）51 次，取中位数 |
| 预热 | `--warmup 3`；启动基准内部提高到 `max(3, 20) = 20` 次 |
| 回归门槛 | 5.0% |

计时是**本机墙钟**：没有绑核、没有关后台程序、没有多次全量取最优。
同一台机器上相邻两次跑，短基准（`hello`、`text_ops`）的抖动可以到几个百分点；
比较时请看 §5 的门槛机制，不要拿单次样本下结论。

## 4. 怎么复跑

在仓库根目录：

```sh
# 全量：重新构建 8 个 thesis AOT 产物与 8 个 Go 二进制，再计时
python tools/bench/run.py --json specs/perf/baseline-$(date +%F).json

# 全量并同时写一份人读的 markdown（STAMP 换成新版本日期）
STAMP=$(date +%F)
python tools/bench/run.py --json specs/perf/baseline-$STAMP.json \
    --md specs/perf/baseline-$STAMP.md

# 只跑两个基准、只比两门语言（调试运行器时用）
python tools/bench/run.py --only hello,int_loop --langs thesis,go

# 复用 tools/bench/build/ 下已有的产物，不重新构建
python tools/bench/run.py --skip-build

# 机器可读输出默认在 tools/bench/build/last.json（被 .gitignore 覆盖）
```

`--samples` / `--startup-samples` / `--warmup` 可以改采样数；改动后的数字与
本基线不可直接比较，要在新基线的 `params` 里能看出来。

## 5. 5% 门槛怎么用

```sh
python tools/bench/run.py \
    --compare specs/perf/baseline-2026-11-19.json \
    --threshold 5 --explain "Map 改成哈希索引，先接受这次抖动" \
    --json tools/bench/build/last.json
```

行为（`tools/bench/run.py` 的 `compare` / `main`）：

- 对每个 `基准 × 语言` 计算 `(本次中位数 - 基线中位数) / 基线中位数`；
- 超过 `--threshold`（默认 5%）的项列在 stderr，**退出码 1**；
- 给了 `--explain` 则退出码 0，解释写进结果 JSON 的
  `comparison.explain`，markdown 表也会带上一行「解释：…」；
- 判据覆盖三种语言，不只 thesis；Python / Go 的版本或机器变了同样会触发，
  这时应该换一台同配置机器重建基线，而不是给 thesis 编解释；
- `--compare` 只读旧 JSON，不修改它；新结果写到 `--json` 指定的路径（默认
  `tools/bench/build/last.json`）。

实测输出（2026-11-19，与本基线同一提交 `fb86d8d`、同一个 `thesis.exe`）：

1. **全量重测**（21 / 51 样本）与基线比较：**17 / 24 项**超过 5%，退出码 1。
   17 项分布在三门语言，并且集中在这次运行的后半段（`csv_agg` 三语言分别
   +25.42% / +26.64% / +31.63%）。这是整机负载 / 节流，不是 thesis 单独变慢。
   门槛把它拦下来，正是为了让这种现象先被看见、再被解释。
2. **只看 `hello` / `int_loop` 并给出解释**：

   ```text
   与基线 `specs/perf/baseline-2026-11-19.json` 比较，阈值 5%：**4 项变慢**

   解释：同一提交、同一二进制、同一机器的重复采样；thesis/go/python 同向变化，判定为机器噪声

   | 基准 | 语言 | 基线 (ms) | 本次 (ms) | 变化 |
   |---|---|---|---|---|
   | hello | thesis | 10.38 | 10.57 | +1.78% |
   | hello | go | 21.32 | 21.35 | +0.14% |
   | hello | python | 34.02 | 35.77 | +5.16% |
   | int_loop | thesis | 24.48 | 28.39 | +15.98% |
   | int_loop | go | 38.46 | 45.31 | +17.80% |
   | int_loop | python | 379.77 | 454.61 | +19.71% |
   ```

   退出码 0，解释写进结果 JSON 的 `comparison.explain`。三语言同向变慢说明
   问题在测量环境，不在某一门语言的实现。
3. **门槛算术自检**：拿同一份 JSON 与自身比较，`24` 项全部 `0.00%`、`0` 项回归。
   这验的是公式与边界（24 = 8 个基准 × 3 门语言），**不是**两次测量的
   可复现性；同一台机器上重复测量的噪声见上面两条。

因此：**同一提交在本机上也复现不出字面上的 0.00%**。比较一份新结果与旧基线时，
先看变化是不是三语言同向；同向就是环境漂移，按 §6 记录并给出解释，不要据此改代码。

## 6. 每个版本都要重跑（发布惯例）

不接 CI，作为发布清单里的一条**可执行**惯例：

1. **发布前**在当前版本跑全量，把结果存成
   `specs/perf/baseline-<版本或日期>.json`，连同生成的 `.md` 一起提交。
   文件名只增不改；不要覆盖旧基线（旧基线是下一版比较的对象）。
2. **新版本**在同一个工作区跑全量，加上
   `--compare specs/perf/baseline-<上一版>.json --threshold 5`。
3. 任何一项超过 5%，必须在提交信息或本目录的 `README` / 验收记录里写解释，
   并把解释通过 `--explain` 传给运行器；**没有解释的回归以退出码 1 算失败**。
4. 基线 JSON 自带 `git.commit`、`git.dirty`、`thesis_sha256_16`、输入文件哈希
   与 `machine`。换机器、换 Python / Go 版本、换编译选项后，不拿新旧两份直接
   对比；先在新环境落一份基线，再谈回归。
5. 新基线入库后，下一版比较的对象就是它；链条不断，历史文件不删。

这一条的意义是让「比上一版慢 5% 要有解释」变成一次命令的退出码，而不是
发布前凭印象判断。
