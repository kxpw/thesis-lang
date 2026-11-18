# 数值：设计稿（工作包 7.4）

状态：**草稿（2026-11-18）**，先于实现。格式照 [const-design.md](const-design.md)：
理由写在这里，代码里只留结论。

这一包落的是三样新类型——`Decimal`（十进制定点数）、`BigInt`（任意精度整数）、
`FloatArray`（定型数值数组）——加一份**矩阵运算的纯 thesis 参考实现**。

「矩阵运算经 4.1 接现成的 BLAS」这一半**现在做不完**，理由见 §7：4.1（调 C 库）
还在另一个分支上并行做，本机也没有任何 BLAS 库。所以那一条只做到「FFI 就绪的形状
+ 可执行的接入计划 + 能对照 BLAS 测试集的纯 thesis 实现」，并明确标注未接。

---

## 1. 要解决的问题

`ROADMAP.md` §10 第 2 条「数的种类」在 1.7 定下的答案是「`Int`、`Float`、`Bytes`
就够前三个战场用，定宽整数只在调 C 库的边界上出现」。阶段 7 是「脚本与数据」，
它的第一个敌人是**算得对不对**：

| 场景 | 今天写不出来 / 写出来是错的 | 缺什么 |
|---|---|---|
| 利息、分期、税费、汇率、折扣 | `0.1 + 0.2 != 0.3`；`19.99 * 3` 在 binary64 里不是 `59.97` | **精确**的十进制运算 |
| 阶乘、`2^n`、大数模幂 | `Int` 是 i64，20! 就溢出了；`ROADMAP.md` §9 第 6 条已定 **`Int` 溢出回绕**，不改 | 任意精度整数 |
| 一排浮点数求和 / 求均值 / 求内积 | `List<Float>` 是 `{长度, 元素指针}` 加**装箱**的引用计数；逐元素求和要走装箱路径 | 连续存储的 `double` 数组 |
| 矩阵乘 | 没有数组、没有外积循环的自然写法（能写，但每个元素一次 `list_get`） | 数组 + 现成的 BLAS |

四条都不是「语法不方便」，是**算不出来**或**算错**。这就是 7.4 的立足点。

---

## 2. 十进制定点数 `Decimal`

### 2.1 类型名

**`Decimal`**。否掉的候选：

| 候选 | 为什么不用 |
|---|---|
| `Money` / `Money64` | 名字把**用途**写进了类型。汇率、税率、单价、量纲换算都是十进制定点数，不是「钱」；名字一窄，人就会去写第二个、第三个同构类型 |
| `Fixed` / `FixedPoint` | 这个名字暗示「scale 是类型参数」（`Fixed<2>`、`Fixed<4>`）。本包**不做**多 scale（§6），叫 `Fixed` 会让人以为能做 |
| `Decimal128` | 引出「有没有 `Decimal64`、`Decimal256`」的问题，而本包只做一种 |
| `Real` | 和 `Float` 分不开，读签名的人看不出它精确 |

`Decimal` 只说自己是什么（十进制小数），不说用途，也不暗示参数化。

### 2.2 表示：`i128` 缩放整数，**scale 固定为 4**

```c
// cpp/runtime/numeric.h
struct ThesisDecimal {   // 载荷是 16 字节，两个 i64 小端拼成一个 i128
  int64_t lo;
  int64_t hi;
};
```

值 = `unscaled / 10^4`，`unscaled` 是 `__int128` 有符号整数。

**为什么 scale 固定为 4 而不是随值走：**

随值走（每个值自带一个 scale，像 .NET 的 `System.Decimal`）能多存几位，
但代价是三样都变坏：

1. **加法的对齐**要先把两边撑到 `max(scaleA, scaleB)`，中间结果可能溢出 128 位 ——
   那就必须给出「溢出怎么办」，而溢出本该是**做不到**的事（见下一条）。
2. **相等不再是一句话**。`1.50` 和 `1.5` 值相同表示不同，于是「结构相等」和
   「数值相等」分家，`Map` 的键语义、`==`、example 的比较全部要各自定义一遍。
   1.7 的教训就在这儿：`Float` 之所以能做 `List` 元素却**不能**做 `Map` 键，就是
   因为它的相等不是良定义的等价关系（NaN 不等于自己）。这里不能再造一个。
3. **没有上界**。「这个数能不能表示」变成运行期问题，签名的信息量就掉了一半。

固定 scale 换来的是三句话都能写死：

- 表示**唯一**：同一个数只有一种 `i128`，于是 `==` 就是比两个 `i128`。
- 加、减**精确**：`i128` 的加法没有舍入。
- 乘法可以**证明不溢出，也可以证明溢出**：见 §2.3。

**为什么是 4 位：** 小数点后 4 位覆盖了绝大多数金融场景（分 = 2 位、基点 = 4 位、
印花税、汇率中间价的常见报价精度），同时给乘法留出足够的余量（§2.3）。

**上界**：`|值| < 2^63 / 10^4 ≈ 9.22 × 10^14`，即 **不到 1 千万亿**（15 位整数位）。
这个上界写在文档里，不是运行期发现的事情。

### 2.3 四则运算与除法的舍入规则

记 `S = 10000`（`10^4`），值 `a = A/S`、`b = B/S`，`A`、`B` 是 `i128`。

| 运算 | 算法 | 舍入 |
|---|---|---|
| `a + b` | `(A + B) / S` | 精确，不涉及除法 |
| `a - b` | `(A - B) / S` | 精确 |
| `-a` | `-A / S` | 精确 |
| `a * b` | `(A * B) / S` | **定点乘法**：先乘出 `A*B`（最多 2^125 的中间值），再除 `S` 截断 —— 见下 |
| `a / b` | `(A * S) / B` | **定点除法**：先乘 `S` 再除 —— 见下 |

