# 表格数据：设计稿（工作包 7.5）

状态：**草稿（2026-11-18）**，先于实现。格式照
[numeric-design.md](numeric-design.md) / [const-design.md](const-design.md)：
理由写在这里，代码里只留结论。

这一包落的是**表格数据的读写与分组汇总**：`DataFrame`（列式数据帧）、CSV
编解码、按列分组求和/计数/最值，以及为 Arrow / Parquet 留的接口形状。

**「经 4.1 接 Arrow / Parquet」这一半现在做不了**，理由见 §6：本机没有任何
Arrow 或 Parquet 库，而且 4.1 的跨界类型白名单（`Int` / `Float` / `Bool` /
`Bytes` / `Text`）装不下 Arrow C Data Interface 的**结构体套指针**。所以那一条
只做到「接口形状 + 可执行的接入计划 + 为什么现在做不了」，并明确标注未接。

---

## 1. 要解决的问题

`ROADMAP.md` 阶段 7 是「脚本与数据」，7.4 解决了**算得对不对**（`Decimal` /
`BigInt` / `FloatArray`）。7.5 解决的是**数据从哪来、算什么**：

| 场景 | 今天写不了 / 写起来是错的 | 缺什么 |
|---|---|---|
| 读一份导出的报表、日志、CSV | 只能自己手写 `text_split` 按摩，遇引号、内嵌逗号、内嵌换行就错 | 一个**正确的** CSV 解析器 |
| 写一份给人打开的 CSV | 拼字符串时忘了给含逗号的字段加引号，表格就错列了 | 一个**保守的** CSV 序列化器 |
| 「按地区汇总销售额」 | 没有「列」这个概念；`List<List<Text>>` 每取一格都要解引用 + 重新解析数字 | 列式数据帧 + 按列分组 |
| 处理 1 GB 的导出文件 | 解析所有格子成字符串再逐个求和，内存与时间都翻几倍 | 一趟扫描的聚合路径 |

三条都不是「语法不方便」，是**算错**或**算不出来**。这就是 7.5 的立足点。

### 1.1 这一包为什么是「库」而不是「内建」

`examples/json.ths`（2.6）已经立了先例：**一个 `.ths` 文件既是库也是示例**，
`intent` 与 `example` 就是它的规格。7.5 照办，理由有三条：

1. **不需要碰编译器。** 表格数据没有一个操作是「语言层」的——它全是循环、`match`
   和 `Map`。把它做成内建，等于把 `runtime/` 变成第二个标准库，而 `ROADMAP.md`
   §1.2 第 2 条（自足）要求的是**用 thesis 自己写库**，不是往运行时里塞。
2. **例子即验收。** CSV 的每条边界规则（引号、CRLF、空字段、非 UTF-8）都能写成
   一条 `example`，跑 `thesis test` 就验了。内建的边界只能靠 C++ 单测，而那正是
   「例子是规格」想消灭的东西。
3. **性能路径可以自己选。** §5 的聚合路径和 §4 的建表路径在库里能分开写；做成
   内建就必须在 C++ 里也分开，两处容易走岔。

**代价（如实记）：** 库是**解释进编译产物**的，没有「调用边界」。所以每一个
公开函数都必须自己保证「形参只读、局部变量累加」，否则 O(n²) 会重新出现
（2.6 的教训，见 §7.3）。

---

## 2. `DataFrame` 的类型设计

### 2.1 结论：**列式**，一列一个 `Column` 枚举

```thesis
enum Column
  Texts(items: List<Text>)
  Ints(items: List<Int>)
  Decimals(items: List<Decimal>)
  Floats(items: List<Float>)
  Bools(items: List<Bool>)

enum DataFrame
  Frame(header: List<Text>, columns: List<Column>)
```

两条约束写在类型里，不写在文档里：

- **列数 = 表头长度**，**每列行数相同**。`DataFrame` 的两个字段是一起构造的，
  所以「不齐」只可能来自构造点；`frame_check` 是唯一允许建立不一致状态的地方，
  它返回 `Result`。
- **一个列的存活变体只有一个**。`Column` 是枚举而不是「五个字段加一个标签」，
  所以 `match` 是穷尽的，不会出现「`texts` 和 `ints` 都填了，谁说了算」。

### 2.2 为什么列式而不是行式

先看两种形状在**要做的事**上的差别。「按地区汇总销售额」= 取一列做键、一列做值：

| | 行式 `List<List<Text>>` | 列式 `List<Column>` |
|---|---|---|
| 取「地区」这一列 | 每行一次 `list_get(row, 1)`，**n 次**解引用 + `Text` 元素 | 一次 `list_get(columns, 1)`，拿到 `List<Text>` 整体 |
| 取「销售额」这一列并求和 | 每行再 `list_get`，再 `decimal_from_text` | 拿到 `List<Decimal>`，**已经是数**了 |
| 一列的类型 | 只能 `Text`（行是异质的） | 每列一个具体类型，聚合不用重新解析 |
| 内存 | 每行一个 `List` 头（约 40 字节）+ 每格一个 `Text` | 每列一个 `List` 头；数值列是裸 `Decimal`/`Int`，没有 `Text` |
| 加一列 | 每行都要动 | 追加一个 `Column` |

