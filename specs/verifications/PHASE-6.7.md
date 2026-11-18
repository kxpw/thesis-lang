# 工作包 6.7：录制重放

状态：**完成（2026-11-19）**，v1 覆盖 **`Fs` 六种操作 + `Console.read_line`**。
HTTP 磁带与交错种子按设计稿 §8/§9 **只写边界**，分别依赖 6.2 的 `Net` 与 6.1 的确定性
调度器。设计稿 [record-replay-design.md](../record-replay-design.md) 先于实现合入。

## 范围

ROADMAP-DETAIL §6.7 的标准是「录一次真实的 HTTP 交互，作为 example 的输入重放，
结果确定；换种子遍历任务的交错顺序，能重现一个已知的顺序相关错误」。本包落地的是
这条标准里**与具体能力无关的地基**：外部输入按发生顺序录成磁带，example 按原顺序
取答案。`Net` 还不存在（6.2），调度器也还没有「按种子推进」的接口（6.1），所以
HTTP 与种子只定磁带形状，不预造假实现。

验收口径与证据：

| # | 口径 | 怎么算过 | 证据 |
|---|---|---|---|
| ① | **录一次真实交互** | `THESIS_RECORD=<路径> thesis run` 之后，磁带按发生顺序记下真实答案 | §2.2 六种 `Fs` 操作的真实磁带 |
| ② | **重放结果确定、逐字节一致** | 同一条磁带被 `replay_fs` / `replay_console` 按序取答案；删掉真实文件仍通过；同一例子两次运行输出逐字节相同 | §2.3、§2.4 |
| ③ | **磁带格式** | `format` / `version` / `calls[].cap/op/args/result` 全量校验；不认识的 `version`、已知 cap 里不认识的 `op` 都拒绝（T0672） | 设计稿 §2/§7；§3 夹具 |
| ④ | **三档能力轴** | `null`（真）/ `fake_*` 句柄（假）/ `replay_*` 句柄（录放）走同一套运行期原语；录制**只**发生在真档 | §4 |
| ⑤ | **失败是陷阱，不静默** | 错序 T0670、缺项 T0671、坏磁带 T0672；都不折进 `Result<…, IoError>` | §4、`record_replay` 测试 |
| ⑥ | **夹具可复现** | 仓内磁带能由一次真实运行重新生成；7 条与重录结果**逐字节相同** | §3 |

## 1. 落地的东西

| 文件 | 作用 |
|---|---|
| `cpp/runtime/tape.h/.cpp`（新） | v1 磁带格式：最小 JSON 读写、校验、原子整份重写、`THESIS_RECORD` 录制器 |
| `cpp/runtime/capability.cpp/.h` | 句柄头（魔数 + 种类）；`replay_fs` / `replay_console`；每个 `fs_*` 与 `read_line` 第一行分派真 / 假 / 录放 |
| `cpp/src/thesis/{types.h,types_call.cpp,imports.cpp,emit_calls.cpp,jit.cpp}` | 两个构造器的类型、能力规则（它们是 I/O）、BIF 名字与 JIT 符号 |
| `cpp/tests/record_replay.cpp`（新）+ `CMakeLists.txt` | 端到端测试：真实录制 → 重放；T0670/T0671/T0672；仓内夹具 |
| `examples/record_replay.ths`（新） | 10 条 example：读、缺失、写读往返、列目录、存在、Console 两行/EOF、混合磁带跳过 |
| `cpp/fixtures/tapes/*.json`（新，8 条） | 录制/重放夹具；见 §3 |
| `docs/stdlib/builtins.json/.md` | 两个构造器进「显式排除」表（参数是磁盘文件，不能像 `fake_*` 那样在文档里合成） |

## 2. 实测

### 2.1 构建与测试目标

```
ninja -C build            → 94/94 目标链接成功（MSVC 19.x + LLVM 23.1.5）
ctest -R record_replay    → Passed 7.40 sec
```

### 2.2 真实录制：六种 `Fs` 操作

一个真实程序按固定顺序调用六种操作，工作目录里只有 `notes.txt`（内容 `a\nb\nc\n`）：

```
THESIS_RECORD=tape.json thesis run record.ths
```

写出的磁带（真实输出，节选）：

```json
{
  "format": "thesis-tape",
  "version": 1,
  "calls": [
    {"cap": "Fs", "op": "fs_read", "args": ["notes.txt"], "result": {"status": "ok", "text": "a\nb\nc\n"}},
    {"cap": "Fs", "op": "fs_read_bytes", "args": ["notes.txt"], "result": {"status": "ok", "bytes": "610a620a630a"}},
    {"cap": "Fs", "op": "fs_write", "args": ["out.txt", "hi"], "result": {"status": "ok"}},
    {"cap": "Fs", "op": "fs_append", "args": ["out.txt", "!"], "result": {"status": "ok"}},
    {"cap": "Fs", "op": "fs_list", "args": ["."], "result": {"status": "ok", "items": ["notes.txt", "out.txt", "record.ths", "replay.ths", "tape.json"]}},
    {"cap": "Fs", "op": "fs_exists", "args": ["notes.txt"], "result": {"status": "ok", "value": true}}
  ]
}
```

