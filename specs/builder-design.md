# 容器 builder：设计稿（ROADMAP 2.6 的结论）

状态：**设计稿（2026-11-15）**。它定的是「在递归/嵌套里累积一个容器」怎么写，
不引入新的值语义、不改形参规则、不改引用计数模型。

## 0. 要解决的问题

2.6 写 JSON 时撞到的事实：**在递归里累积一个容器是 O(n²)**。

```thesis-sketch
fn array_separator(src: Bytes, at: Int, depth: Int, value: Json, acc: List<Json>) -> Result<Step, JsonError>
  let kept: List<Json> = list_append(acc, value)   # acc 是形参 → 共享 → 每次写时复制
  ...
```

`acc` 是形参，调用者还持有一份，所以 `thesis_list_append_take` 每次走写时复制那一支。
6 万个元素的数组就是 O(n²) 次元素拷贝：实测 5.28 MB 的 JSON 解析 16.9 秒，
Python 的 `json` 是 0.119 秒（标准④要求 3 倍以内）。

2.4 给 `Text` 解决了同一类问题（`s = s + x` 把**本地绑定**的所有权移交给追加调用），
但那条路对形参不成立，对 `List` 也不成立。

## 1. 形状

```thesis-sketch
fn parse_array_items(src: Bytes, at: Int) -> Result<Step, JsonError>
  let items = list_builder()          # 元素类型由上下文或注解给出
  let i = at
  let done = false
  while !done
    ...
    builder_add(items, value)         # 只作为语句；原地追加，摊销 O(1)
  otherwise → Result.Ok(Step.At(Json.Array(builder_take(items)), i))
```

| 操作 | 含义 |
|---|---|
| `list_builder()` / `set_builder()` / `map_builder()` | 造一个空 builder；元素类型来自注解或上下文 |
| `builder_add(b, v)` | 原地追加。**只能单独写成语句**（和 1.8 的集合更新同一条规则） |
| `builder_take(b)` | 交出内容，得到一个普通的值语义集合；builder 从此作废 |

## 2. 规则

**规则一：builder 是二等值。** 它只能**往下传**：可以当实参、可以在本地 `let` 里活着。
不能作返回值、不能进 `List`/`Map`/`Set`/枚举字段、不能被闭包捕获。这条和
[concurrency-memory-design.md](concurrency-memory-design.md) §9 对「资源」的规定是同一句话，
诊断也复用同一个形状（`T0461` 那套逃逸挂点）。

**规则二：一个 builder 只有一个主人。** `let b = list_builder()` 之后，
`b` 不能赋给别的名字、不能作为 `builder_add` 的第一个实参以外的位置出现。
所以「谁在写它」永远从代码里看得出来，不需要线性类型系统。

**规则三：`builder_take` 是唯一的出口。** 它之后 builder 作废（再传它就是编译错误），
返回值是普通集合，值语义和写时复制照旧。

**规则四：不动形参规则。** 形参仍然只读（1.8 / `T0427` 不变）；builder 不改变
「函数是纯的」这句话，因为它进不了返回值，也逃不出函数。

**规则五：只做这三种。** `List` / `Map` / `Set` 各一个 builder，不做通用的、
不做带比较器的、不做 `Text` 的（`Text` 已经有 2.4 的追加）。

## 3. 为什么不是另外两条路

| 候选 | 否定理由 |
|---|---|
| 允许把形参所有权移走 | 推翻 1.8 已写进规格的「形参只读」；调用者读不到自己传进去的集合了，阅读时无法只看法条判断状态。收益配不上这个代价 |
| 改写成显式栈（用 `while` + 一个 `List` 当栈） | 那个 `List` 本身还是需要原地追加，回到同一个问题；而且把递归下降改成手写栈以后，「一种写法」没了 |

## 4. 已知不做

- **不做通用 builder 协议**：`List`/`Map`/`Set` 三种，内建名字，不开接口。
- **不做「builder 也是集合」**：`builder` 上没有 `len`、不能遍历、不能读。要读就先
  `builder_take` 拿到普通集合。这样「读到的集合是值」这条不变量不会被破坏。
- **不做跨函数的 builder**：它在函数的寿命里存在，和资源同一档。
- **不再放宽**：任何「能不能把 builder 传出去」的例外都不开。

## 5. 测试标准

1. `list_builder` 追加 10 万元素：新增分配次数是**常数级**（和 2.4 钉 `Text` 的办法
   一样，用 `thesis_total_allocations` 比较，不用计时器）。
2. 反例夹具：把 builder 作为返回值、放进 `List`、作为枚举字段、被闭包捕获、
   赋给第二个名字 —— 各报一条诊断，带改法。
3. `builder_take` 之后再用那个 builder 是编译错误。
4. 2.6 的 JSON 解析器改用 builder 之后，5.28 MB 的输入进入 Python 的 3 倍以内；
   全部 example 结果不变（585 例）。
5. `builder_add` 出现在表达式位置（实参、条件、分支值）报 `T0459`（和集合更新同一条）。