结论是**列式**。核心理由只有一条：**表是异质的，列是同质的**。语言里唯一的
同质容器是 `List<T>`，而 `List<T>` 的 `T` 是**静态**的——行式被迫把 `T` 退化成
`Text`，于是「这一列是数」这件事只能靠运行期重新解析。列式让 `T` 保持具体，
聚合就是一次 `for x in items`。

第二条理由：**分组汇总的形状本来就是列的**。分组是「键列 → 桶」，汇总是
「值列 → 每桶一个数」。行式要把两列都拆成 n 次随机访问，列式是两次顺序遍历。

### 2.3 为什么是 `Column` 枚举，不是五个并列字段

否掉的候选：

| 候选 | 为什么不用 |
|---|---|
| `enum Column` + 五个变体 | **选它** |
| 记录 `{ texts: List<Text>, ints: List<Int>, … }`（单变体枚举当结构体，1.5） | 每个列带四个空 `List`（每个 `List` 头约 40 字节），而且**没有东西保证只有一个填了**。读者要读文档才知道「看 `kind` 字段」。`match` 不穷尽，编译器帮不上忙 |
| 泛型 `Column<T>` | 语言**没有泛型枚举的实例化**（`ROADMAP.md` §10 第 12 条：泛型只做到够写集合和派生）。`List<Column<T>>` 需要存在类型，那是另一门语言的中心问题 |
| 全部 `List<Text>` | 那是 CSV 的形状，不是数据帧的形状。见 §2.2；而且一次求和要对 n 个格子做 `decimal_from_text` |
| 每列单独一个 `List`，表是五个可选字段 | 同「记录」那条，且「有几列」变成运行期的事 |

`Column` 枚举的形状和 `examples/json.ths` 的 `Json` 是同一个套路
（`Json.Array(items: List<Json>)`），那个形状在 1.6 的递归类型上已经跑通了，
所以这里不引入任何新的类型层要求。

### 2.4 CSV 图层与类型层是分开的

**CSV 没有类型。** `parse` 出来的表，**每一列都是 `Column.Texts`**。

这不是偷懒，是这一包最重要的一条设计：**`csv_parse` 不做类型推断。**

| 推断会带来的问题 | 不推断的结果 |
|---|---|
| `"007"` 推断成 `Int` 再写回去是 `"7"`，往返就不一致了 | 原样是 `"007"`，逐字节一致 |
| `"1e5"` / `"0x10"` / `" 1.5"` 各自该是什么？没有正确答案 | 原样是文本，要数就显式转 |
| `""`（空字段）是 `Decimal` 的 0、还是缺失、还是空串？ | 是空串 `""`，不猜 |
| 「往返一致」这条验收会变成「往返一致到某一个规范化形式」 | 验收就是**逐字节**的 |

类型提升**显式**做，一个函数一件事：

```text
column_to_decimals(col, on_error) -> Result<Column, ColumnError>
column_to_ints(col, on_error)     -> Result<Column, ColumnError>
column_to_floats(col, on_error)   -> Result<Column, ColumnError>
```

失败时返回**第几行**（`ColumnError.BadCell(row: Int, text: Text)`），因为要改的是
那一行的数据。

### 2.5 `DataFrame` 是**交换类型**，CSV 与 Parquet 是它上面的两个编解码

这一条决定了整个 API 的形状，也是 Arrow/Parquet 那一半的接入点：

```text
             ┌───────────────┐
   CSV  ──►  │   DataFrame   │  ──►  CSV
 Parquet ─►  │ (header+列)   │  ──►  Parquet
             └───────────────┘
                     │
                 分组汇总
```

所有验收都是**对 `DataFrame` 的**，不是对某个格式的。所以「CSV 往返一致」和
「Parquet 往返一致」是**同一个性质的两个实例**——Parquet 接入之后不需要重写
任何分组/聚合代码，只多一个编解码各两个函数。

---

## 3. CSV 读写规则

照 **RFC 4180**，加上现实文件里一定会遇到的三件事（BOM、`\n` 行尾、行尾空行）。

### 3.1 解析：状态机只有两个状态

一次扫描，游标在 `Bytes` 上走（**不在 `Text` 上**）。理由同 2.6：`Text` 的下标是
码点，而 `text_slice` 每次都从头走一遍，逐字符扫会变成 O(n²)。

每个字段的算法：

