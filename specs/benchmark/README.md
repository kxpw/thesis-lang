# 基准（工作包 3.5 / 3.6）

「thesis 是不是比 Python / Go / 带类型标注的 Python 更容易一次写对命令行与数据处理
任务」的一组可重跑材料：任务集、四种语言的参考实现、判分器、流水线、统计。

**设计在 [../benchmark-design.md](../benchmark-design.md)**（任务构成、对照组、模型矩阵、
四项指标、判定阈值的原文）。这份 README 只讲**怎么跑**。

> 本包（3.5）**不跑真模型**（没有 API key），所以仓库里没有任何供应商数字。
> 整条流水线用离线桩（`agent_stub.py`）跑通，产出结构完全正确的
> `results.jsonl` / `summary.json`（含置信区间），只是数字没有意义。
> 接真模型的唯一接缝是 `run_benchmark.py --agent-cmd`，见文末 §6。

---

## 1. 环境

| 需要 | 版本 / 位置 | 怎么指定 |
|---|---|---|
| Python | ≥ 3.10（`stats.py` 用了 `X \| Y`） | 默认 `sys.executable`；`BENCH_PYTHON` 覆盖 |
| thesis 编译器 | `F:\thesis-lang\cpp\build\bin\thesis.exe` | `THESIS_BIN` 覆盖，或放 PATH |
| clang（thesis 链接要用） | `F:\thesis-lang\.llvm\clang+llvm-*\bin` | 适配器会自己加进 PATH；已在 PATH 就什么都不做 |
| Go | ≥ 1.21 | `BENCH_GO` 覆盖，或放 PATH |

只跑离线桩 + 判分参考实现时，**只需要 Python 和 thesis**（Go 组可以跳过）。

```powershell
cd F:\wt\3.5\specs\benchmark\harness
```

---

## 2. 目录

```text
specs/benchmark/
├── tasks/<task-id>/            # 63 个任务，唯一来源是 harness/gen_tasks.py
│   ├── task.md                 #   自然语言需求（模型能看到的全部）
│   ├── meta.json               #   机器可读字段（模型看不到）
│   ├── hidden/cases.json       #   隐藏测试：argv / stdin / stdout / exit / files
│   ├── hidden/script.py        #   多步剧本（只有 multi-step-cli）
│   └── fixtures/               #   铺进判分工作目录的输入文件（10 个任务有）
├── reference/
│   ├── python/_all_solutions.py       # Python 组单一来源（铺成 <task>/main.py）
│   ├── python_typed/_all_solutions.py # 强对照单一来源（类型标注 + doctest）
│   ├── go/_all_solutions.go           # Go 组单一来源（铺成 <task>/main.go）
│   └── thesis/<task>/solution.ths     # thesis 组：打包产物，直接可读
│       └── thesis/<task>/BLOCKED.md   # 写不出来的任务：缺哪个语言特性
├── thesis-src/
│   ├── fragments/*.ths         # thesis 参考实现的公共片段（wc / io / grep / text …）
│   └── mains/<task>.ths        # 每个任务自己的入口（只有一个 main）
├── prompts/                    # 三个对照组的语言说明（thesis 用 docs/AGENT-ONE-PAGER.md）
├── harness/
│   ├── gen_tasks.py + tasks_*.py  # 任务生成器（题面/隐藏测试/meta 的唯一来源）
│   ├── judge.py                   # 判分器：跑一个任务对一份实现
│   ├── adapters/                  # thesis / python / python_typed / go
│   ├── run_benchmark.py           # 任务 × 语言 × 槽位 × 重复 → results.jsonl
│   ├── stats.py                   # 配对 bootstrap + 「更好/没差别/更差」判定
│   ├── agent_stub.py              # 离线桩（不调模型）
│   ├── materialize_refs.py        # 把 _all_solutions.* 铺成每任务入口
│   ├── pack_thesis_refs.py        # 把片段 + 入口拼成 reference/thesis/<task>/solution.ths
│   ├── check_refs.py              # 跑全部参考实现的隐藏测试，出通过/失败表
│   └── selftest.py                # 全套自检（任务集/参考实现/桩流水线/判分器会判错）
└── benchmark.config.json          # 模型槽位 → 真实模型（本包 model 一律 null）
```

**为什么参考实现是「一个文件铺成 63 份」**：Python / Go / 带标注 Python 的公共工具
（读 stdin、切行、格式化）在 63 道题里几乎一样，写成 63 份手抄本必然漂。单一来源 +
`materialize_refs.py` 让「改一处、铺 63 处」成为机械动作，`selftest.py` 检查漂移。

**为什么 thesis 用片段**：`thesis build` 只编译一个入口文件，跨文件要 `import`；
把公共部分抽成片段再按名字去重拼进入口，最终每个任务仍然只有**一个** `solution.ths`。
写不出来的任务在 `BLOCKED.md` 里记原因（见 [../benchmark-design.md](../benchmark-design.md) §2.5）。

---

## 3. 五分钟：先确认仓库是自洽的

```powershell
python gen_tasks.py --check          # 任务目录与生成器一致
python materialize_refs.py --check   # 每任务的 main.py/main.go 与单一来源一致
python pack_thesis_refs.py --check   # solution.ths 与片段一致
python selftest.py                   # 以上 + 参考实现全过 + 判分器会判错
```

`selftest.py` 会做七件事（任一失败即非零退出）：