**乘法的溢出判定（写死，运行期陷阱）：**

`|A| ≤ 2^63`、`|B| ≤ 2^63`，所以 `|A*B| ≤ 2^126`，`__int128` 装得下 ——
**中间结果永不溢出**，只有**结果**可能超出 `|result| ≤ 2^63`。判定就是
`|A*B| > 2^63 * S`，真实而且可证。这一步为什么重要：如果先除后乘或者用浮点
近似，溢出就变成「有时对、有时丢低位」，那样的错误比陷阱难查一百倍。

**除法的舍入：向零截断（truncate toward zero），不做银行家舍入。**

理由三条：

1. **和整数除法一致**。这门语言里 `Int / Int` 和 `int_from_float` 都是向零截断
   （1.7 定的）。定点除法再选另一种，就等于在同一门语言里给「除法」两种舍入
   规则，而写代码的人不会看签名去分辨。
2. **可预测**。向零截断的误差界是**单边**的：`|a/b - trunc| < 1 个最低位`，而且
   符号一定与真商的符号相同或为零。银行家舍入依赖「第 5 位是奇是偶」，人看着
   数字估不出来。
3. **金融上更该显式**。分期的最后一期、税费的四舍五入、汇率的进位方向，都是
   **业务规则**，不是算术规则。把业务规则藏进除法的默认舍入里，读代码的人就得
   记住这个语言选了什么。所以默认是「截断」，需要特定舍入时写成显式函数
   （本包给 `decimal_round(x, places)`，见 §2.5）。

**除零**：和 `Int` 一样，**运行期陷阱**（退出码 70，第一行 `thesis: 除以零`）。
不走 `Float` 的 inf/NaN 那一套：`Decimal` 没有无穷大，也没有 NaN —— 那正是它
存在的理由。

**结果的舍入位置只有一个**：`(A*S)/B` 这一步。中间乘法 `A*S` 精确
（`|A| ≤ 2^63`，乘 `10^4` 得 `≤ 2^77`），所以误差只来自最后那一除。

### 2.4 字面量与构造写法：**不加新语法**

不引入 `1.25d` 这种字面量，理由：

1. **加语法要过 ROADMAP §4 两问**，而这里没有必要。`decimal_from_text` 已经能把
   任意十进制文本转成 `Decimal`，而且是 `Option<Decimal>`（不可表示的数返回
   `None`，而不是让字面量在编译期报错）。
2. **1.7 的字面量规则是被钉住的**：`1.5` 是 `Float`，`1.` 和 `.5` 不是字面量
   （为了让 `0..n` 没有歧义）。再加一个 `1.25d`，`1.25` 和 `1.25d` 之间就多了一
   条「看着一样、语义不同」的规则 —— 那正是 1.10「一种写法」要消灭的东西。
3. **`const` 已经能表达常量**。顶层和函数体里的 `const RATE: Decimal = decimal_from_text("0.13")`
   就是常量，而且是**编译期求值**的（见 §2.7）。

所以写法只有一个：

```text
const RATE: Decimal = decimal_unwrap(decimal_from_text("0.1300"))
```

**顶层 `const` 的 `Decimal` 目前还不支持**（`const` 只能放 LLVM 的不可变全局，
而 `Decimal` 是结构体常量；见 §6 与 `cpp/docs/numeric.md` §1.2）。现行写法是在
函数体里用 `let`：

```thesis
fn daily_rate() -> Decimal
  intent "每天的利率是 0.1300 除 365，向零截断到 4 位小数。"
  example daily_rate() => decimal_unwrap(decimal_from_text("0.0003"))
  otherwise → decimal_unwrap(decimal_from_text("0.13")) / decimal_unwrap(decimal_from_text("365"))
```

`decimal_from_text(s: Text) -> Option<Decimal>`：

- 接受：可选正负号、至多一个 `.`、小数点两边至少一边有数字、总小数位 **≤ 4**。
  被接受的串里，整数位不限（只要值不越过 §2.2 的上界）。
- **不接受**：指数形式（`1e3`）、空白（前后都不 trim）、千分位、`+` 之外的前缀、
  内嵌 NUL 后跟剩余字节。
- **小数位超过 4 位返回 `None`**，**不静默截断**。理由：`"0.12345"` 丢掉第 5 位的
  那一刻，它就只是一个近似值了；而「构造一个 `Decimal`」这个动作的语义是
  「把这个十进制数装进去」。要截断就显式 `decimal_round`。
- 值超出上界返回 `None`。

### 2.5 与 `Float` / `Int` 的关系：**没有隐式转换**

`ROADMAP.md` §9 第 7 条已经把「只有显式转换函数，没有隐式提升」定了，7.4 照办：

| 函数 | 结果与约定 |
|---|---|
| `decimal_from_int(n: Int) -> Option<Decimal>` | `\|n\| > 922337203685477` 时 `None`（装不进 4 位小数） |
| `decimal_from_text(s: Text) -> Option<Decimal>` | 见 §2.4 |
| `text_from_decimal(x: Decimal) -> Text` | **永远 4 位小数**，见 §2.6 |
| `int_from_decimal(x: Decimal) -> Option<Int>` | 向零截断；超出 i64 时 `None` |
| `decimal_round(x: Decimal, places: Int) -> Decimal` | `places ∈ 0..4`；**四舍五入、远离零**（half away from zero）；其它 `places` 返回原值（不变） |
| `decimal_from_float(x: Float) -> Option<Decimal>` | **不做** |
| `float_from_decimal(x: Decimal) -> Float` | **不做** |