```text
看首字节：
  '"'  → 引号字段：一直吃到「不跟在引号后面的那个引号」为止；
         期间 """ 是转义出来的一颗引号；, 和 换行 都是普通字符。
  其它 → 裸字段：吃到 , 或 行尾 或 文件尾 为止。
字段结束之后必须是 , 或 行尾 或 文件尾，否则报错。
```

| 规则 | 决定 |
|---|---|
| 引号位置 | **只在字段首字节有意义**（RFC 4180）。裸字段中间的 `"` 是普通字符：`a"b` 是三个字符 |
| `""` 转义 | 引号字段里的 `""` 解成一颗 `"`。单个未配对的 `"` 之后到字段结束是非法的 → `UnterminatedQuote` |
| 行尾 | `\r\n`、`\n`、**单独的 `\r`** 都接受（Excel 在 Mac 时代的产品里两种都有） |
| 序列化行尾 | **`\r\n`**（RFC 4180）。解析接受三种、写出只有一种，这样「我们写出的文件」是可预测的 |
| 引号内的行尾 | 是**数据**，原样保留（`\r` 和 `\n` 都留）。写回时这个字段会被加引号 |
| 表头 | 第一行。**允许空名、允许重名**；按名字找列时取**第一个**同名列。不拒绝的理由：真实文件的表头经常有空格列名和重复列名，拒绝只会让人去改输入 |
| 空字段 | `""`（长度 0 的 `Text`）。**不 trim、不特殊对待** |
| 空文件（0 字节） | 空表：0 列、0 行。`csv_text` 写回去是 `""` |
| 行尾空行 | **忽略**。`a,b\r\n1,2\r\n` 和 `a,b\r\n1,2` 解析结果相同（一个末尾空行不产生幽灵行） |
| 中间的空行 | **不忽略**，是一行单字段空值（`""`）。理由：它在行数上是有意义的，静默丢掉会让「第几行」对不上 |
| 列数不齐 | `CsvError.RaggedRow(row: Int, expected: Int, found: Int)`。不补、不截断 |
| BOM | 文件开头的 `EF BB BF` **跳过**。不跳的话第一个表头名字会带三颗看不见的字节 |
| 非 UTF-8 | `CsvError.NotUtf8(at: Int)` —— `at` 是**字节偏移**。`Bytes` 什么都收，`Text` 只收合法 UTF-8，所以在造 `Text` 的那一刻校验（2.3 的 `fs_read` 是同一条规则） |
| 结尾没有行尾 | 合法。`a,b\r\n1,2` 是 2 行 |

### 3.2 序列化：**保守地加引号**

一个字段**当且仅当**下面任一条成立时加引号并转义：

1. 含 `,`
2. 含 `"`
3. 含 `\r` 或 `\n`
4. **是第一个字段且非空、且整串恰好等于 `""`** —— 不需要，见下

（第 4 条不存在；上面三条就是全部。）

- 加引号时，内部的 `"` 写成 `""`。
- 不加引号时，**一个字节都不动**（不 trim、不改空格）。
- 每行以 `\r\n` 结束，**包括最后一行**（RFC 4180 允许也可以不写；写了让 `cat`
  和 `tail` 的行为一致）。
- 空表写成 `""`（0 字节）。

**为什么是「保守」而不是「最小」：** 只给需要的地方加引号，读的人看见引号就知道
「这里面有特殊的字节」。如果全都加引号，引号就失去信息量了。

**为什么不做 `""` 的歧义处理：** 一个**空**字段写成 `""`（两个引号）还是空？
两者解析出来都是空串，**往返一致**（验收要的是这个）。但 `csv_text` 只写空的
那个（0 字节），因为 `""` 在裸字段位置会被解析成一个**空引号字段**——两者等价，
没必要写多余的字节。

### 3.3 往返的两条性质

```text
A. 语义往返：csv_parse(csv_text(frame)) == Ok(frame)          ← 验收①
B. 文本往返：csv_text(csv_parse(b)) 与 b 等价（同一张表）        ← 更强的自证
```

A 对**任何**由 `csv_parse` 造出来的表成立（因为它只造 `Texts` 列）。
B 不成立的部分需要写清楚：`csv_text(csv_parse(b))` 会
**规范化**行尾（→`\r\n`）、**去掉** BOM、**去掉**末尾空行、**最小化**引号。
所以 B 的正确写法是**幂等**：

```text
C. csv_text(csv_parse(csv_text(frame))) == csv_text(frame)     ← 幂等，可测
```

A 和 C 一起，就是「往返一致」的全部内容。

---

## 4. 分组汇总

### 4.1 分组的键是 `Text`，桶是 `Map`

`Map<Text, V>` 是语言里现成的、插入序的关联容器（1.8），键要求可结构比较——
`Text` 可以。**分组的桶就是 `Map`**，不新造类型。

