# 流式文件 I/O：设计稿

> 状态：**已实现（2026-11-19）**。范围是给 `Fs` 加**文件句柄**（`FileReader` / `FileWriter`）：
> 打开、分块读、按行读、流式写、关闭，外加三个文件系统变更（`fs_remove` / `fs_rename` /
> `fs_mkdir`）与 `fs_stat`。异步 I/O、`mmap`、目录遍历流**不实现**（§6）。
>
> 本稿是协调契约；实测与裁定见 [verifications/STREAM-IO.md](verifications/STREAM-IO.md)。
> 写法照 [net-design.md](net-design.md) 与 [io-design.md](io-design.md)：
> 要解决的问题 → 形状与规则 → 不做什么 → 测试标准。ROADMAP / STATUS 的落账由主线做，
> 本页只写本包的事实。

## 0. 为什么要有这一层

2.3 的文件 API 全是**整文件**的：`fs_read` 把整个文件读成一个 `Text`、`fs_write` 一次写完。
这对配置、日志尾部、单文件脚本都够用，但对「比内存大的文件」和「边产生边消费」不成立：
调用方没有「读到一半」的位置可以停。

本包加的是**句柄**，不是第二套语义：`fs_read` / `fs_write` / `fs_append` / `fs_list` /
`fs_exists` 一行不改，`IoError`、`Fs` 能力、原子写的契约都不变。句柄只是让同一批字节
可以**分段**过手：

```text
let reader = fs_open_read(fs, path)      # 打开
fs_read_chunk(fs, rd, 4096)              # 一段一段读，0 字节 = EOF
fs_read_line(fs, rd)                     # 或者一行一行读
fs_close(fs, rd)                         # 显式关；幂等
```

## 1. 句柄的表示

| 名字 | 是什么 | 运行期 |
|---|---|---|
| `FileReader` | 一个已打开的**读**句柄（位置游标在句柄里） | 一个 `ptr`，指向运行期 `FileHandle` |
| `FileWriter` | 一个已打开的**写**句柄（覆盖或追加） | 同上 |

两个名字是 `Ty::Kind::Resource`，和 6.2 的 `Listener` / `Connection` **同一类**：
一个 `ptr`、**不参与引用计数**、寿命由显式 `fs_close` 结束。因此：

- 能出现的位置只有 `let` 绑定、形参最外层、实参、`match` 绑定。作为返回值、进容器、
  进枚举字段、被闭包捕获，一律 `T0475 ResourceEscapes`（`Ty::resourceNames()` 里
  已经有它们，检查是现成的，不需要新码）。
- 不能 `==` 比较、不能打印、不能当 `Map` 键、不能出现在顶层 `const` —— 都走资源的既有规则。
- 读句柄不能写、写句柄不能读：**类型层分开**（`FileReader` / `FileWriter` 是两个类型），
  运行期再拒一次（`fs_write_bytes` 收到读句柄 → `Invalid`）。

类型名同时加进 `imports.cpp` 的 `builtinTypeNames()` 与 `Ty::resourceNames()`；
`specs/reserved-words.md` §5 的清单同步（`reserved_words` 是双向断言，漏一边就红）。

### 1.1 宿主结构

`FileHandle`（`cpp/runtime/capability.cpp`）≈ 72 字节：
`HandleHeader`（magic + kind）、`writer` / `closed` / `fake` 三个标志、`FakeFs *`、
`path`（打开时的路径）、`std::FILE *`（真文件）、`offset`（假 Fs 的读游标）。

`fs_close` **只关 `FILE*` 并置 `closed`**，宿主结构不释放（和 `Listener` / `Connection`
同一条已知边界：语言没有析构，发射器还没有「作用域出口统一回收」的登记表）。
`fs_close` 幂等：第二次调用看到 `closed` 就返回；对 `null` 或别的句柄（把 `Connection`
传错了）是空操作，类型检查在调用点拦。

## 2. 真 `Fs` 与假 `Fs` 的分流

所有原语第一个参数都是 `fs`，运行期按**同一张家表**分流（`capability.cpp` 里
`fs_read` 那一套的旁边，不新开文件）：

