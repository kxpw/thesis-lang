# 验收记录：流式文件 I/O（`FileReader` / `FileWriter`）

状态：**完成（2026-11-19）**。设计稿见 [stream-io-design.md](../stream-io-design.md)；
本页只写**实测**、**裁定**与**没做的**，不抄设计稿里的计划。

分支：`worktree-agent-general-purpose-b3586878`，基线 `70145a8`（`docs: 阶段 6 落账 …`）。
工作从上一轮 agent 的未提交补丁（`.qoder/first-salvage/2-stream-io-wip.patch`）续起。

## 1. 交付了什么

| 部件 | 内容 | 行数 |
|---|---|---|
| `cpp/runtime/capability.cpp` | 十个原语 + `thesis_fs_handle_path` + `thesis_fake_fs_put_bytes`；`FakeFs` 加 `dirs`，`fs_exists` / `fs_list` 同步认目录 | +382 |
| `cpp/runtime/capability.h` | 原语声明 + 原因码约定 | +51 |
| `cpp/src/thesis/emit_fs_stream.cpp`（新） | 十一个内建的 `Result` / `Option` / `FileStat` 组装 | 266 |
| `cpp/src/thesis/emit_calls.cpp` | 分派 + 原因码 2 → `Invalid` 的修正 | +21 |
| `cpp/src/thesis/types_call.cpp` | 十一个内建的签名与实参检查 | +150 |
| `cpp/src/thesis/parser.cpp` | `FileStat` 按需注入 | +42 |
| `cpp/src/thesis/{imports,types,ty,emit_internal,jit}.cpp/h` | 名字表、资源类型、能力表、JIT 符号表 | +60 |
| `cpp/tests/fs_stream.cpp` | 运行时契约 + 假 `Fs` 往返 + 64 MB 内存口径 | +302 |
| `examples/streams.ths`（新） | 20 条 example（全假 `Fs`）+ 真文件系统 `main` | 220 |
| `docs/stdlib/builtins.json` / `.md` | 11 条正文 + `fake_fs_bytes` 排除（+182 / +157 行） | — |
| `cpp/fixtures/err-file-resource-closure.ths` + golden | 文件句柄被闭包捕获 → `T0475` | +1 快照 |
| `specs/reserved-words.md` §5 | 内建类型名 19 → 21（`FileReader` / `FileWriter`） | +7 |

`codes.h` **没有**新码：资源逃逸复用 `T0475`，其余诊断复用既有码。

## 2. 实际命令与结果

全部从 `cpp/` 跑；构建前台、`CMAKE_BUILD_PARALLEL_LEVEL=2`。

```bash
export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
cd cpp && CMAKE_BUILD_PARALLEL_LEVEL=2 cmd //c build.cmd thesis fs_stream_tests
# → [92/92] Linking CXX executable bin\thesis.exe（冷构建，含 fs_stream_tests）
```

| 命令 | 结果 |
|---|---|
| `ctest --test-dir build -R "fs_stream\|jit\|golden\|diagnostics"` | **3/3 通过**，43.6 s。`-R` 实际匹配三条：`fs_stream`、`golden`、`memory_jit`——本仓库**没有**名为 `jit` 或 `diagnostics` 的 ctest 条目；诊断快照由 `golden` 覆盖（`tests/diagnostics.golden.json`，**103 条**） |
| 同上再加 `cli` | **4/4 通过**，77.2 s：`fs_stream` 6.27 s、`cli` 40.53 s、`golden` 26.28 s、`memory_jit` 4.05 s（复跑一次是 82.2 s / 7.04 / 32.67 / 24.96 / 16.32，随机器负载浮动） |
| `ctest --test-dir build -R stdlib_docs` | **1/1 通过**，13.8 s（冷跑）/ 1.2 s（复跑） |
| `ctest --test-dir build -R reserved_words` | **1/1 通过**，1.4 s（§5 21 个类型名双向一致） |
| `./build/bin/thesis.exe test ../examples/streams.ths` | **20 条通过**，0.127 s |
| `./build/bin/thesis.exe test ../examples` | **1109 条通过**，1.75 s |
| 同上，把 `streams.ths` 暂时移出后再跑 | **1089 条**（本 worktree 的基线；1091 是别的分支的快照）。1109 = 1089 + 20，无回归 |
| `./build/bin/thesis.exe test --leak-check ../examples/streams.ths` | **20 个例子，0 个不平衡** |
| `./build/bin/thesis.exe run ../examples/streams.ths`（JIT） | 退出码 0，0.217 s；真文件系统上写出 `streams-demo.txt` 并读回 `streams demo` / `second line` |
| `python tools/gen_stdlib_docs.py` → `--check` | 6 个文件，逐字节一致 |
| `stdlib_docs` 的覆盖门 | 编译器名单 **133 个 = 正文 109 + 排除 24**；**124 条**内建 example 全部通过 `check` 与 `test` |

