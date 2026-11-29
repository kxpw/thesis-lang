# Decimal / BigInt / FloatArray（工作包 7.4）

状态：2026-11-18 完成 Decimal、BigInt、FloatArray 三样与矩阵的**纯 thesis 参考
实现**。「矩阵运算经 4.1 接现成的 BLAS」这一条**未接**，理由见 §7。验收记录见
[工作包证据](../../specs/verifications/PHASE-7.4.md)。

三个类型解决的是三类「算不出来 / 算错了」的问题：

| 场景 | 今天的写法为什么不行 | 这里的答案 |
|---|---|---|
| 利息、分期、税费、汇率、折扣 | `Float` 的 `0.1 + 0.2 != 0.3`；`19.99 * 3` 不是 `59.97` | `Decimal`：精确的十进制定点数 |
| 阶乘、`2^n`、大数模幂 | `Int` 是 i64，20! 就溢出；`ROADMAP.md` §9 第 6 条已定**保持回绕** | `BigInt`：任意精度整数 |
| 一排浮点数求和 / 均值 / 做矩阵乘 | `List<Float>` 每个元素一次指针解引用 + 一次引用计数 | `FloatArray`：连续的裸 `double` |

设计稿在 [specs/numeric-design.md](../../specs/numeric-design.md)。那里面写了
每一处「为什么这么定」，这里只写**现行规则**。

---

## 1. `Decimal`：十进制定点数

### 1.1 表示与范围

`Decimal` 是 **scale 固定 4 位**的十进制小数：值是 `unscaled / 10^4`，`unscaled`
是有符号 128 位整数（两个机器字）。范围是 `|值| <= 100000000000000`（15 位
整数位，不到 1 千万亿）。

**为什么 scale 固定**：表示唯一 ⇒ 同一个数只有一种 `unscaled` ⇒ `==` 就是比
整数 ⇒ 它是良定义的等价关系 ⇒ 能做 `Map` 的键。随值的 scale 会让这三条全部
变成「依值而定」。

```thesis
fn decimal_text(value: Text) -> Text
  intent "十进制文本原样打印回来：固定的 4 位小数，符号在前，没有负零。"
  example decimal_text("1.25") => "1.2500"
  example decimal_text("-0.5") => "-0.5000"
  example decimal_text("0") => "0.0000"
  otherwise → decimal_print(decimal_from_text(value))

fn decimal_print(value: Option<Decimal>) -> Text
  intent "把可能是 None 的解析结果打印成文本。"
  example decimal_print(decimal_from_text("1.25")) => "1.2500"
  example decimal_print(decimal_from_text("1.25000")) => "拒绝"
  otherwise → match value
    Option.Some(number) → text_from_decimal(number)
    Option.None → "拒绝"
```

### 1.2 没有字面量语法

`Decimal` **不接受字面量**（没有 `1.25d`）：1.7 已经把 `Float` 的字面量规则钉住
（`1.5` 是 `Float`，`1.` 和 `.5` 不是字面量），再加一个看着一样、语义不同的写法
就是 1.10「一种写法」要消灭的东西。构造只有一条路：

```text
decimal_from_text("1.25")   # Option<Decimal>
```

`decimal_unwrap(o: Option<Decimal>) -> Decimal` 把 `Some` 取出来，`None` 是
运行期陷阱。它的用途只有一个：**把编译期已知能构造出来的常量写成 `Decimal`**。
需要 `Option` 语义的地方用 `match`，不要用它。

### 1.3 运算

| 运算 | 规则 |
|---|---|
| `+` `-` | 精确（两个缩放整数相加减） |
| `*` | 先乘整数再按 scale 向零截断；**中间值可证不溢出**（上界 1e18 让 `\|A·B\| <= 1e36`，而结果判据是 `\|A·B\| <= 1e22`，两种情形都只涉及 64 位除法） |
| `/` | `(A·10^4) / B`，**向零截断** |
| `<` `<=` `>` `>=` | 精确的整数比较 |
| 一元 `-` | 精确 |
| `%` | **没有** |

**除法的舍入写死为向零截断**，理由三条：和 `Int / Int`、`int_from_float` 是
同一条规则；误差界单边（不到 1 个最低位）；业务上的「四舍五入」应该是显式的，
不该藏在除法的默认行为里。需要舍入时用：