**最后两条为什么不做**：从 `Float` 到 `Decimal` 一定是猜（`0.1` 的 binary64 值
不是 1/10，它是 `0.1000000000000000055511151231257827`）；猜出来的 `Decimal`
再打印回去，用户会看到一个他没写过的数。而 `decimal_from_float(0.1) ==
decimal_from_text("0.1")` 这件事，在 `Float` 这边**没有可判定**的定义（是按最短
往返文本算，还是按最近的 4 位小数算？）。**要转就说明要几轮舍入** —— 那属于
`text_from_float` 之后接 `decimal_from_text`，两件事都显式写出来，谁都能读懂。

`float_from_decimal` 数字上没歧义（`Decimal` 是有理数，binary64 是最近的），但
**加它就会有人拿它当桥梁**：`float_from_decimal(decimal_from_text("0.1")) == 0.1`
是 `true`，而 `decimal_from_text("0.1") == 0.1` 是类型错误 —— 这个对比会让读者
以为两者可以混用。不做，少一个误用入口。

### 2.6 打印：`text_from_decimal` 的输出格式

**永远 4 位小数，符号在数字前，不带前导 `+`，不做千分位。**

| 值 | 输出 |
|---|---|
| `decimal_from_text("1.25")` | `"1.2500"` |
| `decimal_from_text("-0.5")` | `"-0.5000"` |
| `decimal_from_text("0")` | `"0.0000"` |
| `decimal_from_text("-0.00")` | `"0.0000"`（没有负零 —— 缩放整数里 0 就是 0） |
| `decimal_from_text("123456.7891")` | `"123456.7891"` |

**为什么保留尾随零**：`"1.2500"` 与 `"1.25"` 在数值上相等，但在**表示**上不等。
保 4 位让「同 scale」这件事肉眼可见 —— 一个 4 位小数的金额和另一个并排时，小数点
是对齐的。这一条也直接服务验收①「逐位一致」：期望值和实际值是同一个字符串。

**格式固定还有一个好处**：`Decimal` 的 example 期望值可以写成
`decimal_from_text("1.2500")`，这个调用是编译期能求值的（§2.7），
所以「逐位一致」这件事在编译期和运行期用的是**同一份**格式化代码。

### 2.7 相等、比较、常量求值

| 项 | 规则 |
|---|---|
| `==` / `!=` | 比缩放整数 `i128`，**精确**。因为表示唯一，结构相等就是数值相等 |
| `<` `<=` `>` `>=` | 同一套 `i128` 比较 |
| `+ - * /` | §2.3；**没有 `%`**（定点余数没有广泛共识的含义，需要时写成 `x - y * int_from_decimal(x / y)`） |
| unary `-` | 精确 |
| 与 `Int` / `Float` 混用 | `T0411`（`BinaryNotApplicable`），没有隐式转换 |
| `Map` 键 / `Set` 元素 | **可以**，见下 |
| 顶层 `const` / example 常量 | **可以**，编译期用同一份算法求值 |

**example 常量求值**：`decimal_from_text("1.2500")`、`text_from_decimal(…)` 和
`Decimal` 之间的 `+ - * /` 与比较都在编译期算出来（`types_example_constants.cpp`
的常量骨架里加一种 `Value` 分支）。四条转换里 `decimal_from_int` /
`decimal_from_text` / `int_from_decimal` / `decimal_round` 都走同一条路。
**编译期和运行期必须是同一份实现**——所以 `decimal_from_text` 的解析器放在
`cpp/runtime/numeric_parse.h`，前端和运行期都只 include 它，和 1.7 的
`float_format.h` 同一个办法。

### 2.8 `Map` 键 / `Set` 元素：**能**

1.7 把 `Float` 挡在键外的理由只有一条：**NaN 不等于自己**，于是「等价关系」不成立，
   集合语义就没有意义（`Set` 里放两个 `NaN` 还是放一个？删掉哪个？）。

`Decimal` **没有**这个问题：它的值集是有理数的一个有限子集，表示唯一，`==` 是
良定义的等价关系。所以：

- `Map<Decimal, V>` ✅、`Set<Decimal>` ✅
- 含 `Decimal` 的复合键（`Set<List<Decimal>>`、`Map<Option<Decimal>, V>`）✅
- 含 `Float` 的复合键**仍然**拒绝（`T0414`），不动

这条要在设计上写死活，因为它给后面立了一个判据：**能不能做键，看的是这个类型
的 `==` 是不是等价关系，不是看它「是不是数字」**。`BigInt` 同理（§3.6）。

---

## 3. 大整数 `BigInt`

### 3.1 类型名

**`BigInt`**。`Int` 是 64 位、会回绕（`ROADMAP.md` §9 第 6 条保持）；`BigInt` 是
另一类型，**不是** `Int` 的替代品，也不是它的「宽版」。名字分开，读签名的人一眼
看得出哪个会溢出。

### 3.2 表示：`uint32_t` 块 + 符号，**十进块还是二进块**

**用 2^32 进制（limb）**，不用 10^k 进制。

```c
// cpp/runtime/numeric.h —— 载荷（payload），前面是 1.4 的 8 字节对象头
struct ThesisBigInt {
  int64_t count;   // limb 个数，>= 0
  int64_t sign;    // +1 / 0 / -1。0 时 count == 0
  // uint32_t limbs[count] 跟在后面，**小端**：limbs[0] 是最低位
};
```

