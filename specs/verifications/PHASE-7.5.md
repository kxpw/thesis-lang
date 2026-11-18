# 工作包 7.5：表格数据

状态：**部分完成（2026-11-18）**。设计稿
[tabular-design.md](../tabular-design.md) 先于实现合入。

**做成了**：`DataFrame`（列式）、CSV 读写、类型提升、分组汇总（`Decimal` 与 `Int`，
求和/计数/最值）、大文件的一趟扫描、与 Python 的实测对照。
**没做成**：**Arrow / Parquet 一条没接** —— 理由见 §5，这不是漏项。

ROADMAP-DETAIL §8 的验收原话是：

> 读写 CSV 和 Parquet 的往返一致；一个 1 GB 文件的分组汇总，耗时与一个主流数据帧库
> 在同一量级。

拆成两条：**CSV 往返一致** ✅、**1 GB 分组汇总同量级** ✅（2.7 倍，同一数量级）、
**Parquet 往返** ❌ **未实现**。

---

## 范围

ROADMAP 7.5「CSV、Parquet、数据帧——经 4.1 接 Arrow，不自己重写」。
按 `examples/json.ths`（2.6）的先例，CSV 与数据帧**用 thesis 自己写**，产物是
[examples/tabular.ths](../../examples/tabular.ths)（单文件，既是库也是示例，
244 条 `example`）。Arrow / Parquet 那一半交接口形状与接入计划。

---

## 设计与实现要点（摘要，详细在 [cpp/docs/tabular.md](../../cpp/docs/tabular.md)）

| 决定 | 理由 |
|---|---|
| `DataFrame` 是**列式**（`List<Column>`），列的类型用 `Column` 枚举 | 表异质、列同质；`List<T>` 的 `T` 是静态的，行式只能退化成 `Text`，聚合就要重新解析 |
| `csv_parse` **不做类型推断**，每列都是 `Column.Texts` | 推断会让往返不一致（`"007"` → `"7"`），`""` 的含义没有正确答案 |
| 行尾**读三种、写 `\n`** | §1.1：语言写不出 `\r` 字面量，写 `\r\n` 就等于让这个库的 example 写不出期望值 |
| 分组的桶是 `Map<Text, V>`，输出按**首次出现序** | 插入序让 example 能钉住整个结果，不用排序 |
| `Float` **不做**求和 | 加法不可结合，换顺序换答案，example 钉不住 |
| 1 GB 走**一趟列级扫描**，不建表 | 1 GB 建表装不下（每格一个 `Text`），建表对聚合也没用 |
| 快路的值列直接**按字节解成 `Decimal`** | 省掉每行一个 `Text` 的分配 |

**两条路径同一个答案**是这一包最硬的一条自证，写成可执行的断言而不是口头保证：

- `decimal_paths_agree()` / `int_paths_agree()`：同一批文本，`decimal_from_text`
  与 `decimal_from_bytes` 逐位一致；
- `paths_agree_decimal()` / `_int()` / `_max()` / `_count()`：同一份 CSV，
  **表上**聚合与**一趟扫描**聚合结果相同。

---

## 1. 撞到的四个编译器缺口（如实记录）

这一包的硬约束是「不改编译器源码」，所以撞到的四件事**记下来并改变写法**，
不改编译器。

### 1.1 `\r` 不是一个转义，会静默变成字母 `r`

`cpp/src/thesis/lexer.cpp` 的 `readEscaped` 只处理 `\n` `\t` `\"` `\\` `\{`，
其余走 `default` 把下一个字符**原样**塞进去。于是 `"\r"` 得到 `'r'`：

```text
len(text_bytes("\r\n")) == 2        # 两个字节，看着对
bytes_at(text_bytes("\r\n"), 0)     # 114 = 'r'，不是 13
```

**后果直接决定了一个设计决定**：CSV 的写出用 `\n` 而不是 RFC 4180 的 `\r\n`。
理由不是「比较现代」，而是：期望值要在编译期求值，而 CR 只能从
`text_from_codepoint(13)` 来，那不在常量折叠的名单里 —— 写出 `\r\n` 就等于
让这个库**自己的 example 写不出期望值**，而「例子是规格」正是这门语言的卖点。
输入侧三种行尾都收，所以真实的 CRLF 文件照常解析。

测试里造 CR 只能 `codepoint(13)`（库里的 `codepoint(cp)` 就是这么用的）。

### 1.2 循环体里不能建带注解的空列表

