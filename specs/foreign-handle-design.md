# C 侧不透明句柄（`ForeignHandle`）：设计稿

状态：**切片已落地（4.1 后续）**。类型名、位置规则、能力门、发射与运行时表示、
三条诊断和验收都在本切片内；回调、句柄池、自动释放**不在**本切片（见 §7）。
验收记录 [verifications/FFI-HANDLE.md](verifications/FFI-HANDLE.md)，语言侧的摘要见
[LANGUAGE.md](../LANGUAGE.md) §3.5.8.1。

## 0. 要解决的问题

4.1 的 `extern fn` 只能跨界 `Int` / `Float` / `Bool` / `Bytes` / `Text`（`T0465`）。
这挡住了 zlib 的 `gzFile`、数据库连接的 `sqlite3*`、BLAS 的句柄表、Arrow 的
`ArrowArray*`：它们都是「C 侧分配、C 侧解释、thesis 只负责拿着并原样传回」的指针。
今天要包这类库，只能在 thesis 里重写，或者退回到一个纯 `Int` 编号的旁路协议。

`ForeignHandle` 就是这个口子的最小形状：**一个机器字的不透明指针**。它不引入新的
所有权模型，也不把 C 的内存布局带进语言——它只是让「拿住一个 C 对象并传回去」
这件事在签名上写得出来。

## 1. 运行时表示

- `ForeignHandle` 在发射层就是 LLVM 的 `ptr`：一个机器字。
- thesis 侧**不能解引用、不能索引、不能取字段、不能做算术**。语言里没有任何语法
  能读到指针背后的字节。
- `null` 是一个**合法值**（C 侧 `malloc` 失败、`fopen` 失败都会返回 `NULL`），
  语言不做空检查，也不会替调用方拒绝它。要不要检查由 C 库的契约和 thesis 侧
  调用 `Int` 返回值的代码决定（通常让 C 库再暴露一个 `is_null` / 状态查询）。
- 句柄不是引用计数值：`let h = …` 不增加计数，作用域结束也**不会**自动释放。
  它和 `Resource`（`Listener` / `Connection`）的区别是：资源由运行时负责关闭，
  句柄的释放**完全在 C 侧**，thesis 只显式调用释放函数。

## 2. 允许出现的位置

句柄只能**裸露地**出现在四个位置：

1. `let` 绑定：`let h = fh_new(ffi, s)`。
2. 普通函数的最外层形参：`fn use(ffi: Foreign, h: ForeignHandle) -> Int`。
3. 普通函数的最外层返回类型：`fn dup(ffi: Foreign, s: Text) -> ForeignHandle`。
4. `extern fn` 的实参或返回类型（白名单从五种扩到六种）：
   `extern fn fh_len(ffi: Foreign, h: ForeignHandle) -> Int`。

「最外层」是字面意思：`ForeignHandle` 本身可以是一个形参或返回类型，但**不能**嵌在
别的类型里面。允许 `let` 和普通函数透传，是为了让句柄能在 thesis 代码里被拿着走几步
（打开 → 用几次 → 关闭），而不是每个 extern 调用都重新创建。

`extern fn` 的返回类型额外接受 `Unit`：C 的 `void free(void*)` / `destroy` 要能直接
映射过来。这是本切片对 4.1 白名单的唯一扩展。

## 3. 能力门：签名里有句柄就必须有 `Foreign`

**任何签名里出现 `ForeignHandle` 的函数，形参表里必须有 `Foreign` 能力**
（规则沿用 4.1：`Foreign` 是授权标记，只能从形参来、只能往下传）。

- 普通函数违反 → `T0479 ForeignHandleNeedsForeign`。
- `extern fn` 本身已经被规则一要求首参是 `Foreign`（`T0464`），所以自动满足；
  这条门真正管的是**普通函数的透传**：`fn wrap(h: ForeignHandle) -> Int` 不行，
  要写成 `fn wrap(ffi: Foreign, h: ForeignHandle) -> Int` 并把 `ffi` 往下传。

理由和 4.1 相同：句柄代表一次 C 侧分配，碰它的函数不是纯函数；能力形参让这件事
在签名上看得见，例子可重放的前提不被悄悄破坏。

## 4. 生命周期：C 侧分配，C 侧释放

句柄的所有权**不在 thesis**。创建和释放都是 C 库的函数，thesis 侧只能显式调用：

