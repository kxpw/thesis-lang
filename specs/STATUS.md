# 阶段 3–7 状态总览

> 2026-11-19。这份文件把 [ROADMAP.md](../ROADMAP.md) §3 里 **3.x–7.x 每个工作包**的状态
> 汇到一处，每条都指到它的验收记录。**ROADMAP 仍是顺序与出口的权威**；这一页只回答
> 「哪一条做完了、做到什么程度、没做完的是什么」。
>
> 主分支实测（2026-11-19，HTTP 客户端 / TLS / M:N 调度器合入后）：`ctest` **51/51**（379.89 s）·
> `thesis test examples` **1720 条**（在 `cpp/` 下跑；`record_replay.ths` 的磁带路径相对工作目录）·
> `thesis run examples/main.ths` **75–88 ms**（基线 3.96 s）。

## 一眼看完

| 阶段 | 工作包完成 | 出口 |
|---|---|---|
| 3 验证卖点 | 5/6（3.5 设计完成、**无模型数字**） | **未过**——「公开一个数字」需要真跑模型 |
| 4 生态 | 4/6 完成 + 1 部分（4.5） | **未过**——出口是「有外人发布了一个包」 |
| 5 1.0 | **5/5 完成（5.1–5.5）** | **已过（2026-11-29）**——出口三条逐条成立：① 阶段 2 的三个工具（355/451/516 行）不改一行，三平台 CTest `tool_*` 全绿；② `LANGUAGE.md` 正文不含未实现写法（§3.5.13 只列「还没做」并各自带诊断码）；③ ROADMAP §10 十二条各有决定（`freeze-decisions.md` §1–§12）。版本号 `1.0.0`，`CHANGELOG.md` 已建 |
| 6 网络服务 | 5/8 完成 + 3 部分（6.1、6.3、6.6） | **未过**——出口要注册表服务端外部运行 90 天 |
| 7 脚本与数据 | **6/6** | **未过**——出口要外部人实测与采用 |

## 阶段 3：验证卖点

| # | 工作包 | 状态 | 证据 / 缺口 |
|---|---|---|---|
| 3.1 | 机器接口 | ✅ 完成 | `docs/schema/` 两份 schema + 两道 CI 门（本会话之前完成） |
| 3.2 | 一页说明 | ✅ 完成 | [docs/AGENT-ONE-PAGER.md](../docs/AGENT-ONE-PAGER.md)，2199 词元（上限 4000）；**冷启动实验未跑**（要外部模型） |
| 3.3 | 语言服务器 | ✅ 代码完成 | 独立 `thesis-lsp --stdio`，四项功能实测；**§7 第 1 条「在装好的 VS Code 里点一遍」需要人** |
| 3.4 | 格式化器 | ✅ 完成 | 25723 项检查 + 「examples 全部已格式化」的 CI 把关点 |
| 3.5 | 基准设计 | ⚠️ **设计完成、没有数字** | [设计稿](benchmark-design.md) 含**先写死的判定阈值**（更好 = 配对差值 95% 区间下界 > +5.0 个百分点且修复轮中位数 > 0；没有差别 = 区间跨 0 且宽度 ≤ 10；更差 = 上界 < −5；bootstrap 10000 次、种子 20261118、`n_pairs < 200` 一律 inconclusive）；**63 个任务** + 判分器 + 离线桩流水线 + tag `bench-3.5-freeze`。[验收](verifications/PHASE-3.5.md)。**缺口**：没有 API key，**四个指标一个数字都没有**；thesis 参考实现 **1/63**（python/go 各 63/63 验证了任务集本身） |
| 3.6 | 跑并公开 | ❌ 未做 | 出口本身。接口已备好：`run_benchmark.py --agent-cmd "<模板>"`，`agent_stub.py` 是同一形状的离线版 |

## 阶段 4：生态