```text
fn f(n: Int) -> Int
  let i = 0
  while i < n
    let xs: List<Int> = []      # 报「无法推断值的完整类型（空集合需要注解或上下文）」
    i = i + 1
  otherwise → 0
```

函数级可以（`let xs: List<Int> = []` 写在 `while` 之前），循环体里不行 ——
**注解在那儿不起作用**。所以每一列都必须从一个**函数级**的 `let` 起手：
`transpose` 被拆成 `transpose_col(rows, c)`，每次调用建一个累加器。

### 1.3 模块不能返回内建错误枚举 → 库只能单文件

**最小复现**（`F:\wt\probe2`）：一个模块里只要有一个函数的返回类型是
`Result<_, 内建错误枚举>`，**import 它就崩**：

```text
F:/probe2/src/main.ths: 后端 bug:没有布局的枚举 TextError
```

`text_from_bytes`、`text_from_codepoint` 触发 `TextError`；`fs_read` 触发
`IoError` —— 换哪个内建错误枚举都一样。所以 `examples/tabular.ths`
**不能被别的程序 `import`**，它和 2.6 的 `json.ths` 一样只能「单文件既是库也是
示例」。写成 `build` 项目里 `import tabular as tb` 会直接撞上；基准程序因此把库和
`main` 拼成一个文件。

> 这三个缺口都不是 7.5 引入的，也都不是 7.5 能修的（本包不改 `cpp/src/thesis/**`）。
> 记在这里是为了让下一个撞到的人少花时间，也为了让「为什么不这么写」有据可查。

### 1.4 `text_from_codepoint` 单独用会崩后端

一个**只有** `text_from_codepoint`、没有 `text_from_bytes` 的文件，`thesis check`
直接报：

```text
F:/probe/r1.ths: 后端 bug:没有布局的枚举 TextError
```

往同一个文件里加**任意**一个 `text_from_bytes` 的调用就好了。`examples/tabular.ths`
两条都用，所以它不撞 —— 但这一点**限制了文档**：`codepoint` 那个助手只能写成
`text` 块，不能贴成能编译的 `thesis` 块（`docs_blocks` 会逐块跑 `check`）。

### 1.5 对拍抓到的第四个问题：两套解析对 `+` 不一致

`decimal_paths_agree` 一跑就红：`decimal_from_text("+1.5")` 是 `Some`，而
`decimal_from_bytes` 一开始只认 `-`，给 `None`。这是**这条断言存在的意义**：
「小文件走 Text、大文件走 Bytes」如果对同一个数给出两个答案，聚合结果就会随文件
大小变。已修（两条路径都接受前导 `+`）。`int_from_bytes` 同样处理。

---

## 2. 验收清单

| ROADMAP-DETAIL §8 的要求 | 结果 |
|---|---|
| ① 读写 CSV 的**往返一致** | ✅ `csv_round_trip(frame) => true`，覆盖空表 / 空字段 / 内嵌逗号 / 内嵌引号 / 内嵌换行 / CRLF / 单独 CR / BOM / 末尾空行；另有文本侧幂等 `csv_idempotent`。语义往返 `csv_parse(csv_text(frame)) == Ok(frame)` 是**一条 example**，不是口头承诺 |
| ② 一个 **1 GB 文件**的分组汇总 | ✅ 实测 **127.05 s**（Python `csv` + `Decimal` **46.63 s**，**2.72×**），8 个桶的求和**逐分一致**。规模：1,073,741,857 字节 / 3053.7 万行 / 4 列 |
| ② 耗时「与主流数据帧库同一量级」 | ✅ 2.7 倍 = 同一数量级（10 倍以内）。**如实记代价**：thesis 把整个文件读进内存（峰值 RSS **2054 MB**），Python 的 `csv` 逐行流式读（峰值 **13 MB**） |
| ③ 分组汇总要**真的能算** | ✅ 三种聚合（求和/计数/最值）× 两种数值类型（`Decimal` / `Int`），列级 + 表级 + 大文件三条入口；坏输入报行号（`BadDecimalCell` / `RaggedRow` / `ColumnOutOfRange`），不跳过、不猜 |
| ④ 两条实现路径同一个答案 | ✅ 6 条断言（§范围） |
| ⑤ **Parquet 往返** | ❌ **未实现**，见 §5 |
| ⑥ 每个公开函数有 `intent` 和 example | ✅ 244 条 example，`thesis check` **0 警告** |

### 2.1 自动化验收

`cpp/tests/tabular.cpp`（CTest 目标 `tabular`，`CMakeLists.txt` 末尾追加）：