| 选择 | 选了什么 | 为什么 |
|---|---|---|
| 进制 | `2^32` | 加/减/乘/比的单位运算是**一条** 64 位指令（`uint64_t` 装两个 limb 的乘积正好）；`10^k` 进制会把乘法的进位变成除法，一次乘法多几十倍。**转十进制文本**那一步单独优化（§3.5），它是 O(n²) 的除 10^9，可以接受 |
| 符号 | `sign` 单独一个字段，limbs 是无符号量值 | 符号-量值比补码简单：乘、除、比较都不必考虑进位链跨符号。代价是多一个「负数取补」的临时步骤，只有加减要用 |
| 大小 | 可变长（`size` 回调） | 1.4 的 `ThesisHeapTypeInfo` 本来就有 `size(payload)` 这一支（`bytes.cpp`、`list_ops` 的可变 List 都用它） |
| 空值 | `count == 0` 就是 0，`sign == 0` | 零只有一种表示，`==` 直接比 `sign` + limb 序列 |

**为什么不用 C++ 的 `std::vector<uint32_t>` 装在里面**：那需要 `drop` 里析构，
而 `drop` 的契约（`memory.h` 注释）是「只做原生辅助存储的释放与析构」——可以，
但那样每次 `thesis_release` 都要跑一次 C++ 析构，还必须保证异常安全。直接把
limbs 放在 payload 后面，释放就是 `free` 一次（`memory.cpp` 的 `thesis_drain`
本来就是 `std::free(h)`）。**一个分配，一条释放路径**，不泄漏也就没有
「析构漏了」这种 bug 面。

### 3.3 引用计数：**照 1.4 的统一对象头**

`BigInt` 和 `Decimal` 的表示不一样，这一点很关键：

| 类型 | 运行期表示 | 要 RC 吗 | 理由 |
|---|---|---|---|
| `Decimal` | `{ i64, i64 }`，**16 字节的值**，直接进参数/返回值 | **不要** | 它是纯值，和 `Float` 同性质。放进 `List`/`Map` 值/枚举字段都不需要边 |
| `BigInt` | `ptr`，指向 8 字节头之后的可变长载荷 | **要** | 大小不定，只能上堆；上堆就必须走 1.4 的对象头（`thesis_retain` / `thesis_release`） |
| `FloatArray` | `ptr`，同上 | **要** | 同上 |

`BigInt` 的堆类型描述符：

```c
constexpr uint32_t THESIS_HEAP_BIGINT = 7;      // 加在 memory.h 的常量后面
constexpr uint32_t THESIS_HEAP_FLOATARRAY = 8;

extern const ThesisHeapTypeInfo thesis_bigint_heap_type;
// { fixed_size = 0, size = bigintSize, visit = nullptr, drop = nullptr }
// size(payload) = sizeof(ThesisBigInt) + count * 4
// visit = nullptr：limbs 里没有指针，没有要遍历的 RC 边
```

**`visit == nullptr` 这一条是必须的**：`memory.cpp` 的 `drain` 会
`if (info.visit) info.visit(payload, releaseChild, nullptr)` —— 给了 `visit` 却
不真的遍历，会让边被数两遍；给了错的 `visit` 会读到 limb 数据当指针。
`BigInt` 和 `FloatArray` 都**没有**子指针，所以两个描述符的 `visit` 都是 null。

**必须补的一处**：`memory.cpp` 的 `thesis_builtin_type_info` 现在是一个
`switch (id)`。新类型要在这里登记，否则 `thesis_alloc` 一进来
`type(heap_type)` 就 `fail("invalid heap type descriptor")`。这是 1.4 的
「内建堆类型表」的入口，加一行即可，不动既有分支。

### 3.4 运算

| 函数 | 签名 | 约定 |
|---|---|---|
| `bigint_from_int` | `(n: Int) -> BigInt` | 精确 |
| `bigint_from_text` | `(s: Text) -> Option<BigInt>` | 可选符号 + 十进制数字；空串、只有符号、非数字、内嵌 NUL 都是 `None`；`"-0"` 是 `0` |
| `text_from_bigint` | `(x: BigInt) -> Text` | 最短的十进制写法，负号在前；`0` 输出 `"0"` |
| `bigint_add` / `bigint_sub` / `bigint_mul` | `(a: BigInt, b: BigInt) -> BigInt` | 精确，**永不溢出** |
| `bigint_div` / `bigint_rem` | `(a: BigInt, b: BigInt) -> Result<BigInt, BigIntError>` | 向零截断（和 `Int` 一致）；除零返回 `Err(BigIntError.DivideByZero)` |
| `bigint_compare` | `(a: BigInt, b: BigInt) -> Int` | `-1` / `0` / `1` |
| `bigint_negate` | `(x: BigInt) -> BigInt` | |
| `bigint_to_int` | `(x: BigInt) -> Option<Int>` | 装不进 i64 时 `None` |

**四则用函数、不用运算符**：`+ - * /` 已经在 `Int`、`Float`、`Text`、`Decimal`
上各有含义。`BigInt` 也接运算符的话，读者要问「`a + b` 会不会分配、会不会
失败」。写成函数名字，`bigint_div` 返回 `Result`（除零是**值**）和
`decimal` 的 `/`（除零是**陷阱**）之间的差别也变成本来就该有的差别 ——
因为 `Decimal` 有上界、除零能证明是 bug，而 `BigInt` 的数据来自外面。

**没有上界**：内存耗尽才停（`thesis_alloc` 的 `THESIS_MEMORY_LIMIT` 和
`out of memory` 陷阱已经覆盖）。

### 3.5 转换与比较的实现要点

- **十进制文本 → limbs**：逐位 `value = value * 10 + digit`。朴素 O(n²)，
  10 万位以内没问题；用 10^9 一次吃九位可以把常数降一个量级（§3.5 的
  `text_from_bigint` 同理先除 10^9）。
- **limbs → 十进制文本**：反复除 `10^9`，每次吐 9 位，最后去前导零。
  这一条不用「乘 2 加」的位算法 —— 那个 O(n²) 而且每步要跑一遍二进制转十进制。
