# 表格数据：`DataFrame` / CSV / 分组汇总（工作包 7.5）

状态：2026-11-18 完成 **`DataFrame`（列式）、CSV 读写、类型提升、分组汇总、
大文件的一趟扫描**；2026-12-02 补上 **流式逐行读取**（§6.2）。**Arrow / Parquet 未接**，理由与接入计划见 §7。
验收记录见 [工作包证据](../../specs/verifications/PHASE-7.5.md)。

整个库是一个 thesis 文件：[examples/tabular.ths](../../examples/tabular.ths) ——
**既是库也是示例**，`intent` 与 `example` 就是它的规格（和 2.6 的
[json.ths](../../examples/json.ths) 同一个形状）。设计稿在
[specs/tabular-design.md](../../specs/tabular-design.md)，那里写了每一处
「为什么这么定」，这里只写**现行规则**。

| 场景 | 今天的答案 |
|---|---|
| 读一份导出的报表 | `csv_parse(bytes)`，返回 `Result<DataFrame, TabularError>` |
| 写给人打开的 CSV | `csv_text(frame)`，RFC 4180 的引号规则 |
| 「按地区汇总销售额」 | `frame_promote_decimal` + `frame_group_decimal(frame, "region", "amount", 0)` |
| 1 GB 的导出文件 | `scan_table_decimal(bytes, 1, 3, 0)` —— 一趟扫描，不建整表 |
| 文件大到读不进内存 | `csv_stream_reader(fs, reader, buffered, maxBytes)` —— 逐行读，内存 O(单行) |

---

## 1. `DataFrame`：列式

```thesis
enum Column
  Texts(items: List<Text>)
  Ints(items: List<Int>)
  Decimals(items: List<Decimal>)
  Floats(items: List<Float>)

enum DataFrame
  Frame(header: List<Text>, columns: List<Column>)
```

**一列一个 `Column` 枚举，一个表是 `List<Column>`。** 两条约束写在类型里：
列数等于表头长度；每列行数相同，而**一个列只有一个变体存活**（`match` 穷尽，
不会出现「两个字段都填了谁说了算」）。

### 1.1 为什么是列式

「按地区汇总销售额」= 取一列做键、一列做值。

| | 行式 `List<List<Text>>` | 列式 `List<Column>` |
|---|---|---|
| 取「地区」这一列 | 每行一次 `list_get`，**n 次**解引用 | 一次 `list_get`，拿到整列 |
| 取「销售额」并求和 | 每行再取、再 `decimal_from_text` | 拿到 `List<Decimal>`，**已经是数** |
| 一列的类型 | 只能 `Text`（行是异质的） | 每列一个具体类型 |
| 内存 | 每行一个 `List` 头 + 每格一个 `Text` | 数值列是裸 `Decimal` / `Int` |

核心理由一条：**表是异质的，列是同质的**。语言里唯一的同质容器是 `List<T>`，
而 `T` 是静态的 —— 行式被迫把 `T` 退化成 `Text`，于是「这一列是数」只能靠运行期
重新解析。

### 1.2 为什么是枚举，不是五个并列字段

单变体记录（1.5）可以写成 `{ texts: List<Text>, ints: List<Int>, … }`，但那样
每列带四个空 `List`，而且**没有东西保证只有一个填了**。`match` 不穷尽，编译器
帮不上忙。泛型 `Column<T>` 更不行：语言没有泛型枚举的实例化。

**没有 `Bools` 变体**：CSV 没有布尔字面量，要布尔就写成 0/1 的 `Ints` ——
一个没有产生者的类型是死重量。

### 1.3 `Float` 列能做什么、不能做什么

`Column.Floats` 存在（类型提升可以产出它），但**不做 `Float` 求和**，见 §5.3。
`DataFrame` 的结构相等是可用的（1.2 的结构相等覆盖枚举 + 列表），所以
`csv_parse(csv_text(frame)) == Ok(frame)` 这句验收本身就是一条 `example`。

---

## 2. CSV：读什么、写什么

### 2.1 规则表

