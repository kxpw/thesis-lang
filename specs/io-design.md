# 2.3 文件与流：设计稿

> 本文是 2.3 的**协调契约**。并行实现的 agent 只读这一份，不互相读代码。
> 每条「裁定」都是 ROADMAP 内部矛盾的解决，照抄 2.1 的 §7 先例。

## 0. 范围

ROADMAP-DETAIL §2.3 的表格就是范围。`IoError` 和 `fs_read` 已在 2.1 落地（见
[capability-design.md](capability-design.md) §7.1），**不重新定义**。本包补齐其余：

| 函数 | 状态 |
|---|---|
| `fs_read` | 已有（2.1） |
| `fs_read_bytes` | 新 |
| `fs_write` | 新 |
| `fs_append` | 新 |
| `fs_list` | 新 |
| `fs_exists` | 新 |
| `read_line` | 新 |
| `println` | 已有（2.1） |
| `eprintln` | 新 |

## 1. 裁定一：`Bytes` 只给最小切片

`fs_read_bytes` 的签名是 `(fs: Fs, path: Text) -> Result<Bytes, IoError>`，
但 `Ty::Kind` 里**没有 `Bytes`**，ROADMAP §10 第 1 条把「`Text` 是带长度的合法 UTF-8；
另加 `Bytes` 装任意字节；两者之间的转换返回 `Result`」定在 **2.4**。

按字面执行 2.3 是做不到的——和 2.1 的 `IoError` 一模一样。

**裁定**（照抄 capability-design.md §7.1 的思路）：2.3 自带 `Bytes` 的**最小切片**——
一个能装任意字节、能打印、能相等、能按长度看的类型。2.4 再加**转换**
（`text_bytes` / `text_from_bytes`）和字符串算法。

最小切片的边界：

| 进 2.3 | 不进 2.3（2.4） |
|---|---|
| `Ty::Kind::Bytes` | `text_bytes(s: Text) -> Bytes` |
| 运行期表示（长度 + 字节，**可含 NUL**） | `text_from_bytes(b: Bytes) -> Result<Text, TextError>` |
| 相等 / 打印（`b"..."` 或十六进制，**逐字节稳定**） | `Bytes` 上的切片、查找、拼接 |
| `fs_read_bytes` | UTF-8 校验（那是 `text_from_bytes` 的事） |

**为什么 `Bytes` 不是 `List<Int>`**：`List<Int>` 每个元素是一个 8 字节的 `i64`，
1 GB 文件要 8 GB 内存；`Bytes` 是紧凑的连续字节。这是表示层面的差别，不能靠库函数绕开。

`Bytes` 的字符串字面量：**不加新语法**。第一版只能从 `fs_read_bytes` 拿到 `Bytes`，
以及 `fs_write_bytes`（见 §2）。这够 2.4 写转换了。

## 2. 裁定二：`Text` 必须能含 NUL（标准③的硬前置）

ROADMAP §10 第 1 条的现状写着「`Text` 当作 NUL 结尾的 C 字符串在用（比较走
`strcmp`、打印走 `%s`），所以文本里不能有 NUL」。

**现状核实**：表示**已经**是「8 字节长度 + 字节 + 结尾 NUL」（`runtime/text.cpp`
的 `thesis_text_from_utf8`），所以存储**本来就**支持内嵌 NUL。但**读**它的地方还在走
`strlen` / `strcmp`：

```cpp
// runtime/text.cpp:100-112 —— 现状，错的
extern "C" int64_t thesis_text_equal(const void *a, const void *b) noexcept {
  return std::strcmp(thesis_text_data(a), thesis_text_data(b)) == 0;   // 截断在 NUL
}
extern "C" int64_t thesis_text_len(const void *text) noexcept {
  const auto n = static_cast<int64_t>(std::strlen(text));              // 截断在 NUL
  ...
}
```

实测：`text_len("a\0b")` 返回 **1**，正确值 **3**。

**裁定**：2.3 把「读 `Text`」统一到长度上。这是标准③「含 NUL 的文本」的硬前置，
不做就测不了。要改的四处在 `runtime/text.cpp`：

- `thesis_text_equal` → 先比 `thesis_text_byte_length`，相等再 `memcmp`
- `thesis_text_compare` → 同上，再按 `memcmp` 的符号定序（**不是** `strcmp` 的字典序差）
- `thesis_text_len` → 用 `thesis_text_byte_length` 而不是 `strlen`
- `thesis_text_slice` → 同上