插入序遍历有一个具体好处：**输出的顺序是「首次出现的顺序」**，而不是哈希序。
这让聚合结果**可复现**（example 能钉住它），也让 `List<Group>` 的输出跟输入
的直觉一致。

### 4.2 六种聚合，两种数值类型

ROADMAP-DETAIL 只要求「分组汇总」，实现上按「键列 + 值列」拆：

| 函数 | 结果 | 空桶 |
|---|---|---|
| `group_count(keys)` | `Map<Text, Int>` | 不会出现（桶由键建立） |
| `group_sum_decimal(keys, values)` | `Map<Text, Decimal>` | — |
| `group_max_decimal` / `group_min_decimal` | `Map<Text, Decimal>` | — |
| `group_sum_int(keys, values)` | `Map<Text, Int>` | — |
| `group_max_int` / `group_min_int` | `Map<Text, Int>` | — |

**为什么 `Decimal` 和 `Int` 各一套，而不是泛型 `group_sum<T>`：** 语言没有
「数值类型」的约束（`trait` 不支持泛型 impl，4.3 已定）。写成一个泛型函数需要
在函数体里对 `T` 做加法，那要有 `+` 的类型约束——做不到。两套各六行，比把
语言改一处便宜得多。

**`Float` 不做求和。** 理由：`Float` 的求和**不可结合**，换个加法顺序就换答案；
而 example 钉住的是**确定**的答案。`Decimal` 是精确的（7.4 §2.2），`Int` 是精确的
（溢出回绕是写死的规则）。**要加 `Float` 列就先用 `column_to_decimals` 转**，
转换失败时人会知道那一列有什么问题。

### 4.3 三条边界规则

1. **键列与值列一样长** → 否则 `GroupError.LengthMismatch`，不静默截断。
2. **键的 `Text` 就是桶的名字**，不 trim、不改大小写。`"北京"` 和 `"北京 "` 是两个桶。
3. **空表** → 空 `Map`（不是错误）。

### 4.4 「最值」的空桶与 `Decimal` 的比较

`max`/`min` 需要一个初值。`Decimal` 没有 `Option` 之外的「无」——所以：
**桶一建立就用第一个值做初值**，之后只做 `>`/`<` 比较。这样不需要
「负无穷」这种哨兵（1.9 就是去哨兵的那一包）。

`Decimal` / `Int` 的比较都是精确的（7.4 §2.7），所以 `max` 的答案唯一。

---

## 5. 大文件路径：一趟扫描，不建整表

### 5.1 问题

验收②要的是「一个 1 GB 文件的**分组汇总**」。而 1 GB CSV 如果先
`csv_parse` 成 `DataFrame`：

- 每个格子一个 `Text`。按平均 8 字节格子、`Text` 头约 24 字节 + 分配开销，
  **几千万个格子 → 好几 GB**。这不是「慢」，是**装不下**。
- 即使装得下，建表的那一趟扫描（分配 + 填列）对聚合一点用也没有。

### 5.2 答案：`scan_table_decimal(source, key, value, mode)`

一个函数，**一趟扫描 `Bytes`**：读字段、跳过不要的列、把键字段解成 `Text`、
把值字段解成 `Decimal`、喂进 `Map`。

```text
scan_table_decimal(source: Bytes, key: Int, value: Int, mode: Int)
    -> Result<Map<Text, Decimal>, TabularError>
scan_table_int(source: Bytes, key: Int, value: Int, mode: Int)
    -> Result<Map<Text, Int>, TabularError>
scan_table_count(source: Bytes, key: Int) -> Result<Map<Text, Int>, TabularError>

mode: 0 = 求和，1 = 最大，2 = 最小
```

（设计稿这里原写作 `csv_group_sum_decimal(...)` 一族、错误类型原名 `CsvError`；
实现时收成一个 `mode` 参数、错误类型统一成 `TabularError`，名字也对齐成
`scan_table_*` —— 理由是同一个扫描循环不该抄三遍。）

- `key` / `value` 是**列下标**（0 起）。不做「按列名」。理由：按名字要先解析表头
  再查名字，那是**表**的事；这一条路径的存在理由就是**不建表**。
- 只保留 `Map` 里的桶（桶的数量是「地区的个数」量级，不是行数量级）。
- 值字段**直接按字节解析成 `Decimal`**，不经过 `Text`：这样每个值格子省两次分配。
  代价是这条路要自己的「字节 → Decimal」转换（§5.4）。
- 同样有 `csv_group_sum_int` / `csv_group_count` / `csv_group_max_decimal` 等。

### 5.3 为什么这不算「流式读取」

`ROADMAP.md` 把「流式读取」列进**已知不做**。这一条要划清：

