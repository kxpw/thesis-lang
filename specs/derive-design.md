# 派生：设计稿（工作包 6.4）

状态：**Eq / Show / Json 已实现（Eq、Show 2026-11-19；Json 2026-11-28）**。
理由写在这里，代码里只留结论；验收记录见
[verifications/PHASE-6.4.md](verifications/PHASE-6.4.md)，冻结决定见
[freeze-decisions.md](freeze-decisions.md) §3。

这一包回答 `ROADMAP.md` §10 第 3 条：**没有宏，相等、打印、JSON 编解码怎么来**。
答案是「编译器内建一组固定的派生」——用户不能注册新的派生名，也不能用宏展开代码。

---

## 1. 固定集合与语法

派生集合**固定为三个**：`Eq`、`Show`、`Json`。名字区分大小写，没有字段级配置，
没有自定义派生。

```thesis
enum Point derive Eq, Show
  Make(x: Int, y: Int)
```

- 子句写在 **`enum` 声明那一行的末尾**（类型参数之后、换行之前），列表按书写顺序。
- 缩进块里只列变体。把 `derive` 写进块里是语法错，报 `T0478`，并在 hint 里给出
  正确写法（`enum 名字 derive Eq, Show`）。
- `derive` 在 6.4 从保留词升格为**真关键字**：旧程序里它本来就不能当名字，
  所以升格不破坏任何能编译的程序。词表见 [reserved-words.md](reserved-words.md) §2.2。

**为什么是固定集合而不是开放 trait 派生**：开放派生会把编译时间变成用户代码的
函数（每个派生展开多少、展开多深不可预测），与本项目「可预测编译时间 + 可读报错」
的卖点相悖。固定集合覆盖三个高频场景（相等、显示、编解码），代价是遇到第四种
需求只能手写——这个代价是有意接受的，重开条件见 §7。

---

## 2. Eq：与 `==` 同一个结构相等 helper

编译器为每个 `derive Eq` 的枚举补上：

```thesis
trait Eq
  fn equal(self: Self, other: Self) -> Bool
```

以及对应的 `impl Eq for <枚举>`。派生方法的函数体**没有 AST**：检查层跳过函数体
推断（`FnDecl::derived == DerivedKind::Eq`），发射器直接调用 `equalityFor(枚举类型)`
——**和 `==`、`list`/`Map` 的元素比较完全同一个 helper**。

因此语义不需要第二条定义：

| 形状 | `Eq.equal(a, b)` |
|---|---|
| 不同变体 | `false`（先比标签） |
| 同一变体 | 每个字段按 `==` 的规则逐项比较；全部相等才是 `true` |
| 递归枚举 | 自引用字段沿结构递归比较；有环的类型图由类型层的递归元数据兜住 |
| `Unit` 字段 | 没有可比值，不参与比较（与 `==` 一致） |

**前提**：每个变体的每个字段都必须**可比较**。闭包、`FloatArray`、能力不是可比较
数据；`Option` / `List` / `Result` / `Map` / `Set` / 具名枚举递归检查到叶子上。
不可比较时在 **enum 声明那一行**报 `T0478`，诊断点名 `变体.字段 -> 原因`，而不是
等一百行之外的 `==` 才炸。递归枚举在检查时按类型名去重，第二次回到同一个枚举名
就按「已经检查过」终止。

---

## 3. Show：与 example 报告同一个渲染器

编译器补上：

```thesis
trait Show
  fn show(self: Self) -> Text
```

派生方法的实现是：造一个 `thesis_format_sink_new()` 的 sink，把 `self` 的地址交给
`valuePrinterFor(枚举类型)`——**`example` 结果报告用的那个渲染器**——再用
`thesis_format_sink_finish()` 把输出收成 `Text`。

所以 `Show.show(x)` 与 `example` 报告里打印 `x` 的结果**逐字相同**：

```text
Show.show(Point.Make(1, 2))                      => "Point.Make(1, 2)"
Show.show(Tree.Node(Tree.Leaf(1), Tree.Leaf(2))) => "Tree.Node(Tree.Leaf(1), Tree.Leaf(2))"
```

**这不是序列化格式**。渲染器服务的是「人能读的诊断与报告」，它的形状可以随报告
改进而变；要机器可读的格式，用 Json（§4）或手写函数。把 `Show` 的文本当协议解析
是不被承诺的用法。