## 3. 行为边界，逐条对着实测说

### 3.1 `fs_read_line` 的换行

`cpp/tests/fs_stream.cpp` 的 `stream_read_line_contract` 用真文件 `"one\r\n\nthree"`
（**末尾没有换行**）逐行读：

| 输入片段 | 断言 | 结果 |
|---|---|---|
| `one\r\n` | `Ok(Some("one"))`，`\r` 去掉 | 通过 |
| 空行（`\n\n` 之间） | `Ok(Some(""))`，`eof = 0` | 通过 |
| `three`（末尾无换行） | `Ok(Some("three"))` | 通过 |
| 读完之后 | `Ok(None)`，`eof = 1` | 通过 |

同一份语义在假 `Fs` 上重跑（`fake_fs_put_bytes` + `"line1\nline2"`）：第一行 `line1`，
剩下的 5 字节按块读出来。`examples/streams.ths` 的 `read_lines` 用
`"one\n\nthree\n"`（末尾**有**换行）钉住「末尾换行不产生空行」：`["one", "", "three"]`。

非法 UTF-8：`"\xff\n"` → `Err(Invalid(path))`（原因码 2）；`examples/streams.ths` 的
`invalid_variant` 用一个半个码点的 `Bytes` 把**变体名**也钉住了：

```text
FAIL 前的实测：badline(…) 期望 "Invalid" 实际 "Other"   ← 见 §5 的修正
现在：          invalid_variant(…) => Err(IoError.Invalid("bad.bin"))   ok
```

### 3.2 `fs_read_chunk` 到 EOF 是空 `Bytes`，不是 `Err`

- 真文件：`"abcdefghij"` 按 4 字节读 → 3 块（`abcd` / `efgh` / `ij`），第 4 次
  `Ok(b"")`（长度 0、负载非 null），拼起来等于原文（`stream_read_chunk_reaches_eof`）。
- 空文件：第一次读就是 `Ok(0 字节)`（`examples/streams.ths` 的 `eof_chunk` → `Ok(0)`）。
- 假 `Fs`：同样到 EOF 给 0 字节（`fake_fs_stream_roundtrip` 读剩下 5 字节后再读是空）。
- `max_bytes = 0` / 负数：`Err(Invalid)`，**不**冒充 EOF；`max_bytes` 上限只截断单次读，
  不改变游标语义。
- 关闭后读：`Err(Invalid)`。

### 3.3 `fs_close` 幂等

`thesis_fs_close_raw` 第二次调用看到 `closed` 就返回；对 `null` 或非文件句柄是空操作。
测试里连续关两次（`stream_read_chunk_reaches_eof`）、example 里 `after_close` 连关两次
再读 → `Err`，两处都过。

### 3.4 句柄是资源，逃逸由 `T0475` 拦住

`Ty::resourceNames()` 是 `{"Listener", "Connection", "FileReader", "FileWriter"}`，
`imports.cpp` 的 `builtinTypeNames()` 同步；`T0475 ResourceEscapes` 的三条路实测：

| 写法 | 实测输出 |
|---|---|
| 闭包捕获 `FileReader` | `fixtures/err-file-resource-closure.ths:7:1: 闭包不能捕获资源句柄 FileReader` |
| 函数返回 `FileReader` | `函数 give_back 不能返回资源句柄 FileReader` |
| `List<FileWriter>` | `资源句柄 FileWriter 不能放进 List` |

第一条已经进 golden（`diagnostics.golden.json` 103 条）；后两条是手工探针（未进快照，
理由：同一码同一检查，三条夹具会重复钉同一条规则）。

## 4. 大文件与内存（实测）

`fs_stream` 目标里有两个大数据量用例。规模**没有降级**：1 GiB 的整文件用例是 2.3 就有的，
64 MB 的流式用例是本包加的；整个 `fs_stream` 目标 6–10 s，远低于 3 分钟。

| 用例 | 规模 | 实测 |
|---|---|---|
| `one_gigabyte_file_reads_whole`（整文件 API） | 1 GiB 稀疏文件 | 通过；长度精确等于 `1 << 30`；首/中/尾字节都是 0 |
| `stream_read_chunk_does_not_buffer_whole_file` | 64 MB 稀疏文件、4 KB 一块（16384 块） | 通过；总量精确 67108864；**托管堆峰值增长 4113 字节**（断言 < 1 MiB） |
| `fs_stream_tests.exe` 全程 | 上面两个 + 其余 | 5.83 s（`THESIS_SKIP_BIG=1` 时 0.077 s，两个大用例约 5.75 s） |
| 峰值工作集（PowerShell 每 40 ms 采样） | 全程 | **4.27 GB**（4,270,907,392 字节）；`THESIS_SKIP_BIG=1` 时 **7.3 MB**（7,688,192 字节） |