**不许改**：`thesis_text_from_utf8` 的「结尾补 NUL」保留（调试器和 `%s` 打印要用，
且对不含 NUL 的文本零成本）。改的是**读**，不是**写**。

## 3. 裁定三：路径分隔符统一成 `/`

标准②要求「三个平台的结果相同（路径分隔符统一成 `/`）」。

**裁定**：`fs_list` 返回的每一项是**文件名**（不带目录），所以分隔符问题只剩
`fs_list` 的**输入**和 `fs_exists` 的路径。统一规则：

- 接受 `/` 和 `\`（Windows）两种写法作为输入
- **返回**的任何路径（目前只有 `fs_list` 的元素，且它们只是文件名）用 `/`

`fs_list` 的排序：按**字节序**（`std::string` 的 `<`），不是语言环境的排序。
理由：跨平台结果相同是标准②的硬要求，语言环境排序做不到。

## 4. 每个函数的契约

类型推断在 `src/thesis/types_call.cpp`，代码生成在 `src/thesis/emit_calls.cpp`，
运行期原语在 `runtime/capability.cpp` + `capability.h`，内建名注册在
`src/thesis/imports.cpp` 的 `builtin()`，能力归属在 `src/thesis/types.h` 的
`isIoBuiltinName` / `capabilityOfIoBuiltin`。

### 4.1 `fs_write(fs: Fs, path: Text, text: Text) -> Result<Unit, IoError>`

**原子性**（标准④）：写临时文件再改名。绝不出现半截文件。

```
1. 在同目录写 <path>.tmp.<pid>.<counter>
2. 成功后 std::filesystem::rename 到 <path>（Windows 上 rename 不覆盖已存在的文件，
   用 std::filesystem::rename 的语义：先删目标再改名，或者用 MoveFileEx(REPLACE_EXISTING)）
3. 任何一步失败都删掉临时文件，返回对应的 IoError 变体
```

运行期原语：

```c
// 返回 0 成功；非 0 = 失败原因码（0=NotFound 1=Denied 2=Invalid 3=Other）
int64_t thesis_fs_write_raw(void *fs, const void *path, const void *text) noexcept;
```

`fs == null` 走真实文件系统，否则写进假表（**假 `Fs` 是可写的**——见 §5）。

### 4.2 `fs_append(fs: Fs, path: Text, text: Text) -> Result<Unit, IoError>`

追加语义。**不要求**原子性（追加本来就不保证多写者安全，ROADMAP 没要求）。

```c
int64_t thesis_fs_append_raw(void *fs, const void *path, const void *text) noexcept;
```

文件不存在时**创建**（和 POSIX `>>` 一致）。这是和 `fs_write` 的唯一语义差别。

### 4.3 `fs_list(fs: Fs, dir: Text) -> Result<List<Text>, IoError>`

返回目录里的**文件名**（不带目录前缀），按字节序排好。空目录返回 `Ok([])`，
不是错误。目录不存在是 `IoError.NotFound`，不是目录是 `IoError.Invalid`。

**为什么要 `heap_type` 参数**：和 `thesis_text_lines` 一样，`List<Text>` 的元素
需要引用计数，运行期靠发射器生成的动态堆类型接上。

```c
void *thesis_fs_list_raw(void *fs, const void *dir, int64_t *errorCode,
                         uint32_t heap_type) noexcept;