| `fs` | 行为 |
|---|---|
| `nullptr` | 真文件系统：`std::fopen` / `std::fread` / `std::fwrite` / `std::fclose`；变更类走 `std::filesystem` |
| `kFakeFs` | 假文件系统：`FakeFs::files`（路径 → 内容）与 `FakeFs::dirs`（`fs_mkdir` 造的空目录） |
| `kReplayFs` | **未实现**：流式原语一律返回 `Invalid`（原因码 2），见 §6 |

假 `Fs` 的规则必须和真文件系统「同一套语义，结果可确定重放」：

| 操作 | 假 `Fs` 上做什么 |
|---|---|
| `open_read` | 表里没有这个 key → `NotFound`；有 → 句柄从头读 |
| `open_write` | 把 key 的内容**清空**（文件不存在则建） |
| `open_append` | key 不存在时建空串；已有内容保留 |
| `read_chunk` | 从 `offset` 取至多 `max_bytes` 字节；`offset` 到头 → 空 `Bytes`（EOF） |
| `read_line` | 从 `offset` 找 `\n`；没有就取到末尾（末尾无换行的最后一行也读得到） |
| `write_bytes` | 按**路径**把字节追加进表（假 `Fs` 没有 fd/inode，见 §4.3） |
| `mkdir` | 往 `dirs` 里记一条（空目录推不出前缀，必须单独记） |
| `remove` | 删 `files` 或 `dirs` 里那一条；都没有 → `NotFound` |
| `rename` | 文件搬 key；目录搬 `dirs`；找不到 → `NotFound` |
| `stat` | 文件给长度、`is_dir = false`；目录给 0、`is_dir = true`；都没有 → `NotFound` |

`fs_exists` / `fs_list` 两条老原语同步升级：`fs_exists` 认 `dirs`，`fs_list` 把 `dirs`
也当条目来源（否则「刚 `fs_mkdir` 的目录 `fs_list` 看不到」会自相矛盾）。
`fake_fs_bytes(fs, path, bytes)` 是新的假构造器：`fake_fs_file` 只收 `Text`，
而 `Text` 永远合法 UTF-8 —— 要构造「读行遇到非法 UTF-8」的输入，必须有地方放非法字节。

`examples/streams.ths` 的 20 条 example 全部只走假 `Fs`，没有一个需要真文件或真时钟。

## 3. 缓冲区与所有权

这一节是本包的主要设计面：句柄把「谁的字节、谁负责释放」从一次调用摊到了多次调用。

### 3.1 分块读

- `fs_read_chunk(fs, reader, max_bytes)` 每次返回一个**新的 `Bytes`**（调用方持有）。
  运行期不保留指向文件内容的视图 —— 假 `Fs` 上也一样，从 `std::string` 表里拷一份。
- 真文件：内部用 64 KiB 的栈缓冲循环 `fread`，**攒到 `max_bytes` 或读到短读**为止。
  不先分配 `max_bytes` 那么大的零串：`max_bytes` 可能是 1 GiB 而文件只有 3 字节。
- 读游标在句柄里（真文件是 `FILE*` 自己的位置，假 `Fs` 是 `offset` 字段）。
- **0 字节是 EOF，不是错误**（`Ok(b"")`，和 `net_recv` 一致）。`max_bytes <= 0` 是
  调用方错误（`Invalid`），不伪装成 EOF —— 否则 `when len(chunk) == 0 → Ok(acc)` 这类
  循环会静默地少读。

### 3.2 按行读

- `fs_read_line(fs, reader) -> Result<Option<Text>, IoError>`：EOF 是 `Ok(None)`，
  空行是 `Ok(Some(""))`。两者必须分开，所以运行期用**出口参数** `*eof` 报告「没有下一行了」，
  发射器按它选 `Option` 的标签；成败本身看原因码，不看负载是不是 null。
- 行尾的 `\n` 去掉；`\r\n` 的 `\r` 也去掉（行尾是平台细节，不泄漏给程序）。只出现
  `\r`（老 Mac 行尾）**不**当分隔符 —— 它在末尾时被当行尾一起去掉，在中间时留在行里。