- **乘法**：教科书式 O(n·m)。**明确不做** Karatsuba / FFT：验收②要求的是
  「100 位数量级对照参考实现」，100 位 = 12 个 limb，朴素乘法是 144 次
  32×32→64 乘 —— 纳秒级。做快速乘法的复杂度会把这一包拖成两包。
- **除法**：Knuth Algorithm D（`bigint_div` 的规范实现），**不用**重复减法
  （那是 O(2^n)，`2^400 / 3` 就永远跑不完）。

### 3.6 `Map` 键 / `Set` 元素：**能**

`BigInt` 的表示**规范唯一**（零只有一种，去掉高位 0 limb），所以 `==` 是等价
关系，可以做键。判据和 §2.8 同一条。

**实现上的一个义务**：规范化（去高位零 limb）必须发生在**每一个**会造出
`BigInt` 的地方（`from_text`、加法、乘法、`negate`），否则 `0` 和
`0x00000000` 两个表示会让 `==` 说谎，集合里就会出现「明明相等却有两个」。

---

## 4. 定型数值数组 `FloatArray`

### 4.1 类型名

**`FloatArray`**，不是 `Array<Float>`、也不是泛型 `Array<T>`。

泛型数组需要单态化 + 独立的一套元素 ABI + 一套 `Array<T>` 的相等/打印/释放，
那是另一个工作包的量级（`ROADMAP.md` §10 第 12 条已经说过泛型只做到「够写集合和
派生」）。`FloatArray` 只说自己**是**什么：连续的 `double`。将来真有 `Array<T>`
的需求，`FloatArray` 可以成为一个特例，反过来的路不通。

### 4.2 表示

```c
struct ThesisFloatArray {
  int64_t count;
  int64_t capacity;
  // double items[capacity] 跟在后面，16 字节对齐之后
};
```

- **元素是裸 `double`，不是装箱的 `Float`**。这是它存在的**唯一**理由：一次
  `memcpy` 能搬完一段，`thesis_floatarray_sum` 就是一个普通的循环，没有一次
  引用计数。
- 载荷按 8 字节对齐已经足够装 `double`（`memory.h` 说「Current payload alignment
  is <= 8」）；`items` 在 `payload + 16`，偏移 16 天然是 8 的倍数。
- 堆类型 `THESIS_HEAP_FLOATARRAY`，`size(payload) = 16 + capacity * 8`，
  `visit = nullptr`。

### 4.3 操作：**值语义，照 1.8 的集合**

1.8 定的写法是「操作返回新值，修改写成赋值」。`FloatArray` 照抄：

| 操作 | 签名 | 说明 |
|---|---|---|
| 构造 | `floatarray_new(n: Int, value: Float) -> FloatArray` | `n < 0` 视为 `0`；全填 `value` |
| 构造 | `floatarray_from_list(xs: List<Float>) -> FloatArray` | 拷贝元素 |
| 转回 | `floatarray_to_list(xs: FloatArray) -> List<Float>` | |
| 长度 | `len(xs)` | **复用 `len`**，和 `List`/`Map`/`Set` 同一个名字 |
| 读 | `floatarray_get(xs, i) -> Option<Float>` | 越界 `None`（和 `list_get` 同一条：1.9 去掉了哨兵） |
| 写 | `floatarray_set(xs, i, v) -> FloatArray` | **返回新值**：`xs = floatarray_set(xs, i, v)`。越界时返回原值（不改、不陷阱）—— 「越界是 bug」应该由调用方在 `i < len(xs)` 上判，而不是让一个纯函数陷阱 |
| 切片 | `floatarray_slice(xs, begin, end) -> FloatArray` | 和 `list_slice` / `text_slice` 同一套夹取规则（负数 → 0，超长 → 长度，`end < begin` → 空） |
| 求和 | `floatarray_sum(xs) -> Float` | 从左到右顺序累加，**不做**两两归约/Kahan。理由：顺序累加的每一步都是确定的 binary64 运算，换算法就换了答案，而 example 要钉住的是**确定的**答案 |
| 均值 | `floatarray_mean(xs) -> Float` | 空数组返回 `0.0`（和 1.7 的 `mean` 一样） |

**原地性**：`xs = floatarray_set(xs, i, v)` 在 `xs` 是唯一持有者时应该原地改
（1.8 对 `List` 的「不慢」保证）。实现办法和 `list_set_take` 一样：运行期原语
`thesis_floatarray_set_take(array, index, value)` 先查 `thesis_is_unique`，唯一
就就地写并返回原指针，否则分配 + 拷贝。发射器只需要把它当成「拥有返回」处理。

### 4.4 `Map` 键 / `Set` 元素：**不能**

和 `List` 一样：`List` 现在**能**做键吗？查一下 1.8 的现行规则——`List<T>` 作为
`Map` 的键是允许的（键要求「递归地可比较」，`List` 的元素可比就行）。`FloatArray`
的**元素是 `Float`**，而 1.7 已经把 `Float` 挡在键外。所以含 `FloatArray` 的键
必须拒绝（`T0414`），判据是「它的元素是 `Float`（NaN 不等自己）」，不是
「它是数组」。

**这是本包里唯一一个「看起来应该能、实际不能」的类型**，必须在文档里写清楚
理由，否则读者会以为是漏了。

---

## 5. 矩阵运算

### 5.1 BLAS 需要的 C 接口形状（写进设计稿，实现等 4.1）

`cblas_dgemm`（CBLAS 的 C 接口，OpenBLAS / MKL / Intel oneAPI 都提供它）：