```text
decimal_round(x, places)   # places ∈ 0..4，四舍五入、远离零
```

`places` 超出 `0..4` 时原样返回（这不是错误，也不需要 `Result`）。

**溢出是运行期陷阱**（和 `Int` 除零同一处理）：`Decimal` 有明确上界，越过它说明
这个算法不适合用 4 位小数。**除零也是陷阱**：`Decimal` 没有 inf/NaN —— 那正是
它存在的理由。

### 1.4 与 `Int` / `Float` 的关系：没有隐式转换

和 1.7 定下的规矩一致（`ROADMAP.md` §9 第 7 条）：只有显式函数，没有提升。

| 函数 | 约定 |
|---|---|
| `decimal_from_int(n: Int) -> Option<Decimal>` | `\|n\| > 1e14` 时 `None` |
| `decimal_from_text(s: Text) -> Option<Decimal>` | 见 §1.5 |
| `text_from_decimal(x: Decimal) -> Text` | 固定 4 位小数 |
| `int_from_decimal(x: Decimal) -> Option<Int>` | 向零截断 |
| `decimal_round(x: Decimal, places: Int) -> Decimal` | 远离零 |
| `decimal_from_float` / `float_from_decimal` | **不做** |

最后两条为什么不做：从 `Float` 到 `Decimal` 一定是猜（`0.1` 的 binary64 值不是
1/10）；而加一个 `float_from_decimal` 就会有人拿它当桥梁，
`float_from_decimal(decimal_from_text("0.1")) == 0.1` 是 `true` 而
`decimal_from_text("0.1") == 0.1` 是**类型错误** —— 这个对比会让读者以为两者可以
混用。要转就显式写两步：`text_from_float` 然后 `decimal_from_text`。

### 1.5 解析与打印

**解析**整串消费，不 trim、不认指数/千分位、不忽略内嵌 NUL 之后的字节：

| 输入 | 结果 |
|---|---|
| `"1.25"`、`"-0.5"`、`"+2.5"`、`"1."`、`".5"` | `Some` |
| `"1e3"`、`" 1.5"`、`"1.5 "`、`"0x10"`、`""`、`"."` | `None` |
| `"1.25000"`（小数位 > 4） | `None` —— **不静默截断** |

小数点两边至少一边有数字（`1.` 和 `.5` 都接受）—— 这和 `text_to_float` 一致；
`Float` 的**字面量**更严是为了让 `0..n` 无歧义，而这里处理的是一串外部文本。

**打印**永远 4 位小数，符号在前，不带前导 `+`，不做千分位，**没有负零**
（`decimal_from_text("-0.00")` 打印成 `"0.0000"`）。保留尾随零有两个好处：
同 scale 的数并排时小数点对齐；以及让「逐位一致」这条验收有一个稳定的字符串。

### 1.6 相等、比较、`Map` 键

`==` / `!=` / 关系比较全是**精确**的（比缩放整数）。`Decimal` **能**做 `Map` 的键
和 `Set` 的元素，含它的复合键（`Set<List<Decimal>>` 之类）也可以。

判据不是「它是不是数字」，而是**它的 `==` 是不是等价关系**。`Float` 不能做键是
因为 NaN 不等于自己；`Decimal` 没有 NaN、表示唯一，所以能做。

---

## 2. `BigInt`：任意精度整数

### 2.1 表示

符号 + 无符号量值，limb 是 `uint32_t`，小端，**规范化唯一**（零只有一种表示、
没有高位零）。limbs 直接放在 payload 后面（不用 `std::vector`），所以释放只有
一条路径：`free` 一次。

### 2.2 运算：**函数，不是运算符**

| 函数 | 约定 |
|---|---|
| `bigint_from_int(n: Int) -> BigInt` | 精确 |
| `bigint_from_text(s: Text) -> Option<BigInt>` | 可选符号 + 十进制数字；`"-0"` 得到 `0` |
| `text_from_bigint(x: BigInt) -> Text` | 最短十进制写法，零是 `"0"` |
| `bigint_to_int(x: BigInt) -> Option<Int>` | 装不进 i64 时 `None` |
| `bigint_add` / `bigint_sub` / `bigint_mul` | 精确，**永不溢出** |
| `bigint_div` / `bigint_rem` | `Result<BigInt, BigIntError>`，向零截断 |
| `bigint_negate` | |
| `bigint_compare(a, b) -> Int` | `-1` / `0` / `1` |
| `bigint_unwrap(o: Option<BigInt>) -> BigInt` | 理由同 `decimal_unwrap` |