- 非法 UTF-8 是 `Invalid`：返回的行先校验再 `thesis_text_from_utf8`，不能拿非法字节序
  冒充 `Text`（和 `fs_read` 同一条规则）。这一行**已经被消费掉**，下一次从下一行继续。
- 返回的 `Text` 持有一份引用；发射器直接装进 `Ok(Some(...))`，不再 retain。

### 3.3 流式写

- `fs_write_bytes(fs, writer, bytes) -> Result<Unit, IoError>`：整段写出，内部 64 KiB
  循环 `fwrite`。**不承诺每条记录原子** —— `fs_write` 的整文件原子性（临时文件 + 改名）
  语义不变，句柄写的契约是「调用了就写出去，关闭时一定落盘」。
- 负载 `Bytes` 的所有权在**发射器**：实参 `take` 之后，成功/失败两条支路都 `dropValue`
  （运行期同步读完，不保留）。
- 没有 `fs_flush`：`fs_close` 的 `fclose` 就是落盘点。写句柄不关就丢弃进程，内容可能只到
  缓冲区 —— 这是「显式关闭」这条规则的直接后果，不是缺陷。
- 假 `Fs` 的写是**按路径**追加回表：假 `Fs` 没有 inode，`fs_remove` 之后还能用句柄写，
  效果等于把文件重新创建出来（真 fd 可以继续写已经 unlink 的文件，形态相近）。

### 3.4 打开 / 关闭 / 错误值

- `fs_open_*` 的路径实参在发射器里 `take`，成功支释放、失败支随 `IoError` 走。
- 句柄类原语（`fs_read_chunk` / `fs_read_line` / `fs_write_bytes`）失败时，错误值要写
  「哪个文件」：运行期从**句柄里记着的路径**造一份新的 `Text`（`thesis_fs_handle_path`）。
  只在失败支调用 —— 成功支不为错误值多分配一份。
- `fs_close(fs, handle) -> Unit`：和 `net_close` 一样不返回 `Result`（关不上不会改变
  决策）。发射器不 retain 也不 release 句柄：它是资源，不是引用计数的值。
- `fs_stat` 没有指针负载：成功返回 `1` 并写 `*size` / `*is_dir` 两个出口参数（入口块
  alloca，和 `errSlot` 同一个理由），发射器把它们装进单变体枚举 `FileStat`。
  `FileStat` 和 `IoError` 一样**按需注入**（见到 `FileStat` 或 `fs_stat` 才合成；
  用户自己声明了同名枚举就不注入）。

## 4. 路径与错误映射

### 4.1 原因码 → `IoError`

运行期只回报一个原因码；`Result` / `Option` / `IoError` 的布局归发射器，运行期不碰
编译器内部表示。`IoError` 的四个变体（`NotFound(path)` / `Denied(path)` /
`Invalid(path)` / `Other(message)`）按**名字**查 `layout.tags`，不假设编号：

| 原因码 | 变体 | 什么时候 |
|---|---|---|
| `-1` | `Ok(...)` | 成功 |
| `0` | `NotFound(path)` | `ENOENT` / `ENOTDIR`；假 `Fs` 表里没有；`fs_remove` / `fs_stat` 找不到 |
| `1` | `Denied(path)` | `EACCES` / `EPERM` |
| `2` | `Invalid(path)` | 非法 UTF-8、`max_bytes <= 0`、句柄已关闭 / 方向不对、其余 errno、重放句柄上的流式原语 |

`IoError` 只有这四个变体，没有第五个「IO 失败」；`Invalid` 是兜底的那一个。
本包顺手修掉了一处既有偏差：两个发射器（`emit_calls.cpp` 的 `fs_*`、`emit_fs_stream.cpp`）
以前把原因码 2 装成 `Other`，导致 `IoError.Invalid` 在语言层**永远不可能出现**
（`specs/io-design.md` 说「不是目录是 `IoError.Invalid`」，实现却给 `Other`）。
现在 2 → `Invalid`，两边一致；`Other` 留给用户自己构造。

### 4.2 路径

- 路径是 `Text`（合法 UTF-8、可含 NUL）。运行期按字节交给 `std::fopen` /
  `std::filesystem::path`，**不做规范化**：`.` / `..` / 分隔符混用由平台解析。