| | 流式读取（不做） | 本节的扫描（做） |
|---|---|---|
| 输入 | 文件句柄 + `Read` 接口 | **已经在内存里的 `Bytes`** |
| API | 每次取一行 / 一个回调 | 一个函数调一次，返回结果 |
| 状态 | 调用方持有游标 | 没有游标，没有句柄，没有生命周期 |
| 内存 | O(1) 输入 | O(文件大小) —— **和 `fs_read_bytes` 一样** |

所以它是**一个纯函数**：`Bytes → Result`。它省掉的是**中间表**，不是**输入**。
真正的流式读取（10 GB 文件不读进内存）要等「资源是二等值」的设计
（[concurrency-memory-design.md](concurrency-memory-design.md) §9），不在这一包。

### 5.4 字节 → `Decimal` 的内联解析

`decimal_from_text` 吃的是 `Text`。大文件路径上每格造一个 `Text` 是主要开销之一，
所以在库内部写一个 `decimal_from_bytes(bytes, from, to) -> Option<Decimal>`：

- 只认 `-`、数字、`.`（和 `decimal_from_text` 同一套规则：**小数位 ≤ 4**、
  整串消费、不认指数/千分位/空白）。
- 用 `Int` 累加缩放整数，最后拼 `Decimal`。**边界**（`|值| ≤ 1e14`）在这里判，
  越界 → `None`。

**这一条必须和 `decimal_from_text` 给出同一个答案**（否则「小文件走 `Text`、
大文件走 `Bytes`」会出现两个结果）。验收里有一条对拍：随机 1000 个数的两种
路径逐位相等。

---

## 6. Arrow / Parquet：接口形状、接入计划、为什么现在做不了

### 6.1 现状：三个硬事实

| 事实 | 后果 |
|---|---|
| **本机没有任何 Arrow 或 Parquet 库** | 没有东西可链。`library "arrow"` 一写，链接期就是 `T0467` |
| **4.1 的跨界白名单只有 `Int` / `Float` / `Bool` / `Bytes` / `Text`** | Arrow 的 C Data Interface 是**结构体套指针 + 释放回调**，5 种类型一种都装不下 |
| **CI 里没有 Arrow** | 即使本机装了，`windows.yml` 也没有它；「有时能链接」的依赖会悄悄腐烂 |

第二条要展开说，它是**接口设计**的约束，不是环境问题：

```c
// Arrow 的 C Data Interface（arrow/c/abi.h）——这是 Parquet 的落点
struct ArrowArray {
  int64_t length;
  int64_t null_count;
  int64_t offset;
  int64_t n_buffers;
  int64_t n_children;
  const void **buffers;        // ← 指针的指针
  struct ArrowArray **children; // ← 结构体数组
  struct ArrowArray *dictionary;
  void (*release)(struct ArrowArray *);  // ← 函数指针
  void *private_data;
};
```

`4.1` 的规则是「C 一侧拿到的指针只在调用期间有效，能跨过去的只有那 5 种类型」。
`ArrowArray` 是 8 个字段、含函数指针、含嵌套数组——**不能按值过边界**。

### 6.2 接口形状：**句柄 + 存取函数**，不是结构体

唯一能让 5 种类型过边界、又保持「只在调用期间有效」不变的办法是**句柄**：
把 `ArrowArray` / `ArrowSchema` / `arrow::Table*` 藏在 C 一侧的一张表里，
thesis 一侧拿一个 `Int`（表里的下标）。

```thesis-sketch
# ---- 入口：读 ----
extern fn tabular_parquet_open(ffi: Foreign, path: Text) -> Int
  library "thesis_arrow"
  symbol "thesis_tabular_parquet_open"

# 返回列数；<0 是错误码（和 IoError 的 errorCode 同一条约定，2.3）
extern fn tabular_table_columns(ffi: Foreign, table: Int) -> Int
  library "thesis_arrow"
  symbol "thesis_tabular_table_columns"

extern fn tabular_table_rows(ffi: Foreign, table: Int) -> Int
  library "thesis_arrow"
  symbol "thesis_tabular_table_rows"

# 列的类型：0=Text 1=Int 2=Decimal 3=Float 4=Bool；<0 是错误
extern fn tabular_column_kind(ffi: Foreign, table: Int, column: Int) -> Int
  library "thesis_arrow"
  symbol "thesis_tabular_column_kind"

extern fn tabular_table_name(ffi: Foreign, table: Int, column: Int) -> Text
  library "thesis_arrow"
  symbol "thesis_tabular_table_name"

# 取一整列。返回**列缓冲区的字节**（和 7.4 的 floatarray_bytes_view 同一个套路：
# 借用，只在这次调用之后有效，立刻解成 List）
extern fn tabular_column_texts(ffi: Foreign, table: Int, column: Int) -> Bytes
  library "thesis_arrow"
  symbol "thesis_tabular_column_texts"

extern fn tabular_column_ints(ffi: Foreign, table: Int, column: Int) -> Bytes
  library "thesis_arrow"
  symbol "thesis_tabular_column_ints"

extern fn tabular_column_decimals(ffi: Foreign, table: Int, column: Int) -> Bytes
  library "thesis_arrow"
  symbol "thesis_tabular_column_decimals"

extern fn tabular_table_close(ffi: Foreign, table: Int) -> Unit
  library "thesis_arrow"
  symbol "thesis_tabular_table_close"

# ---- 入口：写 ----
extern fn tabular_parquet_begin(ffi: Foreign, path: Text, columns: Int) -> Int
extern fn tabular_table_header(ffi: Foreign, table: Int, column: Int, name: Text) -> Unit
extern fn tabular_column_put_texts(ffi: Foreign, table: Int, column: Int, data: Bytes, count: Int) -> Unit
extern fn tabular_column_put_ints(ffi: Foreign, table: Int, column: Int, data: Bytes, count: Int) -> Unit
extern fn tabular_column_put_decimals(ffi: Foreign, table: Int, column: Int, data: Bytes, count: Int) -> Unit
extern fn tabular_parquet_commit(ffi: Foreign, table: Int) -> Int
```