```text
extern fn fh_new(ffi: Foreign, s: Text) -> ForeignHandle
  library "ffi_handle_support"
  symbol "thesis_fh_new"

extern fn fh_free(ffi: Foreign, h: ForeignHandle) -> Unit
  library "ffi_handle_support"
  symbol "thesis_fh_free"

fn measure(ffi: Foreign, s: Text) -> Int
  intent "创建句柄、用它、再释放。"
  example measure(fake_foreign(), "hello") => 5
  let h = fh_new(ffi, s)
  let n = fh_len(ffi, h)
  fh_free(ffi, h)
  otherwise → n
```

（上面省略了 `fh_len` 的声明；完整可运行版本见
[examples/foreign_handle.ths](../examples/foreign_handle.ths)。）

规则：

- **释放点就是那一行 `fh_free(ffi, h)`**。没有 `drop`、没有 finalizer、没有
  `defer`：语言不替调用方决定 C 对象的寿命。
- **忘了释放就是泄漏**，本切片**不检测、不报告**。和 C 一样，泄漏是调用方的责任；
  在 thesis 侧加泄漏检测需要所有权/别名分析，那是另一个工作包。
- **释放后继续使用是悬垂指针**，同样不检测；这是 C 侧契约的一部分。
- `let` 不复制句柄：每次使用传的是同一个机器字。C 侧要不要复制、引用计数，
  由库自己的 API 决定（例如 `sqlite3_open` / `sqlite3_close` 的配对）。

## 5. 明确禁止的位置与诊断

下面每一类都在检查层拒绝，并给出可执行的改法：

| 位置 | 诊断 |
|---|---|
| `List` / `Map` / `Set` 的元素，`Option` / `Result` 的有效值，闭包类型的形参/返回 | `T0480 ForeignHandleMisplaced` |
| `enum` / 记录字段（含单变体 enum） | `T0480` |
| 闭包捕获 | `T0480` |
| 顶层 `const` | `T0480` |
| 泛型类型实参（`Box<ForeignHandle>` 一类） | `T0480` |
| `==` / `!=`（身份比较） | `T0411 BinaryNotApplicable`（既有码） |
| `println` / `eprintln` | `T0481 ForeignHandleNotPrintable` |
| 签名里有句柄但没有 `Foreign` 形参 | `T0479 ForeignHandleNeedsForeign` |

为什么这些位置都不行：

- **集合 / 聚合 / 字段**：一旦句柄能存进容器，它就成了可复制、可比较、可长期保存的
  普通值，C 侧的生命周期就没法在类型上看见。容器要保存「哪个对象」时，存 C 侧给的
  `Int` 编号或名字，不要存指针。
- **闭包捕获**：闭包可能比句柄活得久，捕获等于把释放责任藏进一个看不见的调用点。
  沿用能力不能捕获的同一条理由（`T0461`）。
- **顶层 `const`**：常量的寿命是整程序，句柄没有对应的自动释放点，等于保证泄漏。
- **泛型实参**：泛型会实例化出集合、字段、闭包等任意形状，无法逐处保证「只能裸传」。
- **比较 / 打印**：比较和打印都会把对象身份（一个地址）暴露成值，诱导代码把句柄
  当数据用；要判断「是不是同一个对象」由 C 库提供 `Int`/`Bool` 查询。

`T0482` / `T0483` 仍留在保留段里，本切片**不发出**；它们留给后续的句柄池或所有权
跟踪工作包，不复用已有码。

## 6. 和 4.1 既有规则的关系

- **白名单**：`T0465` 的跨界白名单从五种变成六种（多 `ForeignHandle`），
  返回类型再加一个 `Unit`（给 `free` / `destroy`）。其余类型照旧拒绝。
- **能力**：`Foreign` 的规则一个字节没变；句柄不能替代 `Foreign`，也不能从
  没有 `Foreign` 的函数里产生。
- **假能力与例子**：`fake_foreign()` 照旧只用于 example 的输入；句柄的 example
  必须能真正创建/释放，所以验收用 `cpp/tests/support/ffi_handle_support.cpp`
  这个最小 C 库，而不是在 thesis 里伪造一个地址。
- **崩溃归属**：句柄传回 C 后崩溃，仍由 4.1 的 `thesis_ffi_enter/exit` 槽报告
  是哪个外部函数；句柄本身不引入新的运行时。

## 7. 明确不做

- **回调**（C 调 thesis，函数指针）：需要定义 thesis 闭包到 C 函数指针的 ABI 和寿命。
- **把句柄变成普通值**：不做比较、打印、哈希、存容器、存字段、捕获、序列化。
  本切片只允许「裸传」。