| 规则 | 决定 |
|---|---|
| 行尾**读** | `\r\n`、`\n`、**单独的 `\r`** 都接受 |
| 行尾**写** | **`\n`**（理由见 §9.1，不是笔误） |
| 引号位置 | 只在字段首字节有意义（RFC 4180）。裸字段中间的 `"` 是普通字符 |
| `""` 转义 | 引号字段里的 `""` 解成一颗 `"` |
| 引号内的行尾 | 是数据，原样保留；写回时这个字段会被加引号 |
| 表头 | 第一行。**允许空名、允许重名**；按名字找列取第一个 |
| 空字段 | 空 `Text`，不 trim、不特殊对待 |
| 空文件（0 字节） | 0 列 0 行的表；`csv_text` 写回去是 `""` |
| 列数不齐 | `RaggedRow(row, expected, found)`，不补、不截断 |
| BOM | 开头的 EF BB BF 跳过 |
| 非 UTF-8 | `NotUtf8(at)`，`at` 是出问题的字段的起始字节偏移 |
| 引号没闭合 | `UnterminatedQuote(at)` |
| 闭引号后还有字节 | `AfterQuote(at)` |

**序列化只在需要时加引号**：字段含 `,`、`"`、`\n` 或 `\r` 才加，内部的 `"`
写成 `""`。不加引号时一个字节都不动。

```text
fn csv_text(frame: DataFrame) -> Text
  intent "把表写成 CSV 文本。行尾一律 LF，引号只在需要时加，空表是空串。"
  example csv_text(DataFrame.Frame(["a", "b"], [Column.Texts(["1"]), Column.Texts(["2"])])) => "a,b\n1,2\n"
  example csv_text(DataFrame.Frame(["a"], [Column.Texts(["1,2", "x"])])) => "a\n\"1,2\"\nx\n"
```

### 2.2 往返的两条性质

| 性质 | 形式 | 在哪验 |
|---|---|---|
| 语义往返 | `csv_parse(csv_text(frame)) == Ok(frame)` | `csv_round_trip` 的 example |
| 文本幂等 | `csv_text(parse(csv_text(frame))) == csv_text(frame)` | `csv_idempotent` 的 example |

文本往返**会规范化**：行尾统一成 `\n`、BOM 去掉、引号最小化。所以第二条写成
**幂等**而不是「逐字节等于输入」。

### 2.3 末尾空行

**不忽略**。`a,b\r\n` 是「表头 + 0 行」，`a,b\r\n\r\n` 是「表头 + 一行单字段空值」。

为什么不像 pandas 那样 `skip_blank_lines`：删掉末尾那个空行会**破坏单列表的
往返一致** —— 一个 1 列、1 行、值是空串的表写成 `"a\r\n\r\n"`，读回来就少了一行。
往返一致是这一包的验收，所以选它。代价是多列表里末尾多一个空行会报
`RaggedRow`（那确实是一行畸形数据，报出来比吞掉好）。

---

## 3. 类型提升：**CSV 不推断类型**

`csv_parse` 出来的表，**每一列都是 `Column.Texts`**。这不是偷懒：

| 推断会怎样 | 不推断 |
|---|---|
| `"007"` 变 `Int` 再写回去是 `"7"`，往返就不一致了 | 原样 `"007"` |
| `"1e5"` / `"0x10"` / `" 1.5"` 各该是什么？没有正确答案 | 原样是文本 |
| `""` 是 0、是缺失、还是空串？ | 是空串，不猜 |

要数就**显式**提升，一个函数一件事：

```text
column_to_decimals(name, col) -> Result<Column, TabularError>
column_to_ints(name, col)     -> Result<Column, TabularError>
column_to_floats(name, col)   -> Result<Column, TabularError>

frame_promote_decimal(frame, name) -> Result<DataFrame, TabularError>
frame_promote_int(frame, name)     -> Result<DataFrame, TabularError>
```

失败时返回**第几行**（`BadDecimalCell(name, row)` / `BadIntCell` / `BadFloatCell`），
因为要改的是那一行的数据。已经是目标类型的列原样返回；其它类型**不隐式转换**，
报 `NotTextColumn`。

