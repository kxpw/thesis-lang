# 工作包 7.4：数值

状态：**完成（2026-11-18）**，矩阵接 BLAS 的那一半**等 4.1 合并**（如实记录，见 §5）。
设计稿 [numeric-design.md](../numeric-design.md) 先于实现合入。

## 范围

ROADMAP §3 阶段 7 的 7.4：「十进制定点数、大整数、定型的数值数组；矩阵运算经 4.1 接现成的 BLAS」。
依赖 1.7（浮点）、4.1（调 C 库）。

三样类型完整落地；矩阵这一半交付**纯 thesis 参考实现 + BLAS 接口形状 + 接入计划**，
**没有假装接了 BLAS**——本机没有 BLAS，4.1 也还在并行分支上没合并。见 §5。

## 1. 三种类型定下的形状

| | 表示 | 关键决定 |
|---|---|---|
| `Decimal` | `i128` 缩放整数，**scale 固定 4** | 加减**精确**无舍入；乘法先乘再除 `10^4`；**除法向零截断**（与 `Int / Int`、`int_from_float` 同一套舍入，见设计稿 §2.3） |
| `BigInt` | `uint32_t` 块 + 符号位，**走 1.4 的统一对象头** | 加/减/乘/除/取余/比较/符号；`text_from_bigint` / `bigint_from_text` 往返 |
| `FloatArray` | 连续 `double*` | **值语义，照 1.8 的集合**：`x = floatarray_set(x, i, v)`；`Map` 键与 `Set` 元素**不能**（照 1.7 对 `Float` 的先例） |

`Decimal` 与 `BigInt` **能做** `Map` 键和 `Set` 元素（它们是精确的，`Float` 不是）。
`Decimal` 与 `Int` / `Float` 之间**没有隐式转换**（ROADMAP §9 第 7 条）。

## 2. 实现要点

- **类型层**：`Ty::Kind` 末尾追加三种；`types.cpp` 的内建签名表只追加。
  内建以 `decimal_*` / `bigint_*` / `floatarray_*` 分组，没有新增语法（字面量与构造走函数，
  照设计稿 §2.4「不加新语法」）。
- **运行期**：`runtime/numeric_ops.{h,cpp}` 是**纯算法层**（只依赖标准库，不碰对象头），
  `runtime/numeric.cpp` 是**上堆的原语**（引用计数、按类型访问、释放胶水）。
  算法与内存分开是有意的：`numeric_ops_tests` 能在没有运行时的前提下测四则运算。
- **发射器**：`emit_numeric.cpp`（表示、相等、打印、所有权）+ `emit_numeric_const.cpp`
  （编译期常量求值）。三种类型都要参与 1.2 的结构相等与 1.4 的按类型释放。
- **泄漏**：三种新堆对象全部纳入 1.4 的活对象计数，`memory` 目标逐例断言回到基线。

## 3. 一个真实的坑（值得记下来）

**`floatarray_set` 的所有权契约一开始写错了。** 运行期的 `thesis_floatarray_set_take`
按 `_take` 约定**消费**调用方那一份引用（唯一就原地改并返回同一指针，共享就拷贝 + 释放），
但发射器只把它当普通调用——于是那一份引用被释放两次，活对象计数降到 0 以下，
`thesis_drain` 报 `unbalanced memory statistics`，表现为**退出码 70 的「运行时内部错误」**。

修法照 `list_set` 的路子：`takeUpdateSource` + `noteReleaseEffect`。

**这个 bug 只在循环里累加地改数组时出现**，单独一条 example 看不出来——
所以 `examples/matrix.ths` 的每个构造函数都是循环写法，它第一次跑就把这个 bug 撞出来了。

## 4. 验收清单（对应 ROADMAP-DETAIL §8）

