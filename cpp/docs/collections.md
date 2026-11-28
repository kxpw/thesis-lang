# 集合 API

状态：1.8 集合值语义已完成（2026-11-12），见[验收记录](../../specs/verifications/PHASE-1.8.md)。

## 类型和语义

只保留三种集合：

- `List<T>`：同构、连续存储。`list_append(xs, v)` 和 `list_set(xs, i, v)` 返回新列表，不修改旧值。
- `Map<K, V>`：按键内容查找的字典，插入顺序遍历；同键写入覆盖旧值并保持位置。
- `Set<T>`：唯一值集合，插入顺序遍历；重复加入不会产生新元素。

`Stack`、`Queue`、`Deque`、`LinkedList`、`Tree`、`Graph` 已在 1.8 删除，类型名与内建名都会报错。

集合是**值**：每次「修改」都返回新的集合，修改写成赋值。

```thesis
fn tally() -> Int
  intent "集合是值：操作返回新值，修改写成赋值。"
  example tally() => 2
  let m: Map<Text, Int> = map_new()
  m = map_put(m, "a", 1)
  m = map_put(m, "b", 2)
  otherwise → len(m)
```

### 只有声明它的 `let` 能改

赋值本来就只能改 `let` 建立的名字：形参、闭包捕获、`const` 绑定的集合只读，赋值分别报 `T0427`、`T0429`。闭包捕获的是那一刻的值，之后的赋值只改名字，闭包看到的内容不变。

### 修改只能在值位置

`map_put`、`map_remove`、`set_add`、`set_remove`、`list_append`、`list_set` 只允许出现在**赋值右侧、绑定初值或分支体**里；出现在条件、实参、意图值等位置报 `T0459`，提示写成 `x = map_put(x, …)`。这样 `when` 的条件里没有隐藏状态，表的每一行都能单独读。

### 写时复制

`x = 操作(x, …)` 消费 `x` 的那一个所有权：

- `x` 是唯一持有者时**原地修改**，不拷贝；
- `x` 与别的名字共享时**分离一次**，之后继续原地修改。

因此循环里追加一百万次是线性时间。`List` 追加在唯一持有时按倍增扩容，摊销 O(1)。元素无需引用计数且缓冲区独占、有余量时，编译器生成的代码直接写入元素和长度；扩容、共享分离以及带引用的元素仍走运行时。运行时的语义拷贝计数只统计真正的共享分离（`thesis_collection_copy_count()`），扩容与永久空列表的首次分配不计入。

### `Map` / `Set` 的开销

`map_put`、`map_get`、`map_has`、`map_remove`、`set_add`、`set_has`、`set_remove` 都是摊销 O(1)，与表里有多少键无关；`==` 是 O(n)。实现是「按插入顺序排的条目数组 + 哈希索引」：

- 键和值内联存在条目里，更新不为它们单独分配；前 4 个条目和表本身在同一块内存里。
- 遍历顺序就是条目顺序。覆盖已有键不动它的位置；删除留下一个空位，由写入方按需整理（读永远不改表）。新键直接复用查找未命中时探到的索引空槽，除非本次写入会重建索引。
- 哈希由编译器按键类型生成，和 `==` 逐项对应：相等的键一定同值。`Float` 没有哈希，所以它不能作键（NaN 不等于自己）。哈希值不是语言里的值，程序观察不到，也不影响遍历顺序。
- 哈希函数没有随机种子。能控制键的输入方可以构造冲突，把一张表拖回逐个比较；面向不可信输入的服务如果在意这一点，需要先在这里加种子。

仍然会整表拷贝的写法：把集合传给自己写的函数再赋回来（`m = add_one(m, k)`）在循环里每次都是共享状态下的更新，每次拷贝一份。循环里直接写 `m = map_put(m, k, v)`。

## 构造

- `[]`：空列表，元素类型来自上下文。
- `map_new()` / `set_new()`：无参空集合，类型来自注解或上下文；推不出来报 `T0403`。例如 `let m: Map<Text, Int> = map_new()`。
- `map_new(k, v)` / `set_new(v)`：带一个样本的兼容构造，仍可用来定型。

## 读与「修改」

| 类型 | 读 | 返回新值 |
|---|---|---|
| `List<T>` | `len(xs)`、`list_get(xs, i) -> Option<T>` | `list_append(xs, v)`、`list_set(xs, i, v)` |
| `Map<K, V>` | `len(m)`、`map_get(m, k) -> Option<V>`、`map_has(m, k)` | `map_put(m, k, v)`、`map_remove(m, k)` |
| `Set<T>` | `len(s)`、`set_has(s, v)` | `set_add(s, v)`、`set_remove(s, v)` |

读取一律返回 `Option`：越界、键不存在都是 `None`，不是陷阱，也没有 fallback 参数（1.9）。用 `match` 拆开：

```thesis
fn first_or_zero(xs: List<Int>) -> Int
  intent "列表的第一个数；空列表是 0。"
  example first_or_zero([7, 8]) => 7
  example first_or_zero([]) => 0
  otherwise → match list_get(xs, 0)
    Option.Some(value) → value
    Option.None → 0
```

## 遍历

```thesis
fn total(m: Map<Text, Int>) -> Int
  intent "Map 用两个名字绑定键和值，按插入顺序遍历。"
  example total(map_new("a", 1)) => 1
  let sum = 0
  for key, value in m
    sum = sum + value
  otherwise → sum
```

- `Map` 用 `for k, v in m` 绑定键和值；`Set`、`List` 用单变量 `for x in s` / `for x in xs`。
- 遍历按**插入顺序**。替换已有键保持位置；删除后重新插入排到末尾。
- 循环持有进入时的那份值：循环体里对同名变量赋值不影响本次遍历，也不会延长遍历次数。

## 类型参数与键

- `Map` 的键与 `Set` 的元素必须能结构比较；`Float` 及含 `Float` 的复合值不能作键或元素（1.7 的规则）。
- `Map` 的值、`List` 的元素可以是任何类型，包括闭包；含不可比成分的值仍可用于查找与遍历，但不能用于 `==`/`!=`（1.2 的规则）。
- 集合相等按内容比较，与插入顺序无关。
- 阶段 1.6 的递归枚举继续可用于集合元素与 `Map` 值，见[递归类型规则](recursive-types.md)。

## 内存生命周期

集合是普通的计数对象，与 Text 等共用 1.4 的规范对象头：`i32 refs | u32 heap_type`，0 为永久；计数通过同一组 retain/release 入口，归零后按只读 heap 表访问子对象，由迭代队列释放。**运行时的全局 `registry` 已删除**，集合不再登记进任何全局表。

形参借用，返回值拥有；`let`/`const`、字段、元素、闭包捕获拥有。写时复制复用 1.4 的 `thesis_is_unique` 判断唯一性，唯一性判断只在这一处。默认短命进程可以直接运行，`thesis test --leak-check` 逐例核对对象数与请求字节数回到基线。

值语义消除了「共享可变 Map 存入捕获自己的闭包」形成的语言层 RC 环；原生 held-object 泄漏仍有独立的负例覆盖。JIT 仍限一个闭合执行域。

[ABI/所有权契约](../../specs/runtime-abi-1.4.md)；[集合值语义验收](../../specs/verifications/PHASE-1.8.md)。
