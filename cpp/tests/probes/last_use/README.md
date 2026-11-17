# 2.10 last-use 探针

这些探针是 [specs/last-use-design.md](../../../specs/last-use-design.md) 的证据来源。
设计稿里每个「实测」数字和每个 UAF 地址都出自这里，所以它们进版本库，
而不是留在某个临时目录里。

## 为什么要 ASan

引用计数探针只能证明「计数对不对」，证明不了「有没有提前释放」。
设计稿 §5.1 的结论——转移是三元组 `(调用方实参, 被调方形参, 出让方槽)`，
少改一个就 UAF——只有 ASan 能钉死。所以下面全部带 `-fsanitize=address`。

## 编译

从 `cpp/` 目录（注意 `-Iruntime`，探针 include 的是真实 runtime 头文件）：

```sh
g++ -std=c++20 -O1 -g -fsanitize=address -Iruntime \
    tests/probes/last_use/lu_chain.cpp \
    runtime/memory.cpp runtime/collections.cpp runtime/trap.cpp \
    runtime/text.cpp runtime/text_ops.cpp runtime/bytes.cpp \
    runtime/list_ops.cpp runtime/float.cpp runtime/capability.cpp \
    runtime/test_report.cpp \
    -o /tmp/lu_chain
```

把 `lu_chain.cpp` 换成别的探针即可。**不要**用 `-O2`：`-O1` 是设计稿所有
数字的测量条件，换优化级别会让 `thesis_collection_copy_count()` 的读数和
ASan 报告的行号都变。

## 每个探针证明什么

| 探针 | 证明 | 期望输出 |
|---|---|---|
| `lu_bench` | 现状（A）与「两处都转移」（D）的拷贝次数差 | A: `refs=3`、均摊 `1.00`；C: `refs=1`、拷贝 `0` |
| `lu_chain` | **只改一处完全无效**。三帧链（`array_items ↔ array_separator`）上 A/B/C 三种改法 | A/B/C 均 `refs=2–3`、均摊 `1.00`；**只有 D** 是 `refs=1`、拷贝 `0` |
| `lu_chain2` | 转移后调用方槽**必须**标记 moved-out | 场景 1（`movedOut=true`）干净收尾 `live=0`；场景 2（`false`）**ASan heap-use-after-free @`0x5030000000a8`** |
| `lu_sound` | 最朴素的「跳过 retain」为什么错 | ASan UAF（`aliasCase` → `0x508000000020`；`growCase` → UAF） |
| `lu_sound2` | 同上，第二组形状 | ASan UAF |
| `lu_sound3` | `growList` 两个分支各自都是 UAF 源 | 分支 1（unique-fit，release 后读）→ **UAF @`0x508000000028`**；分支 2（增长路径，`growList` 内 `release(owned)`）→ **UAF @`0x503000000078`** |
| `lu_sound4` | **只改被调方**（`take()` 跳过 retain）而调用方保持认领+释放 | **UAF @`0x508000000028`** |
| `lu_replay` | 完整复刻 `json.ths` 的追加链 | 见文件内注释 |

`lu_chain2` 的退出码是 **0**：ASan 报完 UAF 后探针自己把场景 2 跳过了。
判定要看 stderr 里有没有 `ERROR: AddressSanitizer: heap-use-after-free`，
不能看退出码。

## 这些探针不改真实 runtime

早期版本曾把 `runtime/` 的副本（含临时补丁）放在一个 `.luprobe/` 目录里。
现在不需要了：`runtime/memory.cpp` 补了 `<cstring>`、`runtime/trap.cpp` 改用
不带限定的 `setjmp`/`longjmp`（ROADMAP 2.9 的两条 Linux 阻塞项），
真实 runtime 本身就能在 Linux 上编译，探针直接链接它。