```c
// 来自 cblas.h（OpenBLAS / MKL 同一份 ABI）
void cblas_dgemm(CBLAS_LAYOUT layout,     // CblasRowMajor = 101
                 CBLAS_TRANSPOSE transA,   // CblasNoTrans = 111
                 CBLAS_TRANSPOSE transB,
                 int M, int N, int K,
                 double alpha,
                 const double *A, int lda,  // A 是 M×K
                 const double *B, int ldb,  // B 是 K×N
                 double beta,
                 double *C, int lda);       // C 是 M×N，C := alpha*A*B + beta*C
```

`thesis` 侧要写的那个 `extern fn`（4.1 的语法，见 `ROADMAP-DETAIL.md` §4.1）：

```thesis-sketch
extern fn cblas_dgemm(ffi: Foreign, layout: Int, transA: Int, transB: Int,
                      m: Int, n: Int, k: Int, alpha: Float,
                      a: Bytes, lda: Int, b: Bytes, ldb: Int,
                      beta: Float, c: Bytes, ldc: Int)

  library "openblas"
  symbol "cblas_dgemm"
```

**这个形状定下来的三件事，现在就要按它设计：**

1. `A`、`B`、`C` 按 `Bytes` 过边界（4.1 的规则：能跨过去的只有 `Int`、`Float`、
   `Bool`、`Bytes`、`Text`；指针只在调用期间有效）。所以 `FloatArray` **必须**
   有一个「把连续的 `double` 看成 `Bytes`」的视图 —— 见 §5.3 的
   `floatarray_bytes_view`。
2. 行主序（`layout = 101`）。`FloatArray` 存的就是行主序的连续 `double`，
   和 `CblasRowMajor` 完全对上，不需要转置。
3. `int` 参数在 thesis 侧是 `Int`（i64），**4.1 的 `Foreign` 边界要负责把它
   窄化成 C 的 `int`**。这一条是 4.1 的义务，不是 7.4 的；但 7.4 的 shapes 必须
   按 `Int` 写，因为 thesis 里没有 i32。

### 5.2 纯 thesis 参考实现（本包交付）

`examples/matrix.ths`：`FloatArray` 上的矩阵运算，**不接 BLAS**。

| 函数 | 内容 |
|---|---|
| `mat_zero(rows, cols)` | 全零矩阵 |
| `mat_identity(n)` | 单位阵 |
| `mat_diagonal(values)` | 对角阵 |
| `mat_scale(a, rows, cols, k)` | 数乘 |
| `mat_add` / `mat_sub` | 逐元素 |
| `mat_mul(a, arows, acols, b, bcols)` | 朴素三重循环 `C[i][j] = Σ_k A[i][k]·B[k][j]`，行主序 |

**为什么这个实现能当 BLAS 的对照**：BLAS 的 `dgemm` 就是这段数学。测试集比对的是
**数值**，不是性能。三重循环算出 `C`，`dgemm` 也算出 `C`，两个 `FloatArray` 逐元素
比，`==` 在 1.7 的规则下是**精确**比较（不提供约等于）。这恰好是能做到的最强断言
—— 但也正因为精确，**只能选那些每一步都没有舍入的输入**（§5.4）。

### 5.3 为 4.1 留的接缝（本包只做形状，不做实现）

`floatarray_bytes_view(xs: FloatArray) -> Bytes`：把数组的 `count * 8` 个字节
**借用**成一个 `Bytes`（不拷贝）。

- 现在就能实现（运行期一个 `thesis_bytes_from_raw` 的借用版本），现在就能测。
- 4.1 合并后，`cblas_dgemm(…, a: floatarray_bytes_view(A), …)` 直接就能调。
- **它必须是借用而不是拷贝**：BLAS 的 `A`/`B` 是输入、`C` 是输出，`C` 那一个
  必须是同一个缓冲区。借用视图的语义是「这个 `Bytes` 只在调用期间有效」，
  正好是 4.1 已经给外部函数定的规则。

### 5.4 对照 BLAS 的测试集：**公开的、能精确复现的**

BLAS 发行版自带的测试集（`dblat1` / `dblat3`，Netlib 的 `BLAT3` 系列）用的输入
是 `1.0, 2.0, …, 7.0` 这类小整数和 `1/4`、`1/3` 这类精确二进制的数 —— 因为它们
的目的是验证**算法**，不是验证精度。本包照这个思路取：

| 用例 | 来源 | 为什么能精确比 |
|---|---|---|
| 单位阵 × 任意阵 | Netlib `dblat3` 的 `IMAT` 思路 | 乘 0/1，无舍入 |
| 对角阵 × 对角阵 | 同上 | 逐元素乘，无舍入 |
| `[1..4]` 填满的 2×2 × 2×2 | `dblat3` 的 `SNA`/`SVA` 值族（小整数） | 小整数乘加，binary64 精确 |
| `1/2`、`1/4` 系数的 3×3 | 同上 | 2 的幂除数，精确 |
| 非交换性 `AB ≠ BA` | — | 只是比较，不涉舍入 |

**明确不做**：任意实数（`0.1` 之类）的矩阵乘 —— 那要容差，而语言没有容差。
这一句要写进文档，否则「没测」会被读成「漏了」。

### 5.5 接入计划（4.1 合并后怎么接）

按顺序，每一步都能单独验收：

1. **4.1 落地 `extern fn` + `Foreign` 能力**。先写一个最小的 `dgemm` 形状，
   对着 `examples/matrix.ths` 的已有矩阵跑 `mat_mul`，离线比对（BLAS 是可选依赖，
   本机和 CI 上默认没有，所以第 2 步之前不能进主 example）。
2. **`FloatArray` → `Bytes` 的借用视图**（§5.3）在 4.1 的规则下复核：外部函数
   拿到的指针只在调用期间有效，`thesis_floatarray_bytes_view` 的借用语义要
   和它对上。