```text
fn case_bad_cell() -> Bool
  intent "有一格不是数：报那一行，不做「跳过坏行」那种猜。"
  example case_bad_cell() => true
  otherwise → frame_promote_decimal(frame_unwrap_frame(csv_parse(text_bytes("r,v\neast,1\nwest,x\n"))), "v") == Err(TabularError.BadDecimalCell("v", 1))
```

---

## 4. 读表

| 函数 | 结果 |
|---|---|
| `frame_header(frame)` / `frame_columns(frame)` | 表头 / 全部列 |
| `frame_cols(frame)` | 列数（= 表头长度，表头是权威） |
| `frame_rows(frame)` | 行数（取第一列长度；0 列的表是 0 行） |
| `col_len(col)` | 一列有几个格子 |
| `frame_column(frame, name)` / `frame_column_at(frame, at)` | `Option<Column>`，找不到是 `None` |
| `text_at(col, row)` | 一格的文本形式（序列化走它） |
| `frame_with_column(frame, name, col)` | 换一列 |

---

## 5. 分组汇总

### 5.1 桶就是 `Map`

分组的桶是 `Map<Text, V>`（1.8 的现成容器，插入序遍历）。**输出的顺序是键首次
出现的顺序**，不是哈希序 —— 这让聚合结果可复现，example 能钉住整个结果而不必
先排序。

| 层 | 函数 |
|---|---|
| 列级 | `group_count(keys)`、`group_decimal(keys, values, mode)`、`group_int(keys, values, mode)` |
| 表级 | `frame_group_count(frame, key)`、`frame_group_decimal(frame, key, value, mode)`、`frame_group_int(frame, key, value, mode)` |
| 大文件 | `scan_table_count(bytes, key)`、`scan_table_decimal(bytes, key, value, mode)`、`scan_table_int(bytes, key, value, mode)` |

`mode`：**0 = 求和，1 = 最大，2 = 最小**。

```text
fn case_sum_decimal() -> List<Text>
  intent "东 10+20=30、西 5；顺序按首次出现。"
  example case_sum_decimal() => ["east=30.0000", "west=5.0000"]
  otherwise → groups_decimal_text(frame_unwrap(frame_group_decimal(sample_frame(), "r", "v", 0)))
```

`groups_decimal_text` / `groups_int_text` 把结果渲染成 `["k=v", …]`：**非空 `Map`
在 thesis 里写不成字面量**（期望值要在编译期求值，而 `map_put` 不在常量折叠的
名单里），所以例子通过一个渲染函数断言。

### 5.2 `Decimal` 与 `Int` 各一套，不做泛型

语言没有「数值类型」的约束（trait 不支持泛型 impl，4.3 已定）。写成一个泛型
`group_sum<T>` 需要在函数体里对 `T` 做加法，做不到。两套各十几行，比改语言便宜。

### 5.3 `Float` **不做**求和

`Float` 的加法**不可结合**：换个累加顺序就换答案，而 example 钉住的是**确定**的
答案。`Decimal` 与 `Int` 都是精确的。要加 `Float` 列就先 `column_to_decimals`
提升 —— 转换失败时人会知道那一列有什么问题。

### 5.4 三条边界

1. **两列必须一样长** → `LengthMismatch(name, left, right)`，不静默截断。
2. **键的 `Text` 就是桶名**，不 trim、不改大小写：`"北京"` 与 `"北京 "` 是两个桶。
3. **空表 → 空 `Map`**，不是错误。

---

## 6. 大文件：一趟扫描，不建整表

### 6.1 为什么

验收要的是「一个 1 GB 文件的**分组汇总**」。1 GB 先 `csv_parse` 成 `DataFrame`：
每格一个 `Text`，几千万个格子就是**好几 GB** —— 不是慢，是装不下；而且建表那一趟
对聚合一点用也没有。

`scan_table_decimal(source, key, value, mode)` 一趟扫描 `Bytes`：读字段、跳过不要
的列、把键解成 `Text`、把值**直接按字节解成 `Decimal`**（`decimal_from_bytes`，
不造中间 `Text`），喂进 `Map`。只保留桶（基数级内存）。

`key` / `value` 是**列下标**（0 起），不做「按列名」：按名字要先解析表头再查名字，
那是**表**的事，而这一条路径的存在理由就是**不建表**。下标越界报
`ColumnOutOfRange(index, count)`。