三件事被这份磁带钉住：

- **顺序**就是调用发生的顺序，不是源码位置；
- **写操作连内容一起记**（`fs_write` / `fs_append` 的第二个 `args`）；
- `fs_list` 记的是**那一次真实目录**的字节序结果——连录制过程中新出现的
  `tape.json` / `record.ths` / `replay.ths` 都在里面，不是手写的固定列表。

### 2.3 重放不碰磁盘

同一条磁带交给 example：

```
thesis test replay.ths
  fn all_ops
    ok    all_ops(replay_fs("tape.json")) => Ok(())
1 个例子通过
```

然后**删掉真实文件** `notes.txt` 与 `out.txt` 再跑一次，仍然 `Ok(())`。这证明答案
全部来自磁带：重放路径只在构造时读磁带，之后的 `fs_read` / `fs_write` 不落盘。

### 2.4 两次重放逐字节一致

```
thesis test ../examples/record_replay.ths > replay1.txt
thesis test ../examples/record_replay.ths > replay2.txt
cmp replay1.txt replay2.txt   → 相同
1035 个例子通过（含 record_replay.ths 的 10 条）
```

`thesis test examples` 从基线的 1025 条增加到 **1035 条**，新增的 10 条全部来自
`examples/record_replay.ths`，全部通过。

### 2.5 全量 ctest

| 项 | 结果 |
|---|---|
| `ctest`（38 个目标） | **38/38 通过**，187.97 秒 |
| `record_replay` | 通过（全量里 2.70 秒；单跑 7.40 秒） |
| `docs_blocks` | 通过（新增设计稿只有 ````thesis-sketch```` 块，不参与 `check`） |
| `formatter` | 通过（`examples/record_replay.ths` 已格式化） |

**一次环境偶发**：全量首跑时 `docs_blocks` 报共享临时目录
（`%TEMP%/thesis-docs-blocks`）里的块文件消失；二跑时 `modules` 报
「trait repeated aliases share impl identity」，而 `modules` 单跑与第三次全量都通过。
两次都发生在**同时另跑 `thesis` 进程**的窗口里（本包验收时手动跑录制/重放），
单跑与无并发的全量均绿。源码差异只涉及 `capability` / `tape` / 字符串内建，未触碰
模块与 trait 逻辑；判断为测试共享临时资源在并发下的偶发，不是本包引入的回归。

## 3. 夹具：从真实录制生成

`cpp/fixtures/tapes/` 的八条夹具由真实运行生成，而不是手抄答案：

| 夹具 | 真实交互 | 验证 |
|---|---|---|
| `fs-read.json` | `fs_read("notes.txt")`，文件内容 `a\nb\nc\n` | 重录后与仓内**逐字节相同** |
| `fs-missing.json` | `fs_read("missing.txt")` → NotFound | 同上 |
| `fs-roundtrip.json` | `fs_write("out.txt","hello")` 后 `fs_read("out.txt")` | 同上 |
| `fs-list.json` | 含 `a.txt`、`b.txt` 的目录 `sub` | 同上 |
| `fs-exists.json` | `fs_exists("here.txt")` → true | 同上 |
| `console-two.json` | 管道输入两行 `第一行` / `第二行` | 同上 |
| `console-eof.json` | 管道输入一行 `只有一行`，第二次读是 EOF | 同上（EOF 记成 `{"status":"eof"}`） |
| `mixed.json` | `Fs` 读 `mixed.txt` → `Console` 读 `混` → EOF | Fs/Console 部分是真实录制 |

`mixed.json` 是唯一带手写成分的夹具：第一条 `{"cap":"Net",…}` 是**未来 cap 的占位**
（v1 没有 `Net`，录不出来），外加一个 `note` 字段。两者都对应设计稿 §7 的兼容项：
读的一方忽略不认识的顶层键，重放句柄跳过不属于自己的 `cap`。这条夹具因此同时
钉住「跳过未知 cap」和「跳过别的已知 cap」。

重新生成的方法（设计稿 §3）：在目标工作目录里跑

```
THESIS_RECORD=cpp/fixtures/tapes/<名字>.json thesis run <录制程序>.ths
```

七个非混合夹具与提交内容 `cmp` 逐字节相同；`mixed.json` 的真实部分重录后再补
第一条 `Net` 占位与 `note`。

## 4. 三档能力轴与失败语义

同一套运行期原语，分派点在每个 `fs_*` / `read_line` 的第一行：