**前提**：每个字段都必须可显示。`FloatArray` 没有稳定文本，能力不是数据；违反时
同样在 enum 声明行报 `T0478`。递归枚举沿结构递归打印。

---

## 4. Json：编码 + 解码已落地（2026-11-28）

**当前行为**：`enum T derive Json` 生成普通 trait `Json` 与 impl，方法是
`encode(self: Self) -> Text`；解码走内建
`json_decode::<T>(text) -> Result<T, JsonDecodeError>`。编码/解码都只支持
**非泛型具名枚举**，失败走 `Err`，不 trap，也不生成空实现。

落地后的语义：

| 方向 | 实现 |
|---|---|
| 编码 | 变体名是对象唯一的键，字段名是该对象的键；无字段变体是 `{"Variant":{}}`；不输出空格、按声明顺序，所以同一值永远同一串字节 |
| 解码 | 变体键缺失/未知、字段缺失/多余、字段类型不符都是 `JsonDecodeError` 的 `Err`；默认严格，没有运行时宽松开关 |
| 支持的字段 | `Int` / `Bool` / `Float` / `Text` / `Option` / `List` / 嵌套的非泛型具名枚举；`Option.None` 编码成 `null` |
| 拒绝的字段 | `Bytes`（base64 约定未定）、`Decimal` / `BigInt`（JSON 表示未定）、`Path`、`Map` / `Set`（这一版只编码 `List`）、`Result`（先 `match` 开）、`FloatArray`、闭包、能力——都在 enum 声明行报 `T0478`，message 说明原因 |
| 前提 | 与 Eq / Show 同样的字段可达性检查；泛型枚举不派生（4.3 没有泛型 impl） |

**有意不做的部分**（不是遗漏）：

- 任意 JSON 值（`Null` / `Object` / `Array`）的通用表示仍由
  [examples/json.ths](../examples/json.ths) 的用户级库提供；派生 Json 面向已知形状的记录/变体，
  不替代通用 JSON 解析器。
- 不做字段改名、跳过、默认值；不做 base64 / Decimal / Map 的编码，等这些表示在规格里定死再开。
- 不做泛型枚举派生；它依赖泛型 impl，属于 4.3 之外的范围。

**后续扩展的前置条件**：给 `Bytes` / `Decimal` / `Map` 等加入编码，要先把
「同一个值只有一种 JSON 表示」写进规格并补往返测试；在那之前继续报 `T0478`。

---

## 5. 与 trait 分发、导入的关系

派生生成的是**普通 trait 声明与普通 impl**，发生在类型检查的 `prepareDerives()`
（枚举名表就位之后、`prepareTraits()` 之前）：

- 分发规则和手写 `impl` 完全一样：静态分发、按接收者的静态类型选实现；
- `fn f<T: Eq>(a: T, b: T)` 这类约束认派生出来的实现；
- 同一个枚举写 `derive Eq, Show` 时，`Eq` 的 trait 声明只加一次，每个
  `(枚举, 派生)` 一份 impl；产出顺序只取决于源码顺序，诊断与目标码稳定；
- `Eq` / `Show` 是**保留的 trait 名**：用户在同一个程序里声明同名 trait 会报
  `T0478`，而不是静默覆盖；
- 导入层在合并之后才看到生成的 trait，所以名字解析对 `Eq` / `Show` 放行，留给
  `prepareTraits()` 判定——没有 derive 也没有手写 trait 时，照旧报「没有这个
  trait」。

## 6. 诊断

全部派生错误共用 **`T0478`（DeriveUnsupported）**：名字不认识、重复、泛型枚举、
`Json` 字段不满足前提、把 `derive` 写进变体块、用户占用保留 trait 名。
一条码的理由：读者要改的是同一件事（「这条派生不能生成」），细节交给 message 与
hint 点名位置和改法。`T0475`–`T0477` 属于 6.1（资源逃逸相关），6.4 不复用。

## 7. 非目标与重开条件

**非目标**：自定义派生、字段级配置（改名 / 跳过 / 默认值）、宏、泛型枚举派生
（4.3 不做泛型 impl）、`Show` 的稳定序列化承诺。

**什么会重开固定集合**：出现**三个以上**的库各自手写同一种编解码，而它不是
相等 / 打印 / JSON 之一；或者内建派生无法表达某个必需语义。重开只允许「往固定
集合里加一项」，不允许开放用户自定义。Json 的扩展条件见 §4。