| # | 工作包 | 状态 | 证据 / 缺口 |
|---|---|---|---|
| 4.1 | 调 C 库 | ✅ 完成 | `extern fn` + `Foreign` 首参 + 跨界白名单 + 崩溃归属。[验收](verifications/PHASE-4.1.md)。**两处部分**：本机无系统 zlib，用同算法最小实现 + zlib 官方向量；MSVC 无 gcc ASan，只覆盖 **C 侧** |
| 4.2 | 包管理 | ✅ 完成 | `thesis.toml` / `thesis.lock` / 规范化内容哈希 + `add` / `fetch` / `api-diff` / `docs`。[验收](verifications/PHASE-4.2.md)。**缺口**：注册表索引那一半按设计未做；「三平台逐字节相同」本机只验了规范化口径 |
| 4.3 | 解冻 trait | ✅ 完成 | LANGUAGE.md §3.5.4 正式条目（本会话之前完成） |
| 4.4 | 并发设计稿 | ✅ 完成（设计） | [specs/concurrency-syntax-design.md](concurrency-syntax-design.md)；**实现归 6.1** |
| 4.5 | 标准库第二层 | ⚠️ **部分** | 子进程（`Process` + `run_process`）与时间（`now_*` / `sleep_seconds` / `format_time`）可用；**HTTP 客户端已由 6.2 补上**（明文 + `https`，见 6.2 行）。[验收](verifications/PHASE-4.5.md)。**正则未实现**（本机无 RE2 / PCRE），只交付设计稿 §5 的接口与接入计划 |
| 4.6 | 调试 | ❌ 未做 | 1.12 留下的「调用栈第三行」仍空着。**派出去过两轮 agent，都因预算耗尽零产出** |

**出口**：有外人用它写出并发布了一个包 —— **未过**（需要外部用户）。

## 阶段 5：1.0

| # | 工作包 | 状态 | 证据 / 缺口 |
|---|---|---|---|
| 5.1 | 规格冻结 | ✅ 完成 | [验收](verifications/PHASE-5.1.md)。[compatibility.md](compatibility.md)（306 行 / 58 条）+ [reserved-words.md](reserved-words.md)（29 + 14 + 3，与 `lexer.cpp` 双向断言）+ [freeze-decisions.md](freeze-decisions.md)（§10 十二条）+ [regression-corpus/](regression-corpus/)（**47 份**，`ctest -R corpus`）。**边界**：条文打 `1.0` 标签才生效；语料只保证还编译 |
| 5.2 | 提案流程 | ✅ 完成 | [验收](verifications/PHASE-5.2.md)。[proposal-process.md](proposal-process.md)（触发条件指向 compatibility.md 的 I 清单）+ [TEMPLATE.md](proposals/TEMPLATE.md) + 真实提案 [0001](proposals/0001-move-keyword.md)（`move x`，**拒绝**） |
| 5.3 | 性能基线 | ✅ 完成 | [验收](verifications/PHASE-5.3.md)。**8 组**三语言同算法基准 + 首份基线 [baseline-2026-11-19.json](perf/baseline-2026-11-19.json) + [并排表](perf/README.md)；thesis 快于 Python 7 项，`map_set` **慢 2.76×**；5% 回归门 `--compare/--threshold/--explain`；`ir_scalar` 钉住纯标量 0 计数，2.10 给出 **0.00 次/追加**。**边界**：只在本机 Windows；同提交重测 17/24 项超 5%（三语言同向漂移） |
| 5.4 | 文档 | ✅ 完成 | [验收](verifications/PHASE-5.4.md)。教程 465 行 / 从 Python 352 行 / 从 Go 578 行；仓库 **92** 个 `thesis` 代码块全部过 L7（`docs_blocks`）。标准库：编译器枚举 **106** 个内建名 = **91** 条正文 + **15** 条显式排除，**106** 条 example 过 `check` 与 `test`；五个库页面由 `thesis docs` 从 `intent` + `example` 生成，`gen_stdlib_docs.py --check` 逐字节比对 6 个页面。**缺口**：官网例子搜索未做（没有站点）；按库页面只覆盖 json / tabular / matrix / traits / math；`fs_read_bytes` 的 example 因 `Result<Bytes, E>` 会让 `check` 段错误而用 `probe` 绕行；该缺陷已在合流时修掉（`0b08675`，emit_runtime 缺 `thesis_format_bytes` 声明 + JIT 符号 + 正夹具） |
| 5.5 | 供应链 | ✅ 完成 | [验收](verifications/PHASE-5.5.md)。`thesis audit [<包>] [--format=json]` 按包图列出签名里的能力；`thesis add` 升级同一 git 依赖时读旧版本能力，新增能力**提示不阻断**。**边界**：签名级上界；只读包入口；path 依赖无升级提示 |

## 阶段 6：网络服务

**5/8 完成（6.2 / 6.4 / 6.5 / 6.7 / 6.8），3 部分（6.1 / 6.3 / 6.6）。**
8 条工作包是并行分派、逐条合流的；每条验收记录都按证据类型标注（实测 / 脚本 / 设计）。
分派分支的合并清单、终点实测数字与排除理由见 [分支整合记录](verifications/BRANCH-INTEGRATION.md)。