4.27 GB 全部来自**整文件**读 1 GiB 那条老路径，不是流式路径：`thesis_fs_read_bytes_raw`
先用 `std::string` 攒 1 GiB（几何增长到约 1–2 GiB），再拷进 `Bytes`（又 1 GiB），
**并且在录像关闭时也调用 `thesis_tape_hex_encode`** 把 1 GiB 编成 2 GiB 的 hex 串。
这是 2.3 的既有实现，本包没有改它；流式路径的度量是「堆增长 4113 字节」，两者正好对照。
修整条整文件路径（去掉无条件 hex 编码、`Bytes` 直接按大小分配）不在本包范围。

## 5. 收尾时修掉的三个问题

1. **测试期望值写错**（不是运行期 bug）：`stream_write_modes` 先 `open_write` 写 `"abc"`，
   再 `open_append` 写 `"cd"`，原来断言 `"abcd"` —— 正确结果是 `"abccd"`。运行期行为
   与 `open_append` 的定义一致（保留已有内容），改的是断言，并在注释里写明算式。
2. **`IoError.Invalid` 在语言层不可达**：两个发射器（`emit_calls.cpp` 的 `fs_*`、
   `emit_fs_stream.cpp`）都把原因码 2 装成 `Other`，而运行期 `2` 的含义是 `Invalid`
   （非法 UTF-8、`max_bytes <= 0`、句柄已关闭），`specs/io-design.md` 也写着
   「不是目录是 `IoError.Invalid`」。现在 2 → `Invalid`，`Other` 留给用户构造。
   实测探针：同一份非法字节，修正前 `"Other:bad.bin"`，修正后 `"Invalid"`；
   `cli` / `golden` / `examples` 全部仍绿（没有别的测试依赖旧映射）。
3. **资源逃逸的提示写错关句柄函数**：`FileReader` / `FileWriter` 的 `T0475` 提示原来照抄
   `net_close`，现在按资源名给 `fs_close`；`Connection` 的文案一个字没动
   （所以既有快照的唯一变化是新加的那一条）。

另外补了 `fs_mkdir` / `fs_rename` / `fs_remove` 与 `Invalid` 变体的 example（`streams.ths`
从 15 条加到 20 条）—— 之前只有运行期测试覆盖，example 层没有，文档里却有这四条内建。

## 6. 没做 / 边界（不是「以后再说」，是形状决定的）

| 项 | 现状 | 阻塞点 |
|---|---|---|
| 异步 / 可取消 I/O、超时 | 不做，阻塞 `fread` / `fwrite` | 6.1 的取消 API；`IoError` 没有 `Cancelled` 变体 |
| `mmap` / 零拷贝 | 不做，分块读是拷贝语义 | `Bytes` 只读视图 + 平台分支 |
| 目录遍历流 | 不做，`fs_list` 一次返回整个 `List<Text>` | 迭代器类型与寿命规则 |
| seek / tell / truncate / flush | 不做，句柄只顺序读写 | 随机访问的错误面（越界、空洞）要大得多 |
| 重放 `Fs` 上的流式原语 | **显式 `Invalid`**（原因码 2），不悄悄给空句柄 | 磁带格式还没有句柄表示 |
| Windows 非 ASCII 路径 | `"中文.txt"` 写出来的文件在磁盘上叫 `涓枃.txt`（UTF-8 字节被当 ANSI 解） | 窄 `fopen`；要 `_wfopen` + `Text` → 宽字符映射。整文件 API 一直如此，不是本包引入 |
| 宿主结构回收 | `fs_close` 关 `FILE*`，~72 字节 `FileHandle` 留到进程退出 | 6.1 的资源登记表 |
| 非 Windows 证据 | 无。真路径只用可移植的 `std::fopen` / `std::filesystem` | 没有 Linux/macOS runner |
| `ROADMAP.md` / `specs/STATUS.md` 落账 | **未改**（分工规则） | 主线合并时刷新；本页数字是实测值 |

## 7. 复现命令

```bash
cd cpp
export LLVM_ROOT="F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc"
export CMAKE_BUILD_PARALLEL_LEVEL=2
cmd //c build.cmd thesis fs_stream_tests golden_tests cli_tests memory_jit_tests stdlib_docs_tests reserved_word_tests

"/e/Microsoft Visual Studio/18/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe" \
  --test-dir build -R "fs_stream|golden|memory_jit|cli|stdlib_docs|reserved_words" --output-on-failure

./build/bin/thesis.exe test ../examples/streams.ths
./build/bin/thesis.exe test --leak-check ../examples/streams.ths
./build/bin/thesis.exe test ../examples
./build/bin/thesis.exe run ../examples/streams.ths      # 真文件系统；会留下 streams-demo.txt

cd .. && python tools/gen_stdlib_docs.py && python tools/gen_stdlib_docs.py --check
```

`THESIS_SKIP_BIG=1` 只用于内存紧张的机器（跳过 1 GiB 与 64 MB 两条）；
`THESIS_BLESS=1` 重刷 `tests/diagnostics.golden.json`，改完要看 diff。
