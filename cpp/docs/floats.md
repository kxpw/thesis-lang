# Float（工作包 1.7）

状态：已于2026-11-12完成实现和验收，见[工作包证据](../../specs/verifications/PHASE-1.7.md)。

`Float` 是64位IEEE 754二进制浮点数。字面量的小数点两边必须有数字，例如 `1.5`、`0.25`、`2.0`，可以带指数 `1.5e9`。`1.` 和 `.5` 不是字面量，`0..n` 仍是整数范围。超出可解析有限范围的字面量报 T0458；能表示的子正规数可用，解析器对报告范围错误的上溢和下溢统一拒绝，不通过猜指数符号将值改成0。

```thesis
fn mean(total: Float, count: Int) -> Float
  intent "总和除以个数，零个元素时返回0.0。"
  example mean(3.0, 2) => 1.5
  example mean(1.0, 0) => 0.0
  when count == 0 → 0.0
  otherwise → total / float_from_int(count)
```

## 运算与精确比较

`+ - * /` 与关系比较要求两边均为Float；与Int混用报T0411，没有隐式转换。Float不提供 `%`。除零按IEEE语义得到正负无穷或NaN，不触发整数除零陷阱。实现不启用fast-math。

相等和example均为精确数值比较：`0.1 + 0.2 == 0.3` 是false；正零等于负零；NaN不等于自己，NaN参与有序关系比较得到false。需要容差时显式计算容差判定，语言不引入另一种约等于运算符。

Float可作为List元素、Option/Result或枚举字段、Map的值，包括递归枚举中的字段。Float不能作为Map键或Set元素；包含Float的复合键同样拒绝，因为NaN不满足集合需要的等价关系。

## 显式转换

| 函数 | 结果与约定 |
|---|---|
| `float_from_int(n: Int) -> Float` | 按binary64舍入，超出精确整数范围可能损失整数低位 |
| `int_from_float(x: Float) -> Option<Int>` | 截向零；仅有限且位于[-2^63, 2^63)时Some，其余None；不会先执行未定义的越界浮点转整型 |
| `text_from_float(x: Float) -> Text` | 与locale无关的最短可往返文本；保留负零符号，特殊值为`inf`、`-inf`、`nan` |
| `text_to_float(s: Text) -> Option<Float>` | 消费完整字节串，不trim；支持可选正负号、十进制/指数以及inf/nan文本；无效或范围错误为None |

运行时文本解析与编译期纯常量转换复用同一解析器，不把内嵌NUL当作字符串结束来忽略剩余字节。显示文本对有限值（含负零和子正规数）可恢复同一位模式；NaN payload不是文本序列化协议，不承诺保留任意NaN载荷位。

源代码格式化在整值或指数形式中保留小数点，例如`2.0`，避免把Float重新解析成Int；运行时文本转换则按最短形式，`2.0`可输出`"2"`。example比较状态从带类型运算得到，不按显示文本判定。

四个转换可用于符合example常量规则的有限闭合表达式；Int与Float的类型要求在编译期和运行时一致。示例见 [floats.ths](../../examples/floats.ths)。