| # | 工作包 | 状态 | 证据 / 缺口 |
|---|---|---|---|
| 6.1 | 并发 A 期 | ⚠️ **部分** | `spawn`/`join` 一对一线程、三态引用计数、`thesis_share` 标记、零原子路径、`T0475`–`T0477` 落地。[验收](verifications/PHASE-6.1.md)。**后续已合入**：M:N、有界通道及 `join_until`（可取消通道等待，不能保证取消其他阻塞操作）。**未做**：确定性调度器、TSan（MSVC 无）、mimalloc；五条标准里 ①原语级通过、②③⑤未做、④结构成立但出口断言未接 |
| 6.2 | 网络能力 | ✅ 完成 | 阻塞 IPv4 TCP 七个内建 + 四个假构造器 + `Listener`/`Connection` + 最小 HTTP/1.1（[examples/net-http.ths](../examples/net-http.ths)）；**HTTP 客户端** `http_get`/`http_post`（[examples/http-client.ths](../examples/http-client.ths)）；**TLS 客户端**由 Windows SChannel 补上，`https://` 走系统根证书校验（[验收](verifications/PHASE-6.2-TLS.md)）。**未实现**：HTTP/2 / 连接池 / TLS 服务端；TLS 与真套接字只有 Windows 实跑 |
| 6.3 | 高并发 B 期 | ⚠️ **Windows 核心实现，验收部分通过** | M:N Fiber、安全点、分批释放/JIT 域隔离、Windows IOCP 与 `thesis-http` 有界 HTTP/1.1 服务端。TCP 10 万挂起接收成功。HTTP 10k 连接稳态 p99 **4.98 ms（过 10 ms 门）**，服务端自身每请求均 4 µs；batch 口径的 449 ms 是突发排空、不是延迟。TCP+任务 commit **20.1 KiB/连接**（改进前 24.1）：16 KiB **提交**门被证明没有可行实现——Fiber 栈固定多提交 12 KiB `PAGE_GUARD` + 最小 4 KiB；自管栈原型虽能到 8.8 KiB，但要能安全跑任意代码必须留 16 KiB 量级的安全余量，结果一样。工作集 7.2 KiB 低于门。建议门槛改为「≤21 KiB 提交」或按常驻计（7.2 KiB 已过）。完整记录见 [B 期](verifications/PHASE-6.3-B.md) 与 [HTTP](verifications/PHASE-6.3-http.md)。**未做**：epoll/kqueue、语言级取消、显式永久冻结、HTTP/2/TLS 服务端 |
| 6.4 | 派生 | ✅ 完成 | `derive Eq, Show, Json`；`Eq` 与 `==` 同一 helper、`Show` 与报告同一渲染器、`Json.encode` 出确定字节，解码走 `json_decode::<T> -> Result<T, JsonDecodeError>`；只支持非泛型具名枚举。[验收](verifications/PHASE-6.4.md)。**Json 于 2026-11-28 落地** |
| 6.5 | 可观测 | ✅ 完成 | 64 帧线程局部帧表、`Err` 链快照、[log.ths](../examples/log.ths) + [error_context.ths](../examples/error_context.ths)；补齐 4.6 的调用栈第三行。[验收](verifications/PHASE-6.5.md)。**调试信息**：`-g` / `--debug` 与 `THESIS_DEBUG_INFO=1` 等价；lldb 已验收（2026-11-29）——`breakpoint set --file main.ths --line 9` 停在 `.ths` 行，`frame variable total` 读出 `42`。为支持后者补了 `DILocalVariable` + `dbg.declare`；缺 VS 侧确认 |
| 6.6 | 部署 | ⚠️ **部分** | `build --static` 实测（只依赖 `KERNEL32.dll`）+ 依赖审计 + WSL 交叉脚本。[验收](verifications/PHASE-6.6.md)。**容器只有脚本；Linux 产物测试阻塞**（WSL clang 19 ≠ 23） |
| 6.7 | 录制重放 | ✅ 完成 | `Fs` 六操作 + `Console.read_line` 磁带、`replay_fs`/`replay_console`、T0670–T0672、8 条夹具可逐字节重录。[验收](verifications/PHASE-6.7.md)。**HTTP 磁带与交错种子只写边界** |
| 6.8 | 增量编译 | ✅ 完成 | 按包模块/对象 + 两级缓存 + `build --stats` + `THESIS_CACHE=off`；增量与全量产物逐字节相同。[验收](verifications/PHASE-6.8.md)。**类型推断仍是整程序一次** |

**出口**：「注册表服务端用 thesis 写，对外连续运行 90 天，内存曲线是平的」——
**未过**：注册表服务端本身还没写，90 天外部运行也无法在本机验证。这一条不应被标成「完成」。

## 阶段 7：脚本与数据