1. 任务集完整：63 个目录、`task.md`/`meta.json`/`hidden/cases.json` 都在；case 里有
   `stdout` 或 `script`；
2. 生成器自洽：`gen_tasks.py --check`；
3. 参考实现自洽：`materialize_refs.py --check`、`pack_thesis_refs.py --check`；
4. **每个 thesis 参考实现过它自己的隐藏测试**（`check_refs.py`），写不出来的任务必须
   有 `BLOCKED.md`；
5. **离线桩跑通全流水线**：`run_benchmark.py --agent-cmd echo-stub`，要求
   `results.jsonl` 每行字段齐全、`summary.json` 有 `thresholds` / `comparisons` /
   `ci95`；
6. **判分器会判错**：故意错的实现（改一个字节的输出）必须判 `fail`；
7. **文档与代码的阈值一致**：`specs/benchmark-design.md` 里那段 JSON 与
   `stats.py` 的 `THRESHOLDS` 逐键相等。

---

## 4. 判一个任务

```powershell
# thesis 参考实现
python judge.py --task ../tasks/wc-lines --lang thesis --impl ../reference/thesis/wc-lines

# Python 参考实现
python judge.py --task ../tasks/csv-average --lang python --impl ../reference/python/csv-average

# 人类可读 vs JSON
python judge.py --task ../tasks/wc-lines --lang thesis --impl ../reference/thesis/wc-lines --json
```

判分器只走进程边界，**从不读实现源码**：铺 fixtures → 编译一次 → 每个 case 起一个子进程
→ 比 stdout / 退出码 / 产物文件。`--keep` 保留临时工作区（调试用）。

---

## 5. 跑一遍（离线桩）

```powershell
# 全量：63 任务 × 4 语言 × 2 槽位 × 1 次重复（离线桩，几十秒到几分钟）
python run_benchmark.py --tasks all --lang thesis,python,python-typed,go `
  --slots provider_a_fast,provider_a_strong --runs 1 `
  --out results/selftest --agent-cmd echo-stub

python stats.py --results results/selftest/results.jsonl
```

输出：

| 文件 | 内容 |
|---|---|
| `results.jsonl` | 一行 = 一个（任务, 语言, 槽位, 重复）；字段见下图 |
| `summary.json` | 每语言均值与 `pass_at_1_ci95`、配对比较 `ci95`、`verdicts`（含下一步）、`thresholds` |
| `prompts/*.md` | 每次调用的完整提示词（事后审计用） |

一条记录的字段：

```text
task language model_slot run difficulty domains max_rounds
passed pass_at_1 rounds_to_pass gave_up passed_cases total_cases
compile_sec run_sec wall_sec judge_stage rounds[] run_id
```

`pass_at_1` = 第 0 轮就过；`rounds_to_pass` 只在通过时给值，失败时 `null`、
`gave_up=true`（统计按 `MAX_ROUNDS+1 = 6` 记）。判定阈值见设计稿 §6。

**离线桩只有两种模式**：`echo-stub`（把参考实现抄进工作目录，所以全过）和
`echo-stub-fail`（永远不写实现，验证「跑满 5 轮仍失败」的路径）：

```powershell
python run_benchmark.py --tasks wc-lines --lang thesis --runs 1 `
  --out results/stub-fail --agent-cmd echo-stub-fail
```

---

## 6. 3.6：接真模型（本包没做）

流水线不认模型，只认一个命令模板。**只改这里，不改脚本**：

```powershell
python run_benchmark.py --tasks all --lang thesis,python,python-typed,go `
  --slots provider_a_fast,provider_a_strong,provider_b_fast,provider_b_strong `
  --runs 3 --out results/2026-xx-xx `
  --agent-cmd "python agent_runner.py --prompt {prompt_file} --out {workdir} --model provider_a_strong"
```

模板变量：`{prompt_file}`（完整提示词文件）、`{workdir}`（实现写到这个目录的根）、
`{task}`、`{lang}`、`{run}`、`{round}`。契约：命令退出码 0 且把实现写进 `{workdir}`。
槽位 → 真实模型的映射在 [benchmark.config.json](benchmark.config.json)，本包
**`model` 一律是 `null`**：填上它、拿到 API key 之后，3.6 才算有数字。

「一天内重跑出同一组数字」（ROADMAP-DETAIL 测试标准 ②）指的是：拿到
`benchmark.config.json` 里填好的模型与 key 之后，照 §3 + §5 + §6 跑完三件事——
自检、离线桩、真模型——不许再改任何任务、判分规则或阈值。

---

## 7. 维护规则

| 要改什么 | 改哪里 | 之后跑 |
|---|---|---|
| 加/改任务 | `harness/tasks_*.py`（**不要手改 `tasks/`**） | `gen_tasks.py` → `check_refs.py` → `selftest.py` |
| 改 Python/Go 参考实现 | `reference/<lang>/_all_solutions.*` | `materialize_refs.py` |
| 改 thesis 参考实现 | `thesis-src/fragments/*.ths` 或 `thesis-src/mains/<task>.ths` | `pack_thesis_refs.py` |
| 改判定阈值 | `stats.py` **和** `benchmark-design.md` §6.2 的 JSON（两处必须同时改） | `selftest.py` |

改阈值 = 重打 tag、重跑。仓库里只承认 `bench-3.5-freeze` 之后的结果
（设计稿 §6.4 第 4 条）。