**为什么列一次拿一整段 `Bytes`，不是一行一个函数：** 一次跨边界调用有固定开销；
`tabular_table_rows` 是一千万行时，逐格调用就是**一千多万次**调用。整段拿回来在
thesis 一侧用 `bytes_at` 解，调用次数是**列数**级。

**`Int` 列按 `Bytes` 过是安全的**：`List<Int>` 的每个元素就是 8 字节 `i64`，
连续存储（`cpp/docs/collections.md`：`List` 是连续存储）。`Decimal` 是 16 字节
`{i64, i64}`（7.4 §2.2），同理。**这两个「`List` 的内存布局就是列缓冲区」的事实
是这条接口能成立的全部前提**，要在实现前用一条运行期断言钉住。

### 6.3 thesis 一侧的包装（现在就能写的部分）

```thesis-sketch
# 上层 API 的形状 —— 现在写不了实现，但 **形状** 现在就能定
fn parquet_read(ffi: Foreign, path: Text) -> Result<DataFrame, TabularError>
fn parquet_write(ffi: Foreign, path: Text, frame: DataFrame) -> Result<Unit, TabularError>
```

这两个函数的 `intent` / `example` 在 Arrow 接上之前**不能存在**（example 会真的
去读文件）。所以这一包**不写这两个函数**，只写它们的**形状与包装脚本的计划**。
`examples/tabular.ths` 里有一份 `parquet_available() -> Bool` 的桩（永远返回 `false`），
让「未接」这件事在代码里也是**可读的**，而不是只写在文档里。

### 6.4 接入计划（五步，每步单独可验收）

| 步 | 内容 | 验收 |
|---|---|---|
| 1 | 写 C 垫片 `cpp/tests/support/thesis_arrow.cpp`：一张 `Int → arrow::Table*` 的句柄表 + §6.2 的 15 个 `extern "C"` 函数 | 句柄表在 10000 次 open/close 后大小回到 0（对应 1.4 的 leak 纪律） |
| 2 | `examples/tabular.ths` 加 §6.3 的两个函数，`library "thesis_arrow"` | 有 Arrow 时 `parquet_round_trip(...)` 通过；无 Arrow 时**跳过**（按 `THESIS_ARROW=1` 分路，和 4.1 的 zlib 同一个办法） |
| 3 | 断言「`List<Int>` / `List<Decimal>` 的内存布局就是列缓冲」 | 运行期断言 + 一条 `bytes_at` 解出来的数值与 `list_get` 逐个相等 |
| 4 | 同一份 `DataFrame` 走 CSV 和走 Parquet，**结果逐格相等** | 这就是「往返一致」在两种格式上的统一形式 |
| 5 | CI：`vcpkg` 装 Arrow，跑第 2–4 步；装不上就整步跳过并**明确标注未测** | 不许「有时绿」 |

**为什么第 1 步不是「直接写 extern fn」：** 4.1 的白名单不允许 `ArrowArray` 过边界。
垫片不是可选的工程细节，是**类型系统的要求**。

### 6.5 为什么现在做不了（如实记录）

| 事实 | 后果 |
|---|---|
| 本机没装 Arrow / Parquet（`where arrow`、`vcpkg list` 都是空） | `T0467` 链接期诊断，测试跑不了 |
| 从源码编 Arrow C++ 需要 CMake + 一长串依赖（Thrift / Boost / Snappy / Zstd / Brotli / UTF8Proc / RE2 / rapidjson），本机没有包管理器 | 编一晚上也不一定成，而且**验收不了**（没人和我对照） |
| 4.1 的白名单禁止结构体过边界 → 必须有垫片 | 垫片要**改 `cpp/tests/support/`**，而本包的硬约束是「不改编译器源码」。垫片本身不违反（它在 `tests/`），但它引用的 Arrow 头文件不存在 |
| 即使本机装上了，`windows.yml` 里没有 Arrow | 「本机能跑、CI 跑不了」的依赖等于没有 |