**为什么不用运算符**：`+ - * /` 在 `Int`、`Float`、`Text`、`Decimal` 上各有含义。
写成函数名字，「这一步会分配」和「这一步可能失败」就看得见。`a + b` 用在
`BigInt` 上是 `T0411`。

**除零是值**（`Err(BigIntError.DivideByZero)`），不是陷阱 —— 和大数的数据来自
外面有关：「除以 0」在那里是数据问题，不是程序错误。这需要先声明错误类型：

```text
enum BigIntError
  DivideByZero
```

`Decimal` 的除零是陷阱，`BigInt` 的是值 —— 这个不一致是**故意的**：`Decimal`
有上界、除零一定是算错了；`BigInt` 的除数来自外部输入。

### 2.3 没有上界，也没有快速乘法

内存耗尽才停。乘法是教科书式 `O(n·m)`，除法是 Knuth Algorithm D。**明确不做**
Karatsuba / FFT —— 验收要的是 100 位数量级（12 个 limb），快速乘法会把这一包
拖成两包。也**不做**素数判定、模幂。

### 2.4 相等与 `Map` 键

表示规范唯一 ⇒ `==` 是等价关系 ⇒ `BigInt` **能**做 `Map` 的键和 `Set` 的元素。
判据和 `Decimal` 同一条。

---

## 3. `FloatArray`：定型数值数组

### 3.1 表示

`{ i64 个数, i64 容量, double 元素[] }`，行主序、连续。元素是**裸 `double`**，
不是装箱的 `Float` —— 这是它单独存在的唯一理由：一次遍历没有一次引用计数。

### 3.2 操作：值语义，照 1.8 的集合

| 操作 | 约定 |
|---|---|
| `floatarray_new(n, value)` | `n < 0` 视为 `0` |
| `floatarray_from_list(xs)` / `floatarray_to_list(xs)` | 拷贝元素 |
| `len(xs)` | **复用 `len`**，和 `List` / `Map` / `Set` 同一个名字 |
| `floatarray_get(xs, i) -> Option<Float>` | 越界 `None` |
| `floatarray_set(xs, i, v) -> FloatArray` | **返回新值**：`xs = floatarray_set(xs, i, v)`。越界时返回原值（不陷阱） |
| `floatarray_slice(xs, begin, end)` | 和 `list_slice` / `text_slice` 同一套夹取规则 |
| `floatarray_sum(xs) -> Float` | **从左到右顺序累加** |
| `floatarray_mean(xs) -> Float` | 空数组返回 `0.0` |
| `floatarray_bytes_view(xs) -> Bytes` | 元素区的字节视图（见 §7.2） |

**求和不做归约、不做 Kahan**：顺序累加的每一步都是确定的 binary64 运算，换算法
就换答案，而 example 要钉住的是**确定的**答案。

`floatarray_set` 在唯一持有者时**原地**改（和 1.8 对 `List` 的「不慢」是同一条
保证），共享时拷贝一次。所以循环里 `xs = floatarray_set(xs, i, v)` 是线性的。

### 3.3 `Map` 键：**不能**

`FloatArray` 的元素是 `Float`，而 1.7 已经把 `Float` 挡在键外（NaN 不等于自己）。
所以含 `FloatArray` 的键必须拒绝（`T0414`）。判据是「它的元素是 NaN 不等于自己
的那种数」，不是「它是数组」。

**这是本包里唯一一个「看起来应该能、实际不能」的类型。**

### 3.4 已知限制

只有一个 `FloatArray`：没有 `IntArray`、没有 `Array<Text>`、没有泛型 `Array<T>`
（那需要单态化，超出这一包）。长度是**运行期**的事，没有「编译期已知长度」的
说法 —— 所以「4×4 矩阵」的类型是 `(FloatArray, Int, Int)`，不是 `Matrix<4, 4>`。

---

## 4. 三个类型共用的事情

### 4.1 引用计数（照 1.4 的统一对象头）

