# 工作包 3.5：基准设计

状态：**设计完成、可执行的任务集与流水线完成（2026-11-18）**。
**跑真模型的数字没做**——没有 API key，这一半归 3.6（见 §6）。
设计稿 [benchmark-design.md](../benchmark-design.md) 先于任务集冻结，并按测试标准①打了 tag。

## 范围

ROADMAP-DETAIL §5 的 3.5：任务集、对照组、模型矩阵、四项指标、**预先写死的判定阈值**。
这一包的产物是**能跑的机器**，不是供应商数字——3.6 才是「跑并公开」。

## 1. 设计稿定下的东西（原文见 [benchmark-design.md](../benchmark-design.md)）

- **任务集**：63 个任务（要求 ≥60），`specs/benchmark/tasks/<id>/` 下每个含
  `task.md`（给模型的全部输入）、`meta.json`、`hidden/cases.json`（模型不可见的隐藏用例）。
  分布见 §3。
- **对照组**：thesis / Python / Go / **带类型标注和 doctest 的 Python**。每组提示词在
  `specs/benchmark/prompts/`，`meta.json` 的 `judged_by` 全是 `process`——**判分只走进程边界**
  （跑程序、比退出码 / stdout / 产物文件），不读源码，所以同一个隐藏测试能判四种实现。
- **模型矩阵**：至少两家 × 至少两档，用**角色槽位**（`provider_a_fast` / `provider_a_strong`
  / `provider_b_fast` / `provider_b_strong`），真实模型名放配置里。
- **四项指标**：`pass@1`、`rounds_to_pass`（**修复轮上限 5 轮**，超限记失败）、
  人审正确率（对一份被注入缺陷的实现判「能用/不能用」）、人审用时。
- **判定阈值（先写死，跑完不许改）**：

  | 判定 | 数值条件 |
  |---|---|
  | **thesis 更好** | 配对差值 95% 区间**下界 > +5.0 个百分点**；且 `rounds_to_pass` 配对差的中位数 > 0；且用强档 |
  | **没有差别** | 区间**跨 0** 且**宽度 ≤ 10.0 个百分点** |
  | **更差** | 区间**上界 < −5.0 个百分点** |
  | 其余 | **不确定** |

  配对单位是 `(任务, 槽位, 重复)`，区间用 **10000 次百分位 bootstrap（95%，种子
  `20261118`）**，重采样单位是**配对**而不是任务；`n_pairs < 200` 时任何判定一律降为
  `inconclusive`。**「+5 / −5 / 宽度 10」的由来**：温度 0.2、3 次重复下同一组合的方差约
  ±3 个百分点，5 是**大于噪声**的最小整数门槛；宽度 10 是「两边各 5」。
  这套数字与 `harness/stats.py` 的 `THRESHOLDS` 逐项相同，selftest 比对，不一致就红。
- **example 形态的决定**（ROADMAP §10 第 8 条要求 3.5 之前定）：三种新形态
  **表格写法 / 性质写法 / 需要先准备数据的例子**——决策与两条 §4 两问的答案写在设计稿 §7。
- **已知不做**：不做 UI、不做统计软件、这一包不跑真模型。

## 2. 交付物清单

| 产物 | 位置 | 状态 |
|---|---|---|
| 设计稿 | `specs/benchmark-design.md` | ✅ 含判定阈值与 example 形态决定 |
| 任务集 | `specs/benchmark/tasks/` | ✅ **63 个**，每个 `task.md` + `meta.json` + `hidden/cases.json` |
| 参考实现（Python） | `specs/benchmark/reference/python/` | ✅ 63 份，**63/63 通过** |
| 参考实现（Go） | `specs/benchmark/reference/go/` | ✅ 63 份，**63/63 通过** |
| 参考实现（thesis） | `specs/benchmark/reference/thesis/` | ⚠️ **1 份**（见 §4） |
| 参考实现（python-typed） | `specs/benchmark/reference/python-typed/` | ❌ **0 份**（见 §4） |
| 判分器 | `harness/judge.py` | ✅ 走进程边界，`--json` 输出 |
| 主流水线 | `harness/run_benchmark.py` | ✅ 含修复轮循环、离线桩 `agent_stub.py` |
| 统计 | `harness/stats.py` | ✅ 配对 bootstrap 置信区间 + 三种判定 |
| 语言适配器 | `harness/adapters/{thesis,python,python_typed,go}.py` | ✅ thesis 适配器经 `thesis build` 编一次、跑多次 |
| 参考实现自检 | `harness/check_refs.py` | ✅ 跑全部 63 任务 × 4 语言，输出 §4 那张表 |
| README | `specs/benchmark/README.md` | ✅ 照着能重跑（测试标准②） |
| 提示词 | `prompts/{python,python-typed,go}.md` | ✅（thesis 用 `docs/AGENT-ONE-PAGER.md`）|
| 冻结 tag | `bench-3.5-freeze` | ✅ 测试标准① 的证据 |

## 3. 任务集统计（从 `meta.json` 统计，不是手数）

63 个任务：**easy 29 / medium 29 / hard 5**。

能力面（一个任务可占多项）：`stdin` 50、`args` 31、`fs` 11。
领域面（前几项）：`text` 32、`data` 17、`fs` 10、`number` 8、`sort` 7、`wc` 6、
`path` 5、`csv` 4、`format` 4、`args` 4、`argv` 3、`group` 3、`grep` 3、`unicode` 3、
`console`/`recursion`/`counting` 各 3，其余 1–2。