| 档 | 能力值 | 数据来源 | 录制 | 谁用 |
|---|---|---|---|---|
| 真 | `null` | 操作系统 | **是**（`THESIS_RECORD`） | `thesis run` |
| 假 | `fake_fs()` / `fake_console_input(…)` 句柄 | 源码里手写 | 否 | example |
| 录/放 | `replay_fs(磁带)` / `replay_console(磁带)` 句柄 | 一次真实运行的记录 | 否（不碰磁盘） | example、回归 |

- 假与重放共用「非 null = 假」通道，靠句柄头部的魔数 + 种类区分（运行期内部布局，
  不进 ABI）。
- **只有真档录**：录一个 example 时不会把假数据写进磁带，磁带保持「一次真实交互」。
- **每条构造都从第一条开始**：`examples/record_replay.ths` 里 `two_lines` 与
  `first_line` 共用 `console-two.json`，各自从空游标开始，互不干扰。
- 重放钉的是**用到的**输入：程序提前分支、少消费尾部条目是合法的；只有「要取却
  没有」才是 T0671。

失败语义（`thesis test` 逐例重跑接住陷阱，报告成例子失败；直接运行时是 1.12 的
退出码 70）：

| 码 | 名字 | 触发 | 实测消息 |
|---|---|---|---|
| `T0670` | 磁带重放失配 | 下一条的 `op`/`args` 与实际调用不同 | 见下 |
| `T0671` | 磁带缺项 | 这个 cap 的条目已经用完 | 测试断言「第 2 次调用」出现在消息里 |
| `T0672` | 磁带不可用 | 读不了、`format`/`version` 不认识、结构不合法 | 测试用四种坏磁带各触发一次 |

真实 T0670（把 `fs_read("notes.txt")` 的磁带拿去读 `other.txt`）：

```
thesis: 磁带重放失配（T0670）：第 1 次调用期望 fs_read("notes.txt")，实际 fs_read("other.txt")；磁带 cpp/fixtures/tapes/fs-read.json；改法：按记录的顺序/参数改调用，或重新录制
  位置 运行时内部
```

这三个码是**运行期夹具诊断**，不进 `codes.h` 的码表（那张表要求「每条码都有可被
`check` 拒绝的源程序」；磁带坏了不是源程序的问题），和编译期诊断一样只增不改。

## 5. 未覆盖项

| 项 | 现状 | 依赖 |
|---|---|---|
| **HTTP 磁带** | 设计稿 §8 只定形状：`"cap": "Net"`、`args` 记完整请求、`result` 记状态码/头/body 的十六进制、重放不联网 | 6.2 的 `Net` 运行期原语 |
| **交错种子** | 设计稿 §9 只定边界：磁带固定外部输入顺序，种子固定任务推进顺序；开关形状预留 `THESIS_SEED=<整数>` | 6.1 的确定性调度器 |
| **输出侧** | `println` / `eprintln` 不录；`replay_console` 对输出和假 `Console` 一样**静默**，只提供「同样的输入」 | 设计稿 §4 |
| **跨平台** | 只在 Windows 实跑；磁带格式本身是纯字节（UTF-8 + 十六进制），路径要求可移植的相对路径 | 本机没有 Linux/macOS runner |
| **并发录制** | 录制器有互斥锁，但**跨线程的调用顺序**取决于调度；v1 的确定性磁带是单线程录制 | 6.1 的调度器 |

## 6. 遗留风险

- **`mixed.json` 有一条手写的 `Net` 占位**。真实录制只能产生 Fs/Console 部分；
  若 6.2 改了 `Net` 条目的形状，这条夹具要跟着改，但它只用于「跳过未知 cap」，
  不解析 `Net` 的内容。
- **磁带跨机器可用性的前提是路径本身可移植**。磁带上记的是调用方给的字符串
  （相对当前工作目录），没有做绝对路径归一化；仓内夹具写成
  `fixtures/tapes/…`，ctest 工作目录是 `cpp/`。换工作目录跑同一条磁带会 T0670，
  这正是「期望 vs 实际」要提示的。
- **`fs_exists` 的 `error` 形状**：磁带校验允许任意 `Fs` 条目写 `status: "error"`，
  而 `fs_exists` 的真实实现从不失败；若手写一条 `fs_exists` + `error`，重放会返回
  `false`（`value` 默认 0）而不是陷阱。真实录制不会生成这种条目，v1 不为它单加
  格式规则；重录一次即可消除。
- **写操作的可见效果**：重放不落盘，`fs_write` / `fs_append` 的「成功」只来自磁带；
  想断言写进去的内容，需要磁带里后面跟着一条对应的 `fs_read`（`fs-roundtrip.json`
  就是这个形状）。
- **录制失败静默降级**：磁带写不进去时录制停止，不影响程序结果（设计稿 §2）。
  这是有意的取舍——录制是开发工具；代价是「以为录上了其实没录」只能靠检查文件。
