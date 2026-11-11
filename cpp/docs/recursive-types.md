# 递归类型（工作包 1.6）

状态：已于2026-11-12完成实现和验收，见[工作包证据](../../specs/verifications/PHASE-1.6.md)。

枚举字段可以直接或间接包含所在枚举。语法不引入指针、Box 或手工 retain/release：程序仍按普通枚举构造、传参、匹配。

```thesis
enum Expr
  Num(value: Int)
  Add(left: Expr, right: Expr)
  Neg(inner: Expr)

fn eval(expression: Expr) -> Int
  intent "求值一棵有限表达式树。"
  example eval(Expr.Add(Expr.Num(1), Expr.Neg(Expr.Num(2)))) => -1
  otherwise → match expression
    Expr.Num(value) → value
    Expr.Add(left, right) → eval(left) + eval(right)
    Expr.Neg(inner) → 0 - eval(inner)
```

## 有限构造基底

类型必须能在有限次构造后得到一个值。编译器以最小不动点判断：某个变体的全部字段可构造，则该枚举可构造。没有有限基底的类型报 `T0457 TypeHasNoBase`，包括只含 `Again(next: Self)` 的类型和没有任何终止选择的互递归类型。

`Option` 的 None、List/Map/Set 的空值可以终止递归。因此 `enum Link; Link(next: Option<Link>)` 可以用 `Link.Link(None)` 构造；`Node(children: List<Node>)` 可以从空 children 开始。这是有限构造语义，不能仅按“某个变体的类型名没有出现自己”判定。互递归成员也可借另一成员的基础变体终止。泛型按具体实例分析，持续增长出新实例的无限类型仍受原资源限制。

## 表示与所有权

编译器分析具体枚举的拥有字段依赖，识别递归分量。需要间接表示的 inline 字段自动装盒，整个字段的语义类型保持不变；List/Map/Set 等已有 canonical 指针不再额外套盒。Fn 的参数和返回签名不是其实际捕获环境，不当成内嵌拥有字段。

盒是阶段1.4统一对象头下的计数对象，负载为该字段的完整值。构造取得自己的字段引用，匹配与记录投影在父值释放前复制需要的子值。父值只访问盒这一条拥有边，盒归零后由运行时队列继续释放其负载；十万节点链的销毁不沿语言类型递归调用 C++ 析构。

结构相等按活动变体和字段内容，显示包含完整具名变体；盒地址不参与相等。顶层有限常量的递归字段可以使用只读永久盒。普通递归函数的求值深度仍使用调用栈；本包明确保证的是深链释放不递归爆栈，不承诺任意深的用户递归求值或显示具有常量栈空间。

## 类型递归与运行期环

有限递归类型不等于运行期引用环。当前共享可变 Map 可通过后续写入形成真实环，计数回收不包含环检测；阶段1.8的值语义负责排除该类问题。本包的正例构造有限树和链，不通过强制清空对象来伪造 leak-check 基线。

示例见 [recursive.ths](../../examples/recursive.ths)，十万节点释放见 `cpp/fixtures/phase1/ok-recursive-deep.ths`。