- **句柄池 / 包装对象**：不做 `HandlePool`、不做「池 + 索引」的对象模型，也不做
  自动关闭的 RAII 包装。需要池的库自己管理池，池本身仍是一个 `ForeignHandle`。
- **自动释放 / 泄漏检测 / 悬垂检测**：见 §4。
- **句柄上的方法调用**：没有 `h.close()` 这类语法；一律写成 extern 函数调用。
- **结构体里的指针字段**：跨界的仍只有白名单六种，不做 C 结构体按值或按字段访问。

## 8. 落地状态（本切片）

已落地：

- 类型：`Ty::ForeignHandle`（`ty.h` / `ty.cpp`），导入层名字白名单
  （`imports.cpp`），保留字表 §5 第 20 行（`specs/reserved-words.md`）。
- 解析/检查：裸类型识别、位置规则（`types_resolve.cpp` / `types_check.cpp` /
  `types.cpp` / `types_infer.cpp` / `types_recursive.cpp` / `generics_impl.inc`）、
  能力门 `T0479`、位置 `T0480`、打印 `T0481`、比较沿用 `T0411`。
- 发射：`ptr` 类型、不参与引用计数、不参与相等/格式化（`emit_types.cpp` /
  `emit_ownership.cpp` / `last_use.cpp` / `emit_equality.cpp` / `emit_format.cpp`）；
  extern 调用沿用 4.1 的参数映射，`Unit` 返回映射为 C `void`。
- 测试：`cpp/tests/support/ffi_handle_support.cpp`（malloc/长度/字符/身份/释放）、
  CTest `ffi_handle`、三个反例夹具、`examples/foreign_handle.ths`。

未落地（见 §7）：回调、句柄池、自动释放、泄漏/悬垂检测、句柄方法语法。

## 8. 用它撑起一个数据库驱动（2026-12-03）

`examples/db.ths` 是这条口子的实战检验：一个内存表引擎，C 侧在
`cpp/tests/support/db_support.cpp`。它能做的事是「建表 → 插行 → 按列查 → 排序 →
计数」，以及一条完整的错误路径（表已存在、表不存在、值解释不了）。

三个形状上的结论：

* **游标也是句柄。** thesis 没有「从 C 拿回一个字符串数组」的 ABI 形状（`Text` 是
  运行时对象，C 侧造不出来），所以查询返回一个结果集句柄，逐条取值 —— 与
  `sqlite3_stmt` 同构。取值用 `cursor_has_next` 判结束，而不是返回 null：语言层
  表达不出「可能为空的 `Text`」。
* **判空要在 C 侧做。** 句柄不能比较、不能解引用，所以「这一开成功了吗」必须由库
  再暴露一个 `handle_is_null`。SQLite 用返回码而不是让人判指针，理由相同。
* **`extern fn … -> Text` 曾经是坏的**（本次修掉，见下）。

### 顺带修掉的两个真缺陷

1. **`extern fn` 返回 `Text` 会段错误。** 白名单允许它，但发射器把 C 的
   `const char*` 原样当成有引用计数的 `Text` 用 —— 它的头部不是按运行时布局写的。
   修法是新增 `thesis_text_from_c_str`（复制成运行时对象），在
   `emitExternalCall` 里接上。这也是「C 的指针归 C 库」这条规则第一次被真正执行。
2. **一个文件里出现任意 `pub` 会把它的 `extern fn` 也加上 `$mN$` 前缀。**
   `imports.cpp` 的 `exported` 判断没把 `Decl::External` 算进去，于是 `pub` 触发
   `explicitExports` 后，`extern fn` 变成「非导出」，其名字被前缀改写；而
   `externalFns_` 用的是同一份名字，调用点随即报「没有定义的函数 `$m0$db_create`」。
   `extern fn` 永远不该被导入层改名前缀 —— C 符号由链接器解析。

### 还没有的（明确不在本次范围）

* **真正的 SQL 解析**：现在的 `db_create` / `db_insert` 收的是「逗号分隔的原文」，
  不是 `INSERT INTO …` 语句。要接 SQLite，这一层才是需要重写的地方。
* **连接池、事务、预编译语句的生命周期**：都需要「资源」那一套（`Resource` 由运行时
  关闭），而句柄刻意不进那套模型。
* **行映射派生**：`derive` 目前只覆盖枚举，把查询结果装配成结构体还没有通道。