| 标准 | 做法与证据 |
|---|---|
| ① 十进制定点数的四则运算与一组金融用例**逐位一致** | 金融用例的期望值用 **Python 的 `decimal` 模块**（`getcontext().prec` 提高）独立算出，写进 `examples/numeric.ths` 的 example，**按字符串逐位比较**（example 的期望值就是 `Text`，所以「逐位一致」是可断言的）。覆盖利息、分期、税费、汇率换算、百分比折扣。 |
| ② 大整数对照参考实现 | 期望值用 **Python 的任意精度 `int`** 独立算出，覆盖 `2^n`、阶乘、斐波那契大项、大数乘除。 |
| ③ 矩阵运算对照 BLAS 的测试集 | **部分达成，已如实记录**：本机**没有 BLAS**（无 OpenBLAS / MKL / 系统 BLAS），4.1（`extern fn` / `Foreign`）还在并行分支上。交付的是**纯 thesis 参考实现**（`examples/matrix.ths`，45 条 example），用**公开的、能精确复现的**小尺寸用例（单位阵、对角阵、带已知结果的小矩阵乘）对照，不是真的 BLAS。接口形状与接入计划写进设计稿 §5.1 / §5.5。 |
| ④ 新类型的相等/打印/释放/leak/MAP 键规则 | `memory` 目标逐例 leak 通过；`fixtures/phase7/` 八个反例覆盖：`BigInt` 运算符误用、`Decimal` 与 `Int`/`Float` 混算、`Decimal` 取余、`FloatArray` 参数类型/element 类型/`Map` 键/`Set` 元素。 |

## 5. 矩阵这一半为什么现在做不完

三个原因叠在一起，按顺序：

1. **本机没有 BLAS**（`find_package` 那种东西在 Windows + MSVC 上没有；没有 vcpkg / conan 缓存）。
2. **4.1 还没合并。** 调 C 库需要 `extern fn` + `Foreign` 能力，那是 4.1 的交付物，
   它在并行的 `feat/4.1-ffi` 分支上。7.4 落地时它还没有进 `main`。
3. 即使两者都有，**BLAS 的 ABI 不平凡**：`cblas_dgemm` 要一个列主序的连续缓冲区，
   而 `FloatArray` 的布局要对上；`uLong` 之类的整型宽度在 Windows 上与 LP64 不同。
   这需要一个适配层，不是一行 `extern fn` 能解决的。

**所以本包交付的是「接缝」**：设计稿 §5.1 写清 BLAS 需要的 C 接口形状，
§5.5 写清 4.1 合并后怎么接（哪几个 `extern fn`、缓冲区怎么传、测试怎么对照）。
`examples/matrix.ths` 是纯 thesis 的参考实现，它的结果就是将来对 BLAS 的期待值。

## 6. 实测结果

| 项 | 结果 |
|---|---|
| 构建 | `build.cmd` 全绿（MSVC 18 + LLVM 23.1.5，Release） |
| `ctest` | **23/23 通过**（基线 20 + `numeric_ops` / `numeric_runtime` / `numeric` 三个新目标），270.25 s |
| `thesis test examples` | **735 条通过**（基线 585 + `numeric.ths` 105 + `matrix.ths` 45），逐例 leak 通过 |
| `examples/numeric.ths` | 105 条 example |
| `examples/matrix.ths` | 45 条 example |
| 反例夹具 | `cpp/fixtures/phase7/` 八个 |
| 文档 | `cpp/docs/numeric.md`（照 `cpp/docs/floats.md` 的格式）；`LANGUAGE.md` 加对应小节 |

## 7. 没有做的

- **BLAS 真实对接**（§5 的三个原因）。留的是设计稿里的接缝与接入计划。
- 任意精度**有理数**、`Decimal` 的其它 scale、复数、GPU、稀疏矩阵——设计稿 §6 明确不做。
- `FloatArray` 没有做成泛型数值数组（`Array<Int>` 之类）：那需要单态化，超出这一包。

## 8. 过 ROADMAP §4 的两问

**第一问：它让六条原则里的哪一条变弱了？**
没有变弱。三种类型都是**具名的、精确的**：`Decimal` 让「金额」不必落在 `Float` 的近似上，
`BigInt` 让溢出从「静默回绕」变成「显式选一个不会回绕的类型」，`FloatArray` 是值语义、没有别名。
代价是语言多了三个内建类型名（原则 03「写法唯一」的压力），所以**没有新增语法**——
构造与运算都是函数，和 `text_*` / `list_*` 同一层。

**第二问：有没有让「意图和例子进语法」这个卖点更强？**
**更强了，而且是这一包最实在的收获。** 金融用例的期望值是**逐位精确**的字符串，
所以「这条 example 通过」这件事本身就是一条可执行的业务规则——这正是原则 02 想要的形状。
在 `Float` 上写金额的 example 只能写「约等于」，那会让「例子是规格」变模糊（1.7 已裁决不做容差比较）；
`Decimal` 把这类例子变成精确的。