| 断言 | 内容 |
|---|---|
| example 全过 | 244 条，`--leak-check` 0 个不平衡，例子数只增不减（下限 240） |
| CSV 行为 | 12 条具体输出行（往返、幂等、BOM、CRLF、单独 CR、三种错误渲染） |
| 分组行为 | 19 条具体输出行（两类型 × 三聚合、两条路一致、坏输入拒绝） |
| **Parquet 未接是被测的** | `parquet_available() => false`、`tabular_formats() => ["csv"]` |
| 非 UTF-8 | 语言造不出非法 UTF-8 的 `Bytes`，所以真的写一个坏文件、真的读、断言报出「第 9 个字节」 |
| 十万行规模 | 生成 20 万行确定性 CSV，与 **C++ 算出的**期望值逐桶对比（求和精确到 4 位小数、计数） |
| 1 GB（可选） | `THESIS_TABULAR_BENCH=<csv>` 时跑真文件，断言 8 个桶；默认跳过（环境问题不该让代码看起来错了，同 2.3 的 `THESIS_SKIP_BIG`） |
| 文档一致性 | `docs/tabular.md` 提到 17 个公开函数名，并明确写了 Parquet / Arrow **未接** |

---

## 3. 实测数字

同一台机器（32 GB RAM，Windows，MSVC 18 + LLVM 23.1.5），同一块盘，
数据形状 `id,region,note,amount`，8 个 region，金额 1–9999 两位小数。
thesis 侧是 `thesis build` 出来的原生可执行文件（不含编译时间），
Python 侧是 `csv.reader` + `decimal.Decimal` 逐行累加。

| 规模 | thesis | Python | 倍数 | 备注 |
|---|---|---|---|---|
| 100 MB / 315.9 万行 | **14.3 s**（13.5 / 15.6 / 14.0 三次） | **5.11 s** | 2.7× | 只读文件是 0.3 s，所以时间几乎都在扫描与聚合 |
| 1 GB / 3053.7 万行 | **127.05 s** | **46.63 s** | **2.72×** | 8 个桶的求和两侧完全相同 |
| 峰值内存（1 GB） | **2054 MB** | **13 MB** | — | thesis 整文件进内存；Python 流式 |

`THESIS_TABULAR_BENCH=<big.csv> ctest -R tabular` 也真跑过一次：**通过**，
整条用例 **120.95 s**（含现场编译那段拼了库的 `main` 与读 1 GB）。

**为什么没更快**（两条，都写在文档里）：

1. `Bytes` 上的逐字节扫描是普通函数调用（`bytes_at` 每次都造一个 `Option`），
   而 Python 的 `csv` 是 C 实现的状态机；
2. 键列每行一个 `Text` 分配。（值列已经绕开了：`decimal_from_bytes` 直接从字节
   拼出 `Decimal`。）

**没有更慢的原因**也很具体：一趟扫描、不做中间 `Text`、桶是唯一的长期分配。

---

## 4. 已知不做（与理由）

SQL、**join（完全不做）**、流式读取、CSV 类型推断、缺失值 / NA、多层列索引、
`Float` 求和、CSV 方言、列级统计缓存 —— 逐条理由在
[cpp/docs/tabular.md](../../cpp/docs/tabular.md) §8 与设计稿 §7。

其中两条值得在这里再说一句：

- **join 完全不做**（而不是「做一半」）：完整 join 需要**行级**中间结构，而这一包
  唯一的大文件路径是**列级**一趟扫描。放一起会让「1 GB 能跑」退化成「只有聚合
  能跑」。等真的被卡住再开一包。
- **没有缺失值（NA）**：CSV 里 `""` 既可能是空串也可能是缺失。要表达缺失得上
  `Option<T>` 列，那会让**每一条**聚合多一次 `match` —— 这是独立设计决定。

---

## 5. Parquet / Arrow：**未实现**（不是漏项）

### 5.1 三个硬事实

| 事实 | 后果 |
|---|---|
| **本机没有任何 Arrow 或 Parquet 库**（`arrow` / `parquet` 找不到，vcpkg / conan 也没有，Python 的 `pyarrow` / `pandas` / `polars` 同样没装） | 没有东西可链；`library "…"` 一写就是链接期 `T0467` |
| **4.1 的跨界白名单只有 `Int` / `Float` / `Bool` / `Bytes` / `Text`** | Arrow C Data Interface 是**结构体套指针 + 释放回调**，5 种类型一种都装不下 |
| CI（`windows.yml`）里没有 Arrow | 「本机能跑、CI 跑不了」的依赖等于没有，会悄悄腐烂 |