所以本包交付的是：**§6.2 的 15 个 `extern fn` 形状（能过 `check` 的文本）+
§6.4 的五步计划 + §6.5 的四条事实**。Parquet/Arrow 的验收状态写
**「未实现：接口已设计，接入计划已定」**，不写成通过。

---

## 7. 已知不做

| 不做 | 为什么 |
|---|---|
| **SQL** | 那是一门查询语言，要词法、语法、类型推断、查询计划、优化。7.5 要的是「一个能算数的表」。它的入口是**函数**，不是一串字符串——这和「函数体由 AI 写、人审 `intent`」的分工一致：`group_sum_decimal(keys, values)` 的意图一眼看得懂，`"SELECT region, SUM(amount) FROM t GROUP BY region"` 要靠字符串解析 |
| **join 的完整实现** | 完整 = 内、左、右、外、半、反、多键、非等值、两份流式归并、重复键的笛卡尔展开。一个都不是 7.5 的验收要求。**本包完全不做 join**，理由是它需要**行级**的中间结构（两边的行要一起物化），而这一包唯一的大文件路径是**列级**的一趟扫描——两者放一起会让「1 GB 能跑」这条保证变成「1 GB 只有聚合能跑」。留给真正被卡住的那一天 |
| **流式读取** | §5.3。要等「资源是二等值」的设计稿 |
| **CSV 的类型推断** | §2.4：推断会让往返不一致，而且 `""` 的含义没有正确答案 |
| **缺失值 / null（NA）** | CSV 里 `""` 既可能是空串、也可能是缺失。要表达缺失只能上 `Option<T>` 列（`Column.Decimals` 变成 `Column.MaybeDecimals`），那会让**每一条**聚合都多一次 `match`。这是独立设计决定，不是 7.5 能顺手带的 |
| **多层列索引 / 层次表头** | 那是数据帧库的语法糖；本包的表头是 `List<Text>` |
| **`Float` 列的求和** | §4.2：`Float` 求和不可结合，example 钉不住 |
| **写 CSV 的方言选项**（分隔符、引号字符、转义风格） | RFC 4180 一种。`;` 分隔的欧洲方言需要一套方言描述符——真被卡住再加 |
| **`DataFrame` 的相等** | 表相等要有明确口径（列序？行序？）。**本包给 `frame_equal(a, b)` 函数**，语义是「列数、表头、每格都相等、顺序也要相同」。不做 `==` 运算符，因为 `DataFrame` 不是内建类型，库里的枚举没有 `==`（用户定义的枚举不能比结构相等） |
| **列级统计缓存 / 索引** | 没有查询计划就没有地方用它 |

---

## 8. 过 ROADMAP §4 两问

`ROADMAP.md` §4 的两句：**它让六条原则里的哪一条变弱了？有没有让「意图和例子
进语法」更强？**

### 8.1 第一问：让哪条原则变弱了

| 落点 | 变弱的是哪一条 | 加重多少 | 怎么补 |
|---|---|---|---|
| `Column` 枚举 | **07 一种写法**：「一串文本」多了第二条路（`List<Text>` 与 `Column.Texts`） | **很小**。`Column` 是**库里的类型**，不是语言类型；语言的答案仍然是 `List<Text>`。`Column` 只在「表的一列」这个位置出现 | 文档一句话判据：**是一张表就用 `DataFrame`，只是一串值就用 `List`** |
| CSV 两种行尾 | **07 一种写法**：`\r\n` 和 `\n` 都收 | 没变弱。**输入**宽、**输出**唯一（`\r\n`），和 2.3 的路径分隔符同一个办法 | 文档写明「读三种、写一种」 |
| `csv_group_sum_decimal` 与 `frame_group_sum_decimal` | **07 一种写法**：同一个聚合有两条路（大文件 / 小文件） | **这是本包最明显的一处**。两条路必须给出**同一个答案**，否则它是 bug 不是取舍 | 判据：**表已经在手上用 `frame_*`，只有字节用 `csv_*`**。§5.4 的对拍验收把「同一个答案」变成可执行的 |
| `Map` 做桶 | **05 内存自己管**：桶的数量随基数走 | 没变弱。分组本来就要 O(基数) 内存，`Map` 是语言已有的东西 | — |
| 全部 | **04 错误是值** | **更强**：`CsvError` / `ColumnError` / `GroupError` 三个具名枚举，没有一个陷阱 | — |
| 全部 | **08 例子是规格** | **更强**：CSV 的每条边界规则都能写成一条 `example`（见 §9） | — |
| 全部 | **09 编译器不猜** | **更强**：§2.4 的「不做类型推断」就是这一条的具体化——`"007"` 不会被悄悄变成 `7` | — |