```

### 4.4 `fs_exists(fs: Fs, path: Text) -> Bool`

**不返回 `Result`**——「存在吗」这个问题本身不会失败。权限不足时返回 `false`
（保守：看不见就是没有）。这是 ROADMAP 表格里唯一一个不返回 `Result` 的文件函数，
照抄它。

```c
int64_t thesis_fs_exists_raw(void *fs, const void *path) noexcept;  // 1 = 存在
```

### 4.5 `read_line(in: Console) -> Option<Text>`

从 stdin 读一行（**不含**换行符，`\r\n` 的 `\r` 也去掉）。输入结束是 `None`
（ROADMAP 表格明说）。空行是 `Some("")`，不是 `None`——这两个必须分开。

**假 `Console` 的输入**：`fake_console_input(console, "一行输入")` 已经在内建名表里
（`types.h` 的 `isFakeCapabilityBuiltin`），但**没有实现**。2.3 要实现它：
假 `Console` 持有一个输入行的队列，`read_line` 从队首取，取空了返回 `None`。

```c
void *thesis_read_line_raw(void *console) noexcept;  // 持有一份引用的 Text 或 null
void *thesis_fake_console_new() noexcept;
void *thesis_fake_console_input(void *console, const void *line) noexcept;  // 返回同一个 console
```

### 4.6 `eprintln(out: Console, text: Text) -> Unit`

和 `println` 一模一样，只是写 **stderr** 而不是 stdout。`Console` 是一个能力，
同时管 stdout 和 stderr，所以**不新增能力名**。

`println` 的现有实现（`emit_calls.cpp:132`）有双形态：`console == null` 走
`printf`，非 null（假 console）**静默**。`eprintln` 照抄这个结构，只是目标流是
`stderr`。

## 5. 假 `Fs` 变成可写的

现状：`FakeFs` 是 `std::map<std::string, std::string>`，`thesis_fs_read_raw`
只查表。`fs_write` / `fs_append` / `fs_list` / `fs_exists` 要**改**这张表。

**这不违反「假能力只是输入」**（capability-design.md §5）：example 通过函数的
**返回值**判断对错，假 `Fs` 的写入只是让「写进去再读出来」这种 example 能写。
`fs_list` 读回来的是写入的结果，这是可重放的（同样的 example 输入 → 同样的输出）。

## 6. 诊断

**不新增诊断码需要新的**——`IoError` 的四个变体已经覆盖失败。但有两处要确认：

- `fs_write` 的参数类型错误 → 复用 `ArgTypeMismatch` / `WrongArgCount`
- `read_line` / `eprintln` 在纯函数里调用 → 复用 `T0462 ImpureCall`

`isIoBuiltinName` 要把六个新名字都加进去，`capabilityOfIoBuiltin` 要对上正确的
能力：`fs_*` → `Fs`，`read_line` / `eprintln` → `Console`。

## 7. 测试标准（ROADMAP-DETAIL §2.3 的六条）

| 标准 | 怎么测 |
|---|---|
| ① 每个函数成功与每种错误变体各一条 example | `fixtures/` 里每个函数一个 `.ths`，用假 `Fs` |
| ② 同一批用例对真实文件系统再跑一遍 | `tests/cli.cpp` 的端到端：假 `Fs` 和真临时文件各跑一遍，输出逐字节相同 |
| ③ 含 NUL 的文本、非 UTF-8、空文件、1 GB | `tests/*.cpp` 的运行时单测；1 GB 用稀疏文件或跳过（CI 内存有限） |
| ④ 写入后被杀：旧内容或新内容，不是半截 | `fs_write` 的原子性单测（§4.1） |
| ⑤ 三个平台结果相同 | 路径分隔符统一（§3） |
| ⑥ 设计稿先于实现 | 就是本文 |

## 9. 落地证据

**已完成（2026-11-15）**。九个内建全部落地，验收记录见 [PHASE-2.3.md](verifications/PHASE-2.3.md)：
`ctest` 18/18、`thesis test examples` 288 条、golden 92 条快照。

与设计稿的差异只有一处，且是**收紧**：`§4.3` 说假 `Fs` 的 `fs_list` 要列出
「以 `<dir>/` 开头的 key 的剩余部分」，实现就是如此（只取第一段，不递归）。
`§1` 裁定 `Bytes` 的最小切片包含「能按长度看」，实测实现了 `thesis_bytes_length`
（运行期侧）；thesis 源码里还没有取长度的内建（那是 2.4 的事）。

实现中撞到四个真缺陷（`Text` 的 NUL 截断、一条把截断固化成契约的测试、
`errorCode` 的哨兵值、`eprintln` 忘了 `textData`），见验收记录。

## 8. 并行拆分（给调度看）

各组的**文件所有权**（谁的改动落在哪个块里，避免冲突）：

| 组 | 函数 | 运行期原语 | 类型推断 | 代码生成 |
|---|---|---|---|---|
| A | `fs_write` / `fs_append` | `capability.cpp` 的「写」段 | `types_call.cpp` 的 fs 段 | `emit_calls.cpp` 的 fs 段 |
| B | `fs_list` / `fs_exists` | 同上「目录」段 | 同上 | 同上 |
| C | `read_line` / `eprintln` | 同上「控制台」段 | 同上 | 同上 |
| D | `fs_read_bytes` + `Bytes` 类型 | 新文件 `runtime/bytes.cpp` | 新 `Ty::Kind::Bytes` | `emit_types.cpp` + `emit_calls.cpp` |

**D 必须最先合入**——`Bytes` 是 A/B/C 之外的独立类型，但 `fs_read_bytes` 依赖它。

**前置（串行，必须先做完）**：§2 的 NUL-safe 修复。它改 `runtime/text.cpp`，
是标准③的前提。**所有组都依赖它**，所以它在任何并行之前合入。