### 6.2 流式读取（`csv_stream_reader`）

`csv_parse` 要整个文件在内存里。`csv_stream_reader` 不用：

```text
pub fn csv_stream_reader(fs: Fs, rd: FileReader, buffered: Text, maxBytes: Int) -> Result<Cursor, IoError>
pub enum Cursor
  Cursor(line: Option<Text>, rest: Text)
```

每次调用返回**一条完整行**（原始文本，未解析）和**还没消费的缓冲**。下一次把
`rest` 传回去。`line` 是 `None` 表示 EOF。

**为什么缓冲要由调用方拿着**：引号字段可以跨行（`"a\nb"` 是一个字段），所以
「按 `\n` 切」是错的 —— 切点必须由扫描器说了算。切点判据就是它报不报
`UnterminatedQuote`：报了说明这一行还没读完，继续读；没报就切。

**内存是 O(单行 + 一块读缓冲)**，不是 O(文件)。`maxBytes` 是每次 `fs_read_chunk`
的上限；1 字节也能工作，只是调用次数多。

```text
fn collect(fs: Fs, rd: FileReader, buffered: Text, acc: List<Text>) -> List<Text>
  intent "把剩下的完整行都收进来；读到失败或 EOF 就停。"
  otherwise → match csv_stream_reader(fs, rd, buffered, 4096)
    Result.Err(_) → acc
    Result.Ok(cursor) → on_cursor(fs, rd, acc, cursor)

fn on_cursor(fs: Fs, rd: FileReader, acc: List<Text>, cursor: Cursor) -> List<Text>
  intent "有行就接上，None 就收尾。"
  otherwise → match cursor
    Cursor.Cursor(None, rest) → acc
    Cursor.Cursor(line, rest) → on_line(fs, rd, rest, acc, line)

fn on_line(fs: Fs, rd: FileReader, rest: Text, acc: List<Text>, line: Option<Text>) -> List<Text>
  intent "Some 接上再读，None 收尾。"
  otherwise → match line
    Option.Some(text) → more(fs, rd, rest, acc, text)
    Option.None → acc

fn more(fs: Fs, rd: FileReader, rest: Text, acc: List<Text>, text: Text) -> List<Text>
  intent "接上这一行，带着剩余缓冲继续。"
  let next = list_append(acc, text)
  otherwise → collect(fs, rd, rest, next)
```

**它不解析**：返回的是这一行的原始文本。要字段就再交给 `read_row`（同一个扫描器），
要整表就交给 `csv_parse`。这样流式与非流式共用一套引号规则，不会出现两份实现。

### 6.3 为什么 `csv_parse` 本身不是流式的

`csv_parse` 是**一个纯函数**：`Bytes → Result`。省掉的是**中间表**，不是**输入**
——它要整个文件在内存里。要常数内存就读 §6.2 的 `csv_stream_reader`，两者共用同一个
扫描器（`read_row`），所以引号规则只有一份实现。

### 6.4 两条路必须给出同一个答案

这不是口头保证，是三条可执行的断言：

| 断言 | 内容 |
|---|---|
| `decimal_paths_agree()` | 同一批文本，`decimal_from_text` 与 `decimal_from_bytes` 逐位一致 |
| `int_paths_agree()` | `text_to_int` 与 `int_from_bytes` 在一般范围内一致 |
| `paths_agree_decimal()` / `_int()` / `_max()` / `_count()` | 同一份 CSV，**表上**聚合与**一趟扫描**结果相同 |

实现 `decimal_from_bytes` 时这条断言抓到一个真差别：`decimal_from_text` 接受前导
`+`（`"+1.5"`），字节版一开始不认 —— 已修。

### 6.5 实测（与 Python 的 `csv` 模块对比）

两个规模，同一份数据形状（`id,region,note,amount`），同一台机器，同一块 SSD。

| 规模 | thesis（读 + 扫描 + 汇总） | Python（`csv` + `decimal.Decimal`） | 倍数 |
|---|---|---|---|
| 100 MB / 315.9 万行 | 14.3 s（三次 13.5 / 15.6 / 14.3） | 5.11 s | **2.7×** |
| 1 GB / 3053.7 万行 | **127.05 s** | **46.63 s** | **2.72×** |