| 类型 | 运行期表示 | 参与 RC | 堆类型 |
|---|---|---|---|
| `Decimal` | `{ i64, i64 }` 纯值 | **否**（同 `Float`） | — |
| `BigInt` | `ptr`，载荷大小可变 | **是** | `THESIS_HEAP_BIGINT = 7` |
| `FloatArray` | `ptr`，载荷大小可变 | **是** | `THESIS_HEAP_FLOATARRAY = 8` |

两个堆类型的描述符里 `visit` 都是 `nullptr`：载荷里没有指针，给了 `visit` 就会把
数值当指针读。

### 4.2 相等与打印

| 类型 | `==` | 打印 |
|---|---|---|
| `Decimal` | 精确（比缩放整数） | `1.2500`（固定 4 位） |
| `BigInt` | 精确（规范化后比符号 + limb） | `-123`（最短十进制） |
| `FloatArray` | **不可比较** | `floatarray[1, 2.5]` |

`FloatArray` 的比较可以用 `floatarray_sum(xs) == floatarray_sum(ys)` 或自己写
逐元素循环（见 `examples/matrix.ths` 的 `mat_equal`）。

### 4.3 编译期与运行期是同一份实现

四条 `Decimal` 转换、`Decimal` 的四则与比较、`BigInt` 的构造与打印、`BigInt`
的比较，在 example 的常量求值里走的是**运行期同一份** `runtime/numeric_ops.h`。
所以「编译期算的」和「运行期算的」不可能是两个数 —— 这正是验收①「逐位一致」
能成立的前提。

### 4.4 ABI 的一条硬约束（实现者必读）

`Decimal` 的**所有运行期原语都走指针**（`const Decimal *` / `Decimal *out`），
不按值传结构体。原因：MSVC 对 **16 字节结构体返回值**用隐藏指针 ABI（`sret`），
而 LLVM 的默认约定返回到两个寄存器 —— 两者对不上，生成的程序在调用点直接段
错误（`0xC0000005`），而同样的 C++ 调用从测试里跑却一切正常。

同样的坑还有第二个面：`format` / `text_from_*` 这些被 `valuePrinterFor` 按名字
找的函数必须**无条件声明**在 `emitRuntime()` 里，否则在还没人调用它们的程序里
`getFunction` 返回 `null`，`CreateCall` 拿 null 当被调用者 → 段错误。

---

## 5. 内建函数总表（38 个）

| 类型 | 函数 |
|---|---|
| `Decimal` | `decimal_from_text`、`decimal_from_int`、`text_from_decimal`、`int_from_decimal`、`decimal_round`、`decimal_unwrap` |
| `BigInt` | `bigint_from_int`、`bigint_from_text`、`text_from_bigint`、`bigint_to_int`、`bigint_add`、`bigint_sub`、`bigint_mul`、`bigint_div`、`bigint_rem`、`bigint_negate`、`bigint_compare`、`bigint_unwrap` |
| `FloatArray` | `floatarray_new`、`floatarray_from_list`、`floatarray_to_list`、`floatarray_get`、`floatarray_set`、`floatarray_slice`、`floatarray_sum`、`floatarray_mean`、`floatarray_bytes_view` |
| `Float` 数学 | `float_sqrt`、`float_sin`、`float_cos`、`float_tan`、`float_log`、`float_exp`、`float_floor`、`float_ceil`、`float_round`、`float_abs`、`float_pow` |

`float_*` 那十一个全是 `<cmath>` 的薄封装：**输入输出都是 `Float`**，所以
`float_floor(2.7)` 是 `2.0` 而不是 `2` —— 语言没有隐式转换，要整数就写
`int_from_float`。NaN 与无穷按 IEEE 原样传出（`float_sqrt(-1.0)` 是 NaN），
不在这里改语义。例子见 [examples/math.ths](../../examples/math.ths)。

这张表和 `cpp/src/thesis/numeric_builtins.h`、`cpp/tests/numeric.cpp` 的三处必须
一致；`numeric` 这个 CTest 目标会核对。

---

## 6. 矩阵运算：纯 thesis 参考实现（**不是 BLAS**）

