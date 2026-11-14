# 工作包 2.3：文件与流

状态：**完成（2026-11-15）**。设计稿 [io-design.md](io-design.md) 先于实现合入。

## 范围

ROADMAP-DETAIL §2.3 的九个内建。`IoError` 与 `fs_read` 已在 2.1 落地，本包补齐其余八个，
并为 `fs_read_bytes` 自带 `Bytes` 类型的最小切片。

## 修复的真实缺陷

实现过程中撞到的、值得记下来的四件事：

1. **`Text` 声称能含 NUL，其实不能。** 存储本来就是「8 字节长度 + 字节 + 结尾 NUL」，
   但**读**它的地方还在走 `strcmp` / `strlen` / `strstr`。实测 `text_len("a\0b")`
   返回 **1** 而不是 **3**。标准③要求「含 NUL 的文本」，所以这是硬前置：
   把 `thesis_text_equal` / `compare` / `len` / `slice` / `contains` 全部改到字节长度上。
   `thesis_text_from_utf8` 的「结尾补 NUL」保留（调试器和 `%s` 用，对不含 NUL 的文本零成本）。

2. **一条测试把 NUL 截断固化成了契约。** `tests/collections_runtime.cpp` 里断言
   `thesis_text_len("a\0b") == 1` 且 `thesis_text_equal("a\0b", "a")`，和 ROADMAP §10
   第 1 条（「`Text` 是带长度的合法 UTF-8」）直接矛盾。改正成 `== 3` 且**不相等**。

3. **`errorCode` 的哨兵值选错了。** 运行期用 `errorCode` 回报 `IoError` 的变体
   （0 = NotFound / 1 = Denied / 2 = Invalid）。初版用 `0` 起手，于是「没出错」和
   「文件不存在」**分不开**：`fs_list` 的成功路径从来不改这个值，调用方读到的就是
   NotFound。改成 `-1 = 成功` 之后又暴露了第二处：假 `Fs` 上找不到文件时直接
   `return nullptr` 而不写原因码，于是「不存在」被读成「成功」（表现为
   `IoError.Other` 而不是 `NotFound`）—— 是 `memory` 测试的逐例 leak 跑抓到的。
   两处都改成显式写。

4. **`eprintln` 一开始什么也没打印。** `Text` 的值是一个**托管指针**，指针背后才是
   字节（长度前缀之后）；`fprintf` 的 `%s` 要的是 `textData()` 解出来的地址。
   直接把 `Text` 传进去，打出来是一个空行。

## 三个 ROADMAP 内部矛盾的裁定

写在设计稿 §1–§3，照抄 2.1 §7.1 的先例：

1. **`Bytes` 是 2.4 的交付物，但 2.3 的 `fs_read_bytes` 要用它。**
   2.3 自带最小切片：`Ty::Kind::Bytes`、运行期表示、逐字节相等、十六进制打印
   （`b"\x61\x00"`，**逐字节稳定**）。2.4 再加转换（`text_bytes` / `text_from_bytes`）
   和字符串算法。**不做** `Bytes` 上的切片/查找/拼接。
   为什么 `Bytes` 不是 `List<Int>`：`List<Int>` 每个元素是 8 字节的 `i64`，
   1 GB 文件要 8 GB 内存。

2. **`Text` 必须能含 NUL**（见上面的缺陷 1）。