- **结果逐分一致**：8 个桶的 `Decimal` 求和两侧完全相同（`19092953300.4000` 等）。
- 100 MB 上一次「只读文件」是 **0.3 s**，所以几乎全部时间在扫描与聚合。
- **内存不一样**：thesis 把整个文件读进内存（1 GB 文件 → 峰值 RSS **2054 MB**，
  含解析期间的对象），Python 的 `csv` 逐行流式读、内存是常数级。这是
  「不做流式读取」的直接代价，如实记在这里。
- 结论：**同一量级**（2.7 倍），满足 ROADMAP-DETAIL §8 的「与主流数据帧库同一
  量级」。没有更快，原因两条：`Bytes` 上的逐字节扫描是普通函数调用（Python 的
  `csv` 是 C 实现的状态机），以及每行一个 `Text` 的键列分配。

---

## 7. Arrow / Parquet：**未接**

### 7.1 三个硬事实

| 事实 | 后果 |
|---|---|
| **本机没有任何 Arrow 或 Parquet 库**（`arrow` / `parquet` 都找不到；vcpkg、conan 也没有） | 没有东西可链，`library "…"` 一写就是链接期 `T0467` |
| **4.1 的跨界白名单只有 `Int` / `Float` / `Bool` / `Bytes` / `Text`** | Arrow C Data Interface 是**结构体套指针 + 释放回调**，5 种类型一种都装不下 |
| CI 里也没有 Arrow | 「本机能跑、CI 跑不了」的依赖等于没有 |

第二条是**接口设计**的约束，不是环境问题：

```c
struct ArrowArray {
  int64_t length, null_count, offset, n_buffers, n_children;
  const void **buffers;            // 指针的指针
  struct ArrowArray **children;    // 结构体数组
  struct ArrowArray *dictionary;
  void (*release)(struct ArrowArray *);   // 函数指针
  void *private_data;
};
```

### 7.2 接口形状：句柄 + 存取函数

唯一能让 5 种类型过边界、又保持「指针只在调用期间有效」不变的办法是**句柄**：
把 `arrow::Table*` 藏在 C 一侧的表里，thesis 一侧拿一个 `Int`。

```thesis-sketch
extern fn tabular_parquet_open(ffi: Foreign, path: Text) -> Int
  library "thesis_arrow"
  symbol "thesis_tabular_parquet_open"

extern fn tabular_table_columns(ffi: Foreign, table: Int) -> Int
extern fn tabular_table_rows(ffi: Foreign, table: Int) -> Int
extern fn tabular_column_kind(ffi: Foreign, table: Int, column: Int) -> Int
extern fn tabular_table_name(ffi: Foreign, table: Int, column: Int) -> Text
extern fn tabular_column_texts(ffi: Foreign, table: Int, column: Int) -> Bytes
extern fn tabular_column_ints(ffi: Foreign, table: Int, column: Int) -> Bytes
extern fn tabular_column_decimals(ffi: Foreign, table: Int, column: Int) -> Bytes
extern fn tabular_table_close(ffi: Foreign, table: Int) -> Unit
```

**列一次拿一整段 `Bytes`，不逐格调用**：一千万行时逐格跨边界是一千多万次调用。
`List<Int>` 的每元素 8 字节 `i64`、`Decimal` 的 16 字节 `{i64, i64}` 都是连续存储，
所以列缓冲区可以整段过。

上层 API 的形状（**现在不写**，因为 example 会真的去读文件）：

```thesis-sketch
fn parquet_read(ffi: Foreign, path: Text) -> Result<DataFrame, TabularError>
fn parquet_write(ffi: Foreign, path: Text, frame: DataFrame) -> Result<Unit, TabularError>
```

**`DataFrame` 是交换类型，CSV 与 Parquet 是它上面的两个编解码器** —— 所有验收都是
对 `DataFrame` 的，所以 Parquet 接上之后不需要重写任何分组/聚合代码。

### 7.3 接入计划（五步）