唯一真正让步的是 `csv_group_sum_*` 与 `frame_group_sum_*` 并存。它用一句话判据 +
一条对拍验收收敛，和 7.4 里 `FloatArray` / `List<Float>` 那处的处理方式相同。

### 8.2 第二问：有没有让「意图和例子进语法」更强

**更强。** 依据三条：

1. **CSV 的每条边界都能写成一条 example。** 引号、`""`、内嵌逗号、内嵌换行、
   CRLF、BOM、空字段、空文件、末尾空行、非 UTF-8 —— 十条 `example` 就把「这个
   解析器对不对」说完了，不需要读函数体。
2. **分组汇总的答案是**确定的**。** `Decimal` 和 `Int` 都是精确类型，桶的顺序是
   首次出现序（§4.1），所以 `group_sum_decimal(...)` 的期望值可以是一个完整的
   `Map`，**没有容差、没有排序**。这正是「例子是规格」最想要的那种期望值。
3. **1 GB 那条验收有一个可执行的形式。** 同一个输入，`frame_group_sum_decimal`
   和 `csv_group_sum_decimal` 两条路必须给出同一个 `Map`——这句话能写成
   一条测试（§5.4 的对拍），而不是一句「我们相信它一致」。

---

## 9. 实现顺序（每一步都要能构建通过、能跑 example）

1. **本设计稿合入**（先于代码）。
2. `examples/tabular.ths` 的**类型与 CSV 解析**：`Column` / `DataFrame` /
   `CsvError` / `csv_parse` / `csv_field_end` / `csv_row_end`。
3. **CSV 序列化**：`csv_text` / `csv_field_text`。加上往返与幂等的 example。
4. **类型提升**：`column_to_decimals` / `column_to_ints` / `column_to_floats`
   + `ColumnError`。
5. **分组汇总（表上）**：`group_*` 六个 + `frame_group_sum_*` 包装。
6. **大文件路径**：`csv_group_sum_decimal` / `csv_group_sum_int` /
   `csv_group_count` + 内联 `decimal_from_bytes`（§5.4）+ 对拍 example。
7. `cpp/tests/tabular.cpp`（CTest 目标 `tabular`）：往返、分组、两条路对拍、
   1 GB 实测、与 Python 的对照。`CMakeLists.txt` **只在末尾追加**。
8. `cpp/docs/tabular.md` + `specs/verifications/PHASE-7.5.md`。

---

## 10. 这份设计稿里新做的决定

| # | 决定 | 依据 |
|---|---|---|
| 1 | `DataFrame` 是**列式**（`List<Column>`），不是行式 | §2.2：表异质、列同质；聚合是列级的 |
| 2 | 列的类型用 **`Column` 枚举**（五个变体），不是五个并列字段、不是泛型 | §2.3：`match` 穷尽、只有一个变体存活、不需要存在类型 |
| 3 | **`csv_parse` 不做类型推断**，每列都是 `Column.Texts` | §2.4：推断会让往返不一致；`""` 的含义没有正确答案 |
| 4 | CSV 行尾**读三种、写 `\r\n` 一种** | §3.1：现实文件三种都有；我们写出的文件可预测 |
| 5 | 表头**允许空名和重名**，按名字查取第一个 | §3.1：真实文件就是这样，拒绝只会让人去改输入 |
| 6 | 中间空行**不忽略**（是一行单字段空值），末尾空行**忽略** | §3.1：行数有意义；末尾的那个没有 |
| 7 | 序列化**保守加引号**（只给含 `,` `"` CR LF 的字段加） | §3.2：引号保留信息量 |
| 8 | 分组的桶是 **`Map<Text, V>`**，输出顺序是首次出现序 | §4.1：`Map` 是现成的；顺序让 example 钉得住 |
| 9 | 聚合按 **`Decimal` 与 `Int` 各一套**，`Float` 不做求和 | §4.2：语言没有数值约束；`Float` 求和不可结合 |
| 10 | 大文件路径是**一趟列级扫描**，不建 `DataFrame` | §5.2：1 GB 建表装不下，而且建表对聚合没用 |
| 11 | 大文件路径的输入是**内存里的 `Bytes`**，不是句柄 | §5.3：那是「省掉中间表」，不是「流式读取」 |
| 12 | Arrow/Parquet 走**句柄 + 存取函数**，不走结构体 | §6.2：4.1 的白名单装不下 `ArrowArray` |
| 13 | 列数据**整段按 `Bytes` 过边界**，不是逐格调用 | §6.2：逐格调用是行数量级的跨界开销 |
| 14 | **不做 join、不做 SQL、不做缺失值** | §7 |
| 15 | `DataFrame` 的相等是**函数** `frame_equal`，不是运算符 | §7：用户定义的枚举不能比结构相等 |