[examples/matrix.ths](../../examples/matrix.ths) 给的是 `FloatArray` 上的矩阵
运算：单位阵、对角阵、逐元素读写、数乘、加、减、矩阵乘（朴素三重循环）、转置。

对照的是 **Netlib BLAS 测试集（`dblat3`）的输入族**：小整数和 2 的幂。

| 用例 | 数值 |
|---|---|
| 单位阵 × 任意阵 | 等于它自己 |
| `diag(2,3,4) × diag(5,6,7)` | `diag(10,18,28)` |
| `[[1,2],[3,4]] × [[5,6],[7,8]]` | `[[19,22],[43,50]]` |
| 全 `0.5` 的 3×3 × 全 `0.25` 的 3×3 | 每个元素 `0.375` |
| `(A·B)ᵀ` vs `Bᵀ·Aᵀ` | 相等 |
| `A·B` vs `B·A` | 不等 |

**为什么只选这种输入**：语言里的 `Float` 是精确比较（1.7），没有容差。小整数和
2 的幂让每一步乘加都是精确的 binary64 运算，于是「逐元素相等」是一句能成立的
断言。**明确没有测**任意实数（`0.1` 之类）的矩阵乘 —— 那需要容差，而语言没有。

---

## 7. BLAS：**未接**（等 4.1）

### 7.1 为什么做不完

| 事实 | 后果 |
|---|---|
| 4.1（`extern fn` / `Foreign`）在另一个分支上并行做，**未合并** | `extern fn cblas_dgemm` 现在过不了 check（`extern` 还是保留词） |
| 本机没有任何 BLAS（无 OpenBLAS / MKL / 系统 BLAS） | 即使语法有了，也没有东西可链 |

`ROADMAP.md` 的 7.4 依赖列写的是「1.7、4.1」—— 一半的依赖没到位。

### 7.2 已经为 4.1 留好的接缝

`floatarray_bytes_view(xs) -> Bytes`：把数组的元素区看成一段字节。

**它现在是拷贝的。** 真正的零拷贝需要让 `FloatArray` 的载荷头同时充当 `Bytes`
的长度头，那会改动 `FloatArray` 已经公开的布局（「元素从 +16 开始」）。所以这一条
如实标注为**尚未就绪**：`cblas_dgemm` 的 `C` 是**输出**参数，拷贝版视图的写入
调用者看不到。

### 7.3 接入计划

1. 4.1 落地 `extern fn` + `Foreign` 能力，写最小的 `dgemm` 形状。
2. `floatarray_bytes_view` 改成真正的借用（新增一个「借用视图」堆类型，由数组
   拥有）。
3. `examples/matrix_blas.ths`：用 `THESIS_BLAS` 分成两条路（有库走 `cblas_dgemm`，
   没有库走参考实现），**两条路必须给出同一个答案**。
4. 同一套 BLAS 测试集跑两遍，逐元素精确相等。
5. 性能预算进 2.9。

`cblas_dgemm` 的形状（行主序）：

```c
void cblas_dgemm(CBLAS_LAYOUT layout, CBLAS_TRANSPOSE transA, CBLAS_TRANSPOSE transB,
                 int M, int N, int K, double alpha,
                 const double *A, int lda, const double *B, int ldb,
                 double beta, double *C, int ldc);
```

`FloatArray` 存的就是行主序的连续 `double`，和 `CblasRowMajor` 完全对上，不需要
转置。

---

## 8. 已知不做

| 不做 | 为什么 |
|---|---|
| 任意精度有理数（`Ratio`） | 约分需要 gcd，是另一套数论实现；`Decimal` 的 4 位小数够金融场景 |
| `Decimal` 的其它 scale（`Decimal<2>`、`Decimal<6>`） | 泛型常量参数是 4.3 之后的事；现在做会让三条保证全部变成「依 scale 而定」 |
| 复数 | 没有战场需求 |
| GPU / 张量 / 稀疏矩阵 | 需要一整套运行时 |
| `Float` ↔ `Decimal` 转换 | §1.4 |
| `FloatArray` 做 `Map` 键 | §3.3 |
| `BigInt` 的快速乘法 / 素数 / 模幂 | §2.3 |
| 泛型 `Array<T>` / `IntArray` | §3.4 |
| `Decimal` 的 `%` | 定点余数没有广泛共识的含义 |
| **BLAS 对接** | §7 |