| 步 | 内容 | 验收 |
|---|---|---|
| 1 | C 垫片 `cpp/tests/support/thesis_arrow.cpp`：句柄表 + §7.2 的 15 个 `extern "C"` | 10000 次 open/close 后句柄表回到 0 |
| 2 | 加 §7.2 的两个上层函数，`library "thesis_arrow"` | 有 Arrow 时往返通过，无 Arrow 时按 `THESIS_ARROW=1` 分路跳过 |
| 3 | 断言 `List<Int>` / `List<Decimal>` 的布局就是列缓冲 | 运行期断言 + 解出来的数值与 `list_get` 逐个相等 |
| 4 | 同一份 `DataFrame` 走 CSV 与走 Parquet，逐格相等 | 「往返一致」在两种格式上的统一形式 |
| 5 | CI 用 vcpkg 装 Arrow 跑第 2–4 步；装不上就整步跳过并**明确标注未测** | 不许「有时绿」 |

### 7.4 代码里的「未接」是可读的

```text
fn parquet_available() -> Bool
  intent "Parquet / Arrow 接上了没有。现在恒为 false。"
  example parquet_available() => false
  otherwise → false

fn tabular_formats() -> List<Text>
  intent "这个库现在支持哪些格式。parquet 不在里面。"
  example tabular_formats() => ["csv"]
```

`tests/tabular.cpp` 有一条断言就是「`parquet_available()` 必须是 false」——
**未接这件事是被测的**，不是被忘掉的。

---

## 8. 已知不做

| 不做 | 为什么 |
|---|---|
| **SQL** | 一门查询语言要词法、语法、类型推断、计划、优化。7.5 要的是「一个能算数的表」，入口是**函数**：`frame_group_decimal(frame, "r", "v", 0)` 的意图一眼看得懂，`"SELECT region, SUM(amount) …"` 要靠字符串解析 |
| **join（完全不做）** | 完整 = 内外左右半反 + 多键 + 非等值 + 笛卡尔展开。它需要**行级**中间结构，而这一包唯一的大文件路径是**列级**一趟扫描；放一起会让「1 GB 能跑」退化成「只有聚合能跑」 |
| **流式读取** | §6.2 |
| **CSV 类型推断** | §3 |
| **缺失值 / null（NA）** | CSV 里 `""` 既可能是空串也可能是缺失。要表达缺失得上 `Option<T>` 列，那会让**每一条**聚合多一次 `match` |
| **多层列索引 / 层次表头** | 表头就是 `List<Text>` |
| **`Float` 求和** | §5.3 |
| **CSV 方言**（`;` 分隔、别的引号字符） | 只做 RFC 4180；`;` 方言要一套方言描述符 |
| **`DataFrame` 的 `==` 之外的比较** | 相等可用（结构相等），没有「表小于表」 |
| **列级统计缓存 / 索引** | 没有查询计划就没有地方用它 |
| **Arrow / Parquet** | §7 |

---

## 9. 撞到的编译器缺口（如实记录）

写这个库时撞到三件编译器的事，都**记下来而不是绕过不提**。它们不是 7.5 的
bug（这一包不改编译器源码），但每一个都改变了这里的写法。

### 9.1 没有 `\r` 转义 → 写出用 `\n`

`cpp/src/thesis/lexer.cpp` 的 `readEscaped` 只处理 `\n` `\t` `\"` `\\` `\{`；
**`"\r"` 会静默变成一个字母 `r`**（走 `default` 分支把下一个字符原样塞进去）。
实测：`len(text_bytes("\r\n")) == 2`，但 `bytes_at(…, 0)` 是 **114**（`'r'`）。

后果直接决定了 §2.1 的那一行：**写出 `\r\n` 就等于让这个库自己的 example 写不出
期望值**（期望值要在编译期求值，而 CR 只能从 `text_from_codepoint(13)` 来，那不是
常量折叠的名单里的东西）。所以：**输入宽（三种行尾都收），输出用 `\n`**。

要造 CR 的测试数据只能 `codepoint(13)`（库里的助手）：

```text
fn codepoint(cp: Int) -> Text
  intent "把一个码点编成 UTF-8 文本。"
  example codepoint(65) => "A"
  otherwise → match text_from_codepoint(cp)
    Result.Ok(one) → one
    Result.Err(cause) → ""
```