3. **一个能跑的 BLAS 后端**：`examples/matrix_blas.ths`，用环境变量
   `THESIS_BLAS=openblas` 分成两条路 —— 有库走 `cblas_dgemm`，没有库走
   `examples/matrix.ths` 的参考实现。**两条路必须给出同一个答案**（§5.4 的
   精确用例），这就是「经 BLAS」的验收。
4. **同一套测试集跑两遍**：一遍参考实现，一遍 BLAS；逐元素精确相等。
5. **性能预算**进 2.9 那一套：1024×1024 `dgemm` 参考实现 vs BLAS，记下比值
   （只记录，不做门槛）。

**第 3 步之前，这一条的验收状态是「部分」**，本包的验收记录（`PHASE-7.4.md`）
必须这样写。

---

## 6. 已知不做

| 不做 | 为什么 |
|---|---|
| 任意精度有理数（`Ratio`） | 它要把「约分」写进每一个运算，而约分需要 gcd —— 那是另一套数论实现。金融场景用 `Decimal` 的 4 位小数已经够 |
| `Decimal` 的其它 scale（`Decimal<2>`、`Decimal<6>`） | 泛型常量参数（`Fixed<2>`）是 4.3 解冻 trait 之后的事。现在做会让 §2.2 的三条保证全部变成「依 scale 而定」 |
| 复数（`Complex`） | 没有战场需求；`ROADMAP.md` §2 的原则是「为战场设计」 |
| GPU / 张量 | 需要 8.1 之外的一整套运行时 |
| 稀疏矩阵 | `FloatArray` 是稠密行主序；稀疏需要一套索引结构 + 一个 SpMV 内核 |
| `Float` ↔ `Decimal` 隐式/自动转换 | §2.5 |
| `FloatArray` 做 `Map` 键 | §4.4 |
| `BigInt` 的快速乘法 / 素数 / 模幂 | §3.5；需要时再开一包 |
| 泛型 `Array<T>` | §4.1 |
| `Decimal` 的 `%` | §2.7 |

---

## 7. 为什么 BLAS 这一半现在做不完（如实记录）

| 事实 | 后果 |
|---|---|
| 4.1（`extern fn` / `Foreign`）在另一个分支上并行做，**未合并** | `extern fn cblas_dgemm` 这句源码现在**过不了 check**（`extern` 还是保留词，`err-foreign-*.ths` 夹具钉着这一点） |
| 本机没有任何 BLAS（无 OpenBLAS / MKL / 系统 BLAS） | 即使语法有了，也**没有东西可链**。测试里不能假定它存在 |
| 7.4 的依赖列写的是「1.7、4.1」 | 一半的依赖没到位 |

所以本包的交付是：**`FloatArray` + `floatarray_bytes_view` 的借用视图（BLAS 唯一
需要的东西）+ BLAS 测试集的纯 thesis 实现 + §5.5 的五步接入计划**。矩阵那一半
的验收状态写**「部分：参考实现通过，BLAS 未接」**，不写成通过。

---

## 8. 过 ROADMAP §4 两问

`ROADMAP.md` §4「每一步都要问的问题」是两句：

1. **它让六条原则里的哪一条变弱了？**
2. **它有没有让「意图和例子进语法」这个卖点更强？**

第一问的答案要写进提交说明。三条一起过。

### 8.1 第一问：让哪条原则变弱了

先对齐六条原则（`LANGUAGE.md` §10 / `ROADMAP.md` §1.1）的落点：03 是「意图写在
签名里」、04 是「错误是值」、05 是「内存自己管」、07 是「一种写法」、
08 是「例子是规格」、09 是「编译器不猜」。

| 类型 | 变弱的是哪一条 | 加重多少 | 怎么补 |
|---|---|---|---|
| `Decimal` | **07 一种写法**：同一个数有了两条路（`decimal_from_text("1.25")` 和 4 位小数的整数字面量） | 很小。`Decimal` **没有**字面量（§2.4），所以「怎么写一个 `Decimal`」只有一个答案 | 文档里只示范 `decimal_from_text` |
| `Decimal` | **09 编译器不猜**：`decimal_from_text` 返回 `Option`，小数位超 4 位返回 `None` 而不是截断 | 没变弱。截断才是猜，返回 `None` 是不猜 | — |
| `BigInt` | **04 错误是值**：`bigint_div` 返回 `Result` | 没变弱，反而更强（`Int / Int` 除零是陷阱，`BigInt` 的是值） | — |
| `BigInt` | **05 内存自己管**：每次运算分配 | **有一点**。`BigInt` 的算子是函数不是运算符（§3.4），所以「这一步会分配」看得见；但没有一个「在栈上的大整数」可选 | 文档写明「`BigInt` 只用于真的超过 i64 的数，热循环用 `Int`」 |
| `FloatArray` | **07 一种写法**：「一串浮点」有了两条路（`List<Float>` 和 `FloatArray`） | **是最明显的一处**。两条路都能装浮点，读者要自己选 | 判据一句话：**要遍历/求和的密集数据用 `FloatArray`，要装进别的类型或需要长度可变用 `List<Float>`**。写进文档 |
| `FloatArray` | **05 内存自己管**：有 `capacity`，意味着增长 | 没变弱。`FloatArray` **没有** append（§4.3），capacity 只是 `floatarray_set_take` 就地改的余地 | — |
| 三个 | **03 意图写在签名里** | 没变弱：`text_from_decimal` / `decimal_round` / `floatarray_slice` 的签名把约定写全了 | — |
| 三个 | **08 例子是规格** | **变强了**：四个 `Decimal` 转换、`BigInt` 的四则、`FloatArray` 的八个操作，每一条都能写 example | 见 §8.2 |

三个类型都没有削弱「错误是值」「编译器不猜」「一种写法」的核心 —— 唯一真正
让步的是 `FloatArray` 与 `List<Float>` 的并存，而这一处用一句话的判据就能收敛。