**`difficulty` 与 `domains` 是出题时贴的标签、不是测量值**，所以判定阈值只允许用 `pass@1`
的差值，不允许「hard 上更差」这种事后切片当主结论——切片只用于解释（设计稿 §5.4）。

## 4. 参考实现的实测（`check_refs.py` 的真实输出）

`specs/benchmark/check-refs-output.txt` 全文；汇总：

```
任务 63 个
语言               pass   fail  blocked  missing
------------------------------------------------
thesis              1      0        0       62
python             63      0        0        0
python-typed        0      0        0       63
go                 63      0        0        0
```

**怎么读这张表：**

- **`python` 与 `go` 各 63/63 通过**——这是任务集**本身**的验证：63 个任务的隐藏用例
  在两种互不相干的实现上都能判对，说明 `task.md` 的需求、`meta.json` 的契约和
  `hidden/cases.json` 的断言是自洽的、可判的。这是这一包最硬的证据。
- **`thesis` 1/63**：只有 `wc-lines` 一份是我手写并**逐条通过判分器**的
  （`judge.py` 报 `status: pass`，8/8 用例）。它的作用是证明**thesis 那条路是通的**：
  `adapters/thesis.py` 能把一份实现摆成包、`thesis build` 出可执行文件、喂 stdin 判分。
  **其余 62 个任务没有写 thesis 参考实现**，不是写不出来，是没写（见下）。
- **`python-typed` 0/63**：没写。

### 4.1 那 62 个为什么没写（如实记录）

前几轮的实现方式是一条错路：把公共逻辑切成「片段」（`specs/benchmark/thesis-src/fragments/`），
再用 `pack_thesis_refs.py` 按任务拼装成 `solution.ths`。**拼装出来的文件是坏的**——
第一批 `check_refs.py` 跑出来是 `0 pass / 57 fail`，报错是「字符串不能跨行」，
打开文件能看到 `wc-lines` 的 `solution.ths` 里装的是**JSON 解析器的片段**。
也就是说那 57 份是**垃圾，不是参考实现**。发现之后我把整个 `reference/thesis/` 删掉了
（宁可没有，也不留一堆看起来有、其实是错的参考实现），只留手写并验证过的那一份。

**手写一份要多久**：`wc-lines` 从写、`check`、改到判分器 8/8 通过，约 20 分钟。
其中撞到两个真实的语言约束，值得记下来：

1. **`in` 是关键字**（`for x in xs`），不能做形参名——第一版写 `fn walk(in: Console, …)`
   直接是语法错（「这里应该是 IDENT，但读到了关键字 in」）。
2. **更新操作只能出现在语句位置**（1.8 的 `T0459`）：`list_append(acc, v)` / `set_add(s, v)`
   不能当实参传给递归调用。所以「递归 + 累加器」这种最常见的写法学不出来，
   必须改成 `let` + `while` + 赋值。这是**已知的语义决定**（ROADMAP §2 裁决表），
   不是 bug；但它让「一份参考实现」比在 Python 里贵。

按每个 15–20 分钟算，62 个是 15–20 小时的活。**这一包没有把它当交付物**——
3.5 的验收原文要的是设计、任务集和判分规则，不是参考实现。参考实现只是用来
验证任务集和流水线的**手段**，而这个手段已经由 python/go 两侧 126 次通过完成了。

## 5. 流水线的实测

- `judge.py --task tasks/wc-lines --lang thesis --impl reference/thesis/wc-lines --json`
  → `status: pass`，**8/8** 用例，`compile_sec 0.41`、`run_sec 0.50`。
- `check_refs.py` 跑完全部 63 任务 × 4 语言，**270.7 秒**。
- `run_benchmark.py` 的离线桩路径（`agent_stub.py`）能把流水线走完并产出
  `results.jsonl` + 带置信区间的 `summary.json`（selftest 覆盖）。

## 6. **没有做的**（3.6 要补的）

1. **一次真模型实验都没有跑。** 没有 API key，也没有申请。所以：
   `pass@1`、`rounds_to_pass`、人审正确率、人审用时——**四个指标一个数字都没有**。
   这条是这一包最大的空缺，也是 ROADMAP 阶段 3 出口（「公开一个数字」）真正缺的东西。
2. **人审数据没有**：协议与「被注入缺陷的实现」生成器在 `harness/` 里，
   但没有真人审过，所以正确率与用时都没有实测。
3. **3.2 的冷启动实验**没有跑（同样是「要外部模型」）。
4. `python-typed` 参考实现 0 份。
5. thesis 参考实现 1 份（§4.1）。

**3.6 要补的、以及补的时候用什么接口**：

- 真模型接进 `run_benchmark.py --agent-cmd "<命令模板>"`，模板拿 `{prompt_file}` / `{workdir}`；
  `agent_stub.py` 就是同一形状的离线版，接真模型只换这一个脚本。
- 人审：`harness/human_review/` 的生成器造题、`review.csv` 记正确率与用时。
- 补齐 `python-typed` 与 thesis 参考实现（前者机械，后者按 §4.1 的单价算）。

## 7. 结论

3.5 要求「先写下来、公开，再跑」。**写下来与公开这两件事做完了**：
设计、阈值、63 个任务、判分器、统计、冻结 tag 都在仓库里，任何人照着 README
能在一天内把机器跑起来（测试标准②），阈值是机器可读的、与 `stats.py` 逐键一致（③）。

**「跑」没有做**，所以阶段 3 的出口仍然没过——这是事实，不改写。