| # | 工作包 | 状态 | 证据 / 缺口 |
|---|---|---|---|
| 7.1 | 秒开 | ✅ 完成 | 编译缓存 + 进程内 JIT。`thesis run` **75–88 ms**（基线 3.96 s）；2.9 五条预算 **5/5**（`test examples` 24.4 s → 0.97 s）。[验收](verifications/PHASE-7.1.md) |
| 7.2 | 单文件脚本 | ✅ 完成 | `#!dep` 脚本头（不加新语法、不加顶层语句）、`run --offline` / `scripts`、T0473/T0474。[验收](verifications/PHASE-7.2.md) |
| 7.3 | 交互 | ✅ 完成 | `thesis workbench`（只重跑受影响的 example）+ `thesis example add`；**延迟中位数 43.5 ms**（上限 200）。[验收](verifications/PHASE-7.3.md) |
| 7.4 | 数值 | ✅ 完成 | `Decimal` / `BigInt` / `FloatArray`；金融用例逐位一致。**矩阵只交付纯 thesis 参考实现，BLAS 未接**。[验收](verifications/PHASE-7.4.md) |
| 7.5 | 表格数据 | ✅ 完成 | 列式 `DataFrame` + CSV + 分组聚合；1 GB 对 Python **2.72×**（同一数量级）。**Parquet/Arrow 未实现**（本机无 Arrow，且 4.1 白名单装不下 `ArrowArray`）。[验收](verifications/PHASE-7.5.md) |
| 7.6 | 自动化 | ✅ 完成 | `path_match` + `Env` 真能力 + [tools/build.ths](../tools/build.ths)（**真跑通：121 秒编出 thesis.exe**）。**三个平台只有 Windows 实跑**。[验收](verifications/PHASE-7.6.md) |
| 7.7 | 与 Python 互通 | ⛔ 不做 | ROADMAP §2 已裁决 |

**出口**：①「没装过 thesis 的人从零到跑出结果不比 Python 长」②「有作者之外的人用它换掉了
一个在用的脚本」——**两条都未过**，都需要外部人。**工作包 6/6 完成 ≠ 出口完成。**

## 跨阶段的欠账（按来源列，不按阶段列）

| 欠账 | 引发它的是什么 | 归谁 |
|---|---|---|
| **6.1 的调度器与取消** | 本机没有确定性调度器/TSan；取消与通道只到设计 | 6.1 的剩余部分 |
| **6.3 的完整验收** | Windows IOCP 已实测；仍缺跨平台 I/O、任务取消、完整服务延迟和内存验收 | 6.3 的剩余部分 |
| **6.2 的 TLS / HTTP/2** | 本机没有 TLS 库，且 4.1 的白名单装不下 SSL 句柄 | 6.2 的剩余部分 |
| **6.6 的容器与 Linux 测试** | 本机无 Docker；WSL 的 clang 19 与 23 不同 | 远端 CI |
| **6.4 的 Json 实现** | 按设计留到编解码语义定稿后 | 6.4 的剩余部分 |
| **7.5 的 Parquet / Arrow** | 本机没有 Arrow；4.1 的跨界白名单装不下 `ArrowArray`（需要 C 侧中间层 + 句柄表） | 7.5 的剩余部分 |
| **7.4 的 BLAS** | 本机没有 BLAS；需要一个把 `FloatArray` 布局对上的适配层 | 7.4 的剩余部分 |
| **4.5 的 HTTP / 正则** | 本机没有 libcurl / RE2 / PCRE；HTTP 还要 `Net`（6.2） | 4.5 的剩余部分 |
| **4.1 的 zlib 与 ASan** | 本机没有系统 zlib；MSVC 没有 gcc ASan | 换一台机器就补上 |
| **7.6 / 4.2 的三平台** | 本机只有 Windows，也没有 CI runner | 远端 CI |
| **3.5 / 3.6 的数字** | 没有外部模型 API key | 3.6 |
| **5.3 的秒数噪声** | 同提交重测 17/24 项超 5%；三语言同向漂移说明是机器噪声，不是回归 | 远端 CI / 固定机器 |

## 怎么读「完成」

这份文件用三个词，含义固定：

- **✅ 完成**：工作包的验收标准逐条跑过，证据在链接的验收记录里；**没做到的部分在那一页里明确列为「没有做的」**。
- **⚠️ 部分**：做了一部分，另一部分有明确的技术原因（写在同一行的括号里）。
- **❌ 未做** / **⛔ 不做**：没开始 / 已裁决不做。

**阶段出口与工作包完成是两件事。** 阶段 7 工作包 6/6 完成，但出口要求的两件事
（外部人的实测时间、外部人的实际采用）不是代码能产出的东西，所以它仍然「未过」。