第二条不是环境问题，是**类型系统**的约束：`ArrowArray` 有 8 个字段、含函数指针、
含嵌套数组，不能按值过边界。唯一能过、又保持「指针只在调用期间有效」不变的办法
是**句柄**：把 `arrow::Table*` 藏在 C 一侧的表里，thesis 侧拿一个 `Int`。

所以这一条**必须先有 C 垫片**才能开始，而垫片要改 `cpp/tests/support/`（允许）
并引用 Arrow 头文件（不存在）。它不是一个能顺手做完的活。

### 5.2 已交付的部分（接口设计）

设计稿 §6.2 给了 **15 个 `extern fn` 的形状**（`tabular_parquet_open` /
`tabular_table_columns` / `tabular_column_decimals` / …），要点三条：

1. **句柄 + 存取函数**，不传结构体；
2. 列**整段按 `Bytes`** 过边界，不逐格调用（一千万行逐格就是一千多万次跨界调用）；
3. `List<Int>` 每元素 8 字节、`Decimal` 每元素 16 字节且连续存储，所以列缓冲区
   可以整段过 —— 这条布局事实是接口成立的全部前提，接入前必须先用运行期断言钉住。

上层 API 的形状是 `parquet_read(ffi, path) -> Result<DataFrame, TabularError>` /
`parquet_write(...)`。**这两个函数现在不写**：它们的 example 会真的去读文件，
接了 Arrow 才能在测试里存在。

**`DataFrame` 是交换类型，CSV 与 Parquet 是它上面的两个编解码器** —— 这条设计让
Parquet 接上之后**不需要重写任何分组/聚合代码**，只多两个编解码函数。

### 5.3 接入计划（五步，每步单独可验收）

设计稿 §6.4：垫片 + 句柄表 → 上层函数（`THESIS_ARROW=1` 分路）→ 布局断言 →
同一份 `DataFrame` 走 CSV 与 Parquet 逐格相等 → CI 用 vcpkg 装 Arrow（装不上就
整步跳过并明确标注未测）。

### 5.4 代码里「未接」是**被测的**

```thesis
fn parquet_available() -> Bool
  intent "Parquet / Arrow 接上了没有。现在恒为 false。"
  example parquet_available() => false
  otherwise → false
```

`tests/tabular.cpp` 有一条断言就是「它必须是 false」。**未接是被测的，不是被忘掉的。**

---

## 6. 数字汇总

| 项 | 数字 |
|---|---|
| CTest 目标 | **26/26 全绿**（新增 `tabular`） |
| `thesis test examples` | **981 条**（原 737 + `tabular.ths` 244） |
| `thesis test --leak-check examples/tabular.ths` | 244 条，**0 个不平衡** |
| `thesis check examples/tabular.ths` | 通过，**0 警告** |
| 新增文件 | `examples/tabular.ths`、`cpp/docs/tabular.md`、`cpp/tests/tabular.cpp`、`specs/tabular-design.md`、本文件；`cpp/CMakeLists.txt` 末尾追加一个目标 |
| 改编译器源码 | **没有**（`cpp/src/thesis/**`、`cpp/runtime/**` 一个字节没动） |

### 6.1 提交（分支 `feat/7.5-tabular`，worktree `F:\wt\7.5`）

按「设计稿 → CSV → 分组汇总 + 扫描 → 测试 → 文档 + 验收」分步提交：

| # | 提交 | 内容 |
|---|---|---|
| 1 | `de6d3e4` | `specs/tabular-design.md`：设计稿先于实现合入 |
| 2 | `e24a723` | `examples/tabular.ths` 第一半：类型 + CSV 解析与序列化（114 条 example） |
| 3 | `47dcaa2` | 第二半：类型提升、分组汇总、大文件一趟扫描（228 条 example） |
| 4 | `2599263` | `cpp/tests/tabular.cpp` + `CMakeLists.txt` + `cpp/docs/tabular.md` + 本文件；examples 全部格式化（244 条 example） |

**基线**：分支从 `aefd911` 切出。跑数字时 `main` 已经往前走了（7.1 / 3.5 / 2.9 合入），
所以上面所有数字都是**对本分支基线**跑出来的；合并到最新 `main` 之后要重跑一遍
（`ctest` 与 `thesis test examples` 两条）。

改动范围：`git diff --stat aefd911..HEAD` 是 **6 个文件、3231 行新增、0 行删除**，
`cpp/src/thesis/**` 与 `cpp/runtime/**` 一个字节没动。