```text
fn codepoint(cp: Int) -> Text
  intent "把一个码点编成 UTF-8 文本。测试数据只能这么造：语言没有反斜杠 r 转义。"
  example codepoint(65) => "A"
  otherwise → match text_from_codepoint(cp)
    Result.Ok(one) → one
    Result.Err(cause) → ""
```

### 9.2 循环体里不能建带注解的空列表

```text
fn f(n: Int) -> Int
  let i = 0
  while i < n
    let xs: List<Int> = []      # ← 报「无法推断值的完整类型（空集合需要注解或上下文）」
    i = i + 1
  otherwise → 0
```

函数体里可以（`let xs: List<Int> = []` 在 `while` 之前就行），循环体里不行。
所以每一列都从一个**函数级**的 `let` 起手：`transpose` 拆成
`transpose_col(rows, c)`，每次调用建一个列的累加器。

### 9.3 模块不能返回内建错误枚举 → 库只能是单文件

**最小复现**：一个模块里只要有一个函数的返回类型是 `Result<_, 内建错误枚举>`
（`TextError`、`IoError`、`PathError`……），**import 它就崩**：

```text
F:/probe/src/main.ths: 后端 bug:没有布局的枚举 TextError
```

`text_from_bytes`、`text_from_codepoint`、`fs_read` 都触发。所以
`examples/tabular.ths` **不能**被别的程序 `import` —— 它和 2.6 的 `json.ths` 一样
只能「单文件既是库也是示例」。这也是基准程序把库和 `main` 拼成一个文件的原因。

### 9.4 `text_from_codepoint` 单独用会崩后端

一个**只有** `text_from_codepoint`、没有 `text_from_bytes` 的文件，`thesis check`
直接报后端 bug：

```text
F:/probe/r1.ths: 后端 bug:没有布局的枚举 TextError
```

最小复现：

```text
fn g() -> Text
  intent "只用一次 text_from_codepoint。"
  example g() => "A"
  otherwise → match text_from_codepoint(65)
    Result.Ok(v) → v
    Result.Err(cause) → ""
```

再往同一个文件里放**任意**一个 `text_from_bytes` 的调用就好了（`text_from_bytes`
那条内建的签名会把 `TextError` 的布局登记进去）。`examples/tabular.ths` 恰好两条
都用，所以它不撞 —— 但这也是**为什么这里的 `codepoint` 只能用 `text` 块写进文档**，
而不能像别的函数那样贴成能编译的 `thesis` 块。

---

## 10. 函数总表

| 类别 | 函数 |
|---|---|
| 类型 | `DataFrame`、`Column`、`TabularError` |
| 解析 | `csv_parse`、`error_of_parse`、`error_text` |
| 序列化 | `csv_text`、`csv_quote`、`csv_line`、`csv_row_line` |
| 往返 | `csv_round_trip`、`csv_idempotent` |
| 读表 | `frame_header`、`frame_columns`、`frame_cols`、`frame_rows`、`col_len`、`frame_column`、`frame_column_at`、`text_at`、`frame_with_column`、`column_index` |
| 类型提升 | `column_to_decimals`、`column_to_ints`、`column_to_floats`、`frame_promote_decimal`、`frame_promote_int` |
| 字节 → 数值 | `decimal_from_bytes`、`int_from_bytes` |
| 列级聚合 | `group_count`、`group_decimal`、`group_int`、`pick_decimal`、`pick_int`、`groups_decimal_text`、`groups_int_text` |
| 表级聚合 | `frame_group_count`、`frame_group_decimal`、`frame_group_int` |
| 大文件 | `scan_table_count`、`scan_table_decimal`、`scan_table_int` |
| 格式 | `parquet_available`、`tabular_formats` |

---

## 11. 怎么跑

```text
thesis test examples/tabular.ths        # 244 条 example
thesis test --leak-check examples/tabular.ths
ctest --test-dir cpp/build -R tabular   # 端到端验收（含非 UTF-8 与十万行）
```

真的 1 GB 实测（默认跳过，需要自己准备文件）：

```text
set THESIS_TABULAR_BENCH=F:\wt\bench\big.csv
ctest --test-dir cpp/build -R tabular
```