- 含 NUL 的路径会被 C API 在 NUL 处截断 —— `Text` 允许 NUL，但文件系统不接受，
  这是调用方的错，运行期不额外校验。
- **Windows 上的非 ASCII 路径不往返**：`std::fopen` 收窄字节串，按 ANSI 代码页解释。
  实测用 `"中文.txt"` 写出来的文件在磁盘上叫另一个名字（UTF-8 字节被当成 ANSI 解码，
  形如 `涓枃.txt`）。中文名读不回来不是本包引入的 —— `fs_read` / `fs_write` 一直如此
  （整文件 API 用同一个 `fopen`）—— 记在 §6 的边界里，修法要换 `_wfopen` 并定义
  「`Text` 到宽字符」的映射，属于另一包。
- `fs_rename` 的错误值只有一个路径位置：用**目标**路径（失败的人最想知道「想写到哪」）；
  源路径在两条支路上都释放。
- `fs_mkdir` 只有一级（和 POSIX `mkdir` 一样，不递归）；已存在算成功（幂等）。

### 4.3 和「原子写」的关系

`fs_write` 仍然是**原子**的：临时文件 + 改名，失败不留半截。`fs_write_bytes` **不是**：
它按调用顺序直接落到 `FILE*`，中途失败会有前半段。两者不是竞争关系 ——
「整文件换掉」用 `fs_write`，「一点点产生」用句柄。想让流式写也原子，调用方只能先写
临时文件再 `fs_rename`。

## 5. 落地形状

| 部件 | 内容 | 行数 |
|---|---|---|
| `cpp/runtime/capability.cpp` | 十个原语 + `thesis_fs_handle_path` + `thesis_fake_fs_put_bytes`；`FakeFs` 加 `dirs` | +382 |
| `cpp/runtime/capability.h` | 原语声明 + 原因码约定 | +51 |
| `cpp/src/thesis/emit_fs_stream.cpp` | 十一个内建的 `Result`（`fs_read_line` 再套 `Option`）与 `FileStat` 组装 | 266 |
| `cpp/src/thesis/emit_calls.cpp` | 分派（几条 `if`）+ 原因码 2 → `Invalid` 的修正 | +21 |
| `cpp/src/thesis/types_call.cpp` | 十一个内建的签名与实参检查（含句柄类型、提示） | +150 |
| `cpp/src/thesis/jit.cpp` | JIT 符号表加十一条（和 `capability.h` 逐条对齐） | +13 |
| `cpp/tests/fs_stream.cpp` | 运行时契约 + 假 `Fs` 往返 + 64 MB 内存口径 | +302 |
| `examples/streams.ths` | 20 条 example，全假 `Fs` | 220 |

十一个内建的签名：

```text
fs_open_read(fs, path)            -> Result<FileReader, IoError>
fs_open_write(fs, path)           -> Result<FileWriter, IoError>   # 截断/创建
fs_open_append(fs, path)          -> Result<FileWriter, IoError>   # 创建/追加
fs_read_chunk(fs, reader, max)    -> Result<Bytes, IoError>
fs_read_line(fs, reader)          -> Result<Option<Text>, IoError>
fs_write_bytes(fs, writer, bytes) -> Result<Unit, IoError>
fs_close(fs, handle)              -> Unit
fs_remove(fs, path)               -> Result<Unit, IoError>
fs_rename(fs, from, to)           -> Result<Unit, IoError>
fs_mkdir(fs, path)                -> Result<Unit, IoError>
fs_stat(fs, path)                 -> Result<FileStat, IoError>     # FileStat { size, is_dir }
```

十一个名字都进了 `isIoBuiltinName` / `capabilityOfIoBuiltin`（都要 `Fs`）→
**纯函数里调用是 `T0462`**，和能力规则一致。`fs_close` 收 `FileReader` 或 `FileWriter`
任一；其余五个句柄内建只收对应方向，给错类型是 `T0xxx ArgTypeMismatch` 并带提示
（「读句柄来自 `fs_open_read`」/「文本先过 `text_bytes`」）。