### 8.2 第二问：有没有让「意图和例子进语法」更强

**更强，而且是本包最硬的收获。** 依据是三条：

1. **`Decimal` 的 example 可以逐位写死。** `text_from_decimal` 的输出格式是固定的
   4 位小数（§2.6），所以 `example fee(...) => decimal_from_text("1.2500")` 这句
   话在编译期就能求值，在运行期逐字比对。这正是「例子是规格」要的东西：一个
   **没有容差**的期望值。`Float` 做不到这件事（`0.1+0.2 != 0.3`，1.7 里那条
   `decimal_precision() => false` 其实是承认做不到）。
2. **`BigInt` 让「对照参考实现」可以写成 example。** `text_from_bigint(2^n)` 的
   期望值是一个十进制字符串，**100 位也不长**。1.7 的 `Float` 连 17 位有效数字
   的期望值都不好写。
3. **`FloatArray` 让矩阵可以当 example 的输入。** `floatarray_from_list([1.0, 2.0, …])`
   是可数的期望值，`mat_mul(...)` 的结果可以整块写进 example。没有它，「矩阵运算
   对照 BLAS 测试集」这件事没有任何地方可以钉。

### 8.3 顺带的：每一问的答案也写进提交说明

提交说明里给出上面这张表的摘要（哪条原则、加重多少、怎么补），`ROADMAP.md` §4
要求第一问写进提交说明。

---

## 9. 实现顺序（每一步都要能构建通过）

1. `Ty::Kind` 末尾追加 `Decimal` / `BigInt` / `FloatArray`；`ty.cpp` 的名字与
   `displayName`/`llvmName`；`types_resolve.cpp` 的类型名解析。
2. 运行期 `cpp/runtime/numeric.h` / `numeric.cpp`（`Decimal` 不需要堆，只有
   `BigInt` / `FloatArray` 有 `ThesisHeapTypeInfo`）+ `numeric_parse.h`（前端和
   运行期共用的解析器）。`memory.h` 加两个常量，`memory.cpp` 的
   `thesis_builtin_type_info` 加两行。
3. 类型层：`types_compat.cpp` 的 `binaryResult`（`Decimal` 的四则与比较）、
   `types_call.cpp` 的内建签名表、`types_infer.cpp` 的 unary `-`、
   `types_equality.cpp` 的 `incomparable`（`FloatArray` 挡在键外；`Decimal` /
   `BigInt` 放行）、`imports.cpp` 的内建名单。
4. 发射器：`emit_types.cpp`（`llvmType` + `coerceSlot`/`slotValue`）、
   `emit_equality.cpp`、`emit_format.cpp`、`emit_ownership.cpp`（`needsRc`
   只有 `BigInt`/`FloatArray` 是 true）、`emit_heap.cpp`（`valueVisitFor` 的
   `edge`）、`emit_expr.cpp`（`Decimal` 的运算符 + unary `-`）、`emit_calls.cpp`
   （三个内建的发射）、`emit_runtime.cpp`（声明）、`emit_test.cpp`
   （`emitTestScalar` / `emitListTestValue`）、`emit.cpp`（顶层 const 的注解检查）。
5. `types_example_constants.cpp`：`Value` 加一种「十进制」的表示，四条转换 +
   四则 + 比较 + `text_from_decimal` 走同一份运行期实现。
6. `examples/numeric.ths` + `cpp/fixtures/phase7/` 的反例夹具 + `cpp/docs/numeric.md`
   + `LANGUAGE.md` 小节 + `specs/verifications/PHASE-7.4.md`。
7. `examples/matrix.ths`（纯 thesis 参考实现 + BLAS 测试集数值）。
8. `cpp/CMakeLists.txt` 末尾追加 `numeric_tests` 目标（原生单元测试：十进制、
   大整数、数组的边界 + 500 个随机数与参考实现对照）。

---

## 10. 这份设计稿里新做的决定

| # | 决定 | 依据 |
|---|---|---|
| 1 | `Decimal` 的 scale **固定 4 位**，表示是 `__int128` 缩放整数 | §2.2：表示唯一 → `==` 就是比整数 → 能做 `Map` 键 |
| 2 | `Decimal` 的除法**向零截断**，舍入是显式函数 | §2.3：和 `Int` 一致，误差界单边 |
| 3 | `Decimal` **不做** `Float` 双向转换 | §2.5：从 `Float` 到 `Decimal` 一定是猜 |
| 4 | `Decimal` **不加字面量语法**，用 `decimal_from_text` | §2.4：1.7 的字面量规则被钉住；`const` 已能表达常量 |
| 5 | **能不能做 `Map` 键**的判据是「`==` 是不是等价关系」，不是「是不是数字」 | §2.8 |
| 6 | `BigInt` 用 `2^32` limb + 符号-量值；limbs 放在 payload 里，不用 `vector` | §3.2：一条释放路径 |
| 7 | `BigInt` 的四则**用函数**、除零返回 `Result` | §3.4：分配和失败要看得见 |
| 8 | `FloatArray` 是**具名类型**，不做泛型 `Array<T>` | §4.1 |
| 9 | `floatarray_set` 越界**返回原值**，不陷阱 | §4.3：越界该由调用方判 |
| 10 | 矩阵对照 BLAS 只取**能精确复现**的输入（小整数、2 的幂） | §5.4：语言没有容差 |
| 11 | BLAS 的唯一接缝是 `floatarray_bytes_view` 的**借用** `Bytes` | §5.3：BLAS 的 `C` 必须原地写 |
| 12 | 矩阵这一条本包的验收状态是**部分** | §7：4.1 未合并、本机无 BLAS |