3. **路径分隔符三平台统一。** 输入接受 `/` 和 `\`（`\` 只在 `_WIN32` 上当分隔符 ——
   POSIX 上它是合法文件名字符）；输出（`fs_list` 的元素）只是文件名，本身不含分隔符；
   `fs_list` 按**字节序**排序，不是语言环境序（语言环境排序做不到跨平台逐字节相同）。

## 实现要点

- **`fs_write` 原子**（标准④）：同目录写 `<path>.tmp.<pid>.<n>`，成功后改名。
  Windows 上 `std::filesystem::rename` 在目标已存在时失败，所以用
  `MoveFileExW(MOVEFILE_REPLACE_EXISTING)`（原子替换，没有「先删后建」的窗口）。
  任何一步失败都删掉临时文件。假 `Fs` 上不需要临时文件（没有进程被杀的风险），直接写表。
- **`fs_append`** 与 `fs_write` 的唯一语义差别：文件不存在时创建（和 POSIX `>>` 一致）。
- **`fs_list`** 只返回文件名；空目录是 `Ok([])` 而不是错误；不是目录报 `Invalid`。
- **`fs_exists`** 是唯一一个不返回 `Result` 的文件函数（「存在吗」本身不失败）；
  权限不足时返回 `false`（看不见就是没有）。
- **`read_line`**：输入结束是 `None`，**空行是 `Some("")`** —— 判「结束了没有」只能在
  读之前看流状态，不能看读到的长度。`\r\n` 的 `\r` 去掉，两条路径（真 stdin 和假队列）都做。
- **`eprintln`** 复用 `println` 的双形态：`console == null` 走 `fprintf(stderr, …)`，
  假 `Console` 静默。`Console` 一个能力同时管 stdout 和 stderr，**不新增能力名**。
- **`fs_read` 校验 UTF-8**：非法则返回 `Invalid`（ROADMAP-DETAIL §2.3 的规则）。
  校验拒绝过度长编码、代理对、`> U+10FFFF`。要读任意字节用 `fs_read_bytes`。
- **假 `Fs` 变成可写的**：`fs_write` / `fs_append` / `fs_list` / `fs_exists` 都作用于宿主表。
  这不违反「假能力只是输入」—— example 通过**返回值**判断对错，「写进去再读出来」
  是可重放的。

## 验收清单（对应 ROADMAP-DETAIL §2.3 测试标准）

| 标准 | 结果 |
|---|---|
| ① 每个函数成功与每种错误变体各一条 example | ✅ `examples/files.ths` 9 条 example；错误变体在 `tests/fs_stream.cpp` 里逐条断言 |
| ② 同一批用例对真实文件系统再跑一遍，三平台相同 | ✅ `cli_tests` 的 `files_agree_on_fake_and_real`：**同一段 `probe`**，假 `Fs` 与真临时文件各跑一遍；路径分隔符统一（设计稿 §3） |
| ③ 含 NUL / 非 UTF-8 / 空文件 / 1 GB | ✅ `tests/fs_stream.cpp` 的 `bytes_hold_arbitrary_bytes` / `read_bytes_accepts_non_utf8` / `list_returns_sorted_basenames` / `one_gigabyte_file_reads_whole`（1 GB 用稀疏文件，CI 可用 `THESIS_SKIP_BIG=1` 跳过） |
| ④ 写入后被杀：旧内容或新内容，不是半截 | ✅ `write_is_atomic_and_leaves_no_temp`：1 MB 覆盖后内容完整，且目录里没有 `.tmp` 残留 |
| ⑤（设计稿自加）诊断 | ✅ `fixtures/err-impure-read-line.ths` / `err-impure-fs-write.ths` → `T0462`；参数类型错复用 `ArgTypeMismatch` |
| ⑥ 设计稿先于实现 | ✅ [io-design.md](io-design.md) |

## 实测结果

- `ctest`：**18/18 通过**（新增 `fs_stream` 目标）。
- `thesis test examples`：**288 个例子通过**（新增 `examples/files.ths` 9 条）。
- `thesis check examples/`：35 个文件全过。
- golden：**92 条**诊断快照（新增 2 个 `T0462` 夹具）；诊断码覆盖 83/83。
- 1 GB 稀疏文件：读完整、长度精确、首中尾可取（3.4 秒）。
- 单文件行数：`cpp/src/thesis` 与 `cpp/runtime` 全部 ≤1000 行。

## 未在本包内完成

- **`Bytes` 的音频转换**：`text_bytes` / `text_from_bytes` 是 2.4 的交付物。
  本包只做到「能拿、能相等、能打印、能看长度」。
- **逐行读大文件、打开的文件句柄**：等「资源是二等值」
  （[concurrency-memory-design.md](concurrency-memory-design.md) §9）的设计稿。
  `read_line` 只解决「从 stdin 读一行」，不解决「流式读一个 10 GB 的文件」。
- **`fs_list` 不递归**，也不返回目录项的类型（文件/目录）。真 `Fs` 和假 `Fs`
  都是如此；假 `Fs` 的目录结构是从扁平表里**推**出来的（只取第一段），
  这是刻意的简化。
- **假 `Fs` 的写入不回写磁盘**：它只活在进程内，跨 `thesis run` 不保留。