## 6. 不做什么

| 不做 | 为什么 | 需要先有什么 |
|---|---|---|
| **异步 / 可取消 I/O、超时** | 运行期是阻塞 `fread` / `fwrite`，一旦阻塞就等到底。`Net` 也还是这条边界 | 6.1 的取消 API + 事件循环；`IoError` 里没有 `Cancelled` 变体，加它要先裁定变体表 |
| **`mmap` / 零拷贝** | 需要「一段内存的所有权归谁」的规则，而 `Bytes` 是拷贝语义；`mmap` 的失败模式（SIGBUS、截断）语言层没有对应诊断 | `Bytes` 的只读视图类型 + 平台分支 |
| **目录遍历流** | `fs_list` 一次性返回 `List<Text>`；大目录的「一条一条取」需要迭代器类型（`FileReader` 式的句柄），而迭代器的寿命规则还没裁定 | 迭代器/`Iterator` 设计 |
| **seek / tell / truncate / flush** | 本包只交付「顺序读、顺序写」。随机访问把「句柄 = 顺序游标」这条简单契约变成可寻址文件，错误面（越界、空洞）要大得多 | 明确的 `fs_seek` 语义 + 诊断 |
| **文件锁 / 多写者仲裁** | 同一个文件开两个写句柄，最后一个 `close` 赢 —— 平台相关且不可重放 | 6.1 的同步原语 |
| **重放 `Fs` 上的流式原语** | 磁带格式只有整文件读写的记录（`fs_read` / `fs_write` 的 `TapeCall`）；给句柄补格式要定义「分段」在磁带里怎么表示 | `record-replay-design.md` 的下一版；现在显式返回 `Invalid`，不悄悄给一个空句柄让重放结果和录制结果不一样 |
| **非 ASCII 路径（Windows）** | 见 §4.2：窄字符 `fopen` 按 ANSI 代码页解释 `Text` 的 UTF-8 字节 | `_wfopen` + `Text` → 宽字符映射；POSIX 上本来就是字节串，没有这个问题 |
| **宿主结构回收** | `fs_close` 关 fd，但 ~72 字节的 `FileHandle` 留到进程退出（和 `Listener` / `Connection` 同一条边界） | 6.1 的资源登记表（作用域出口统一回收） |
| **非 Windows 实跑证据** | 真路径只用 `std::fopen` / `std::filesystem`（可移植），但本机只有 MSVC；`fs_stream` 的非 Windows 分支没有跑过 | Linux/macOS runner |

## 7. 测试标准（怎么算「做完了」）

1. **语义在运行期层钉死**：`cpp/tests/fs_stream.cpp` 直接调原语 —— 分块到 EOF、
   `max_bytes = 0` 是 `Invalid`、关闭后读是 `Invalid`、关闭幂等、`\r\n` 去 `\r`、
   空行 vs EOF、末尾无换行的最后一行、非法 UTF-8 是 `Invalid`、读写方向互斥、
   `mkdir` / `stat` / `rename` / `remove` 的成功与 `NotFound`、假 `Fs` 全套往返。
2. **例子钉语义**：`examples/streams.ths` 的 20 条 example 全部走假 `Fs`，`thesis test`
   可重放；`main` 在真文件系统上流式写一遍、按行读一行（`thesis run` 走 JIT，
   顺带验证 JIT 符号表没漏）。
3. **资源规则不是新写的**：`FileReader` / `FileWriter` 在 `T0475` 的检查范围内
   （返回句柄、放进 `List`、闭包捕获三条都实测被拒），提示里写的是 `fs_close`
   而不是 `net_close`。
4. **内存口径**：64 MB 文件按 4 KB 一块读完，运行期托管堆的**峰值增长 < 1 MB**
   （实测 4113 字节；整文件读入会涨到 64 MB 上下）—— 证明 `fs_read_chunk` 不缓存整个文件。
5. **文档覆盖门**：十一个内建在 `docs/stdlib/builtins.json` 里有正文与 example，
   `fake_fs_bytes` 在排除表里带理由；`python tools/gen_stdlib_docs.py --check` 与
   `stdlib_docs` CTest 都绿。
