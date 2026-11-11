# 集合 API

## 类型和语义

- `List<T>`：保留原有同构、连续存储表示；`list_append` 返回新列表，不修改旧值。
- `Map<K,V>`：按键内容查询的字典，同键写入覆盖旧值；标量键使用有序存储，复合键不要求用户提供排序。
- `Set<T>`：唯一值集合。
- `Stack<T>`：后进先出；`Queue<T>`：先进先出。
- `Deque<T>`：双端队列；`LinkedList<T>`：双向链表。
- `Tree<T>`：标准库平衡搜索树，有序、去重；不是任意父子结构的通用树。
- `Graph<T>`：有向、无权、无重复边的图，允许自环。

`Map`、`Set` 支持复合值，例如 `Map<Text, List<Int>>`、`Set<List<Option<Text>>>` 和枚举。Map 的键与 Set 的元素必须能结构比较；Map 的值可以是闭包，但含闭包的整个 Map 不能用于 `==` 或 `!=`。其他集合类型参数仍只接受现有标量类型。阶段 1.6 之前，结构比较和新复合集合存储拒绝递归枚举（`T0453`），避免尚未完成的装箱与回收路径。文本键按内容比较，不按地址比较。除 List 外，当前集合仍是可变的引用语义：赋值、传参共享同一个对象；值语义与写时复制归工作包 1.8。

## 内存生命周期（已知边界）

运行时对集合句柄做引用计数：`thesis_collection_new` 造出计数为 1 的句柄，`thesis_collection_retain` / `thesis_collection_release` 加减这个计数，归零时先从 `registry` 摘掉再销毁。发射器在句柄进入 `let` 槽时接管 `_new` 给出的那一份计数，在 `let` 重赋值（retain 新值、release 旧值）和槽所在作用域退出时各减一；`registry` 因此是**临时表**而不是永久登记册。List 的缓冲区同样带 `refs|count|elemKind` 头（`thesis_list_new` / `thesis_list_retain` / `thesis_list_release`），`Text` 元素在最后一份释放时递归释放。**中途没有垃圾回收，也没有手动的销毁 API**——回收是编译器插入的，不是你能写出来的动作。

仍未覆盖的泄漏（引用计数还没扫到的路径，照旧只涨不还）：

- 临时（非 `let`）的 `Text`、装在返回的 `Result`/`Option`/枚举里的 `Text`；
- 闭包环境本身（捕获清单那块 env 只分配不释放；闭包体只能是表达式、没有 `let`）和迭代器状态；

`graph_connect(g, 1, 1)` 的图自环只保存一个顶点值，不构成集合句柄之间的计数环。复合 Map/Set 的盒在插入时持有自己的字段引用，在替换、删除与容器销毁时按类型释放；已有聚合临时值、闭包环境等完整回收仍属于工作包 1.4。

判据与落地顺序见 [memory-design.md](../../memory-design.md) §0.5 与 §3.6；对 `thesis test` / `thesis run` 这类短命进程，剩下的量仍有界。

长循环和长命进程必须特别关注尚未覆盖的释放路径。复合集合采用按类型持有和释放；递归存储当前受限，1.8 的值语义将进一步排除共享可变引用形成的环。

如果你在写循环内反复构造集合的程序，并在意 RSS 上涨：优先怀疑上面那几条已知泄漏，也请顺手在 issue 里记一笔。

## 构造

`map_new(key, value)` 创建包含一项的字典；其他类型通过 `set_new(value)`、`stack_new(value)`、`queue_new(value)`、`deque_new(value)`、`linked_list_new(value)`、`tree_new(value)`、`graph_new(value)` 创建含一个元素或顶点的集合。

空集合通过同前缀的 `_empty` 构造。参数是**类型样本**，会求值但不会插入，例如 `map_empty("", 0)` 得到空 `Map<Text, Int>`，`stack_empty(false)` 得到空 `Stack<Bool>`。这避免为构造器增加新的泛型调用语法。

## 操作

所有集合以及 List 使用 `len(collection)` 查询大小。`list_append` 返回新列表；其余修改操作返回 `Unit`。

| 类型 | 操作 |
| --- | --- |
| List | `len(xs)`，`list_get(xs, index, fallback)`，`list_append(xs, value)` |
| Map | `map_put(m, key, value)`，`map_get(m, key, fallback)`，`map_contains(m, key)`，`map_remove(m, key)` |
| Set | `set_add(s, value)`，`set_contains(s, value)`，`set_remove(s, value)` |
| Stack | `stack_push(s, value)`，`stack_pop(s, fallback)`，`stack_get(s, index, fallback)`，`stack_contains(s, value)` |
| Queue | `queue_enqueue(q, value)`，`queue_dequeue(q, fallback)`，`queue_get(q, index, fallback)`，`queue_contains(q, value)` |
| Deque | `deque_push_front(d, value)`，`deque_push_back(d, value)`，`deque_pop_front(d, fallback)`，`deque_pop_back(d, fallback)`，`deque_get(d, index, fallback)`，`deque_contains(d, value)` |
| LinkedList | 同 Deque，将 `deque_` 换为 `linked_list_` |
| Tree | `tree_add(t, value)`，`tree_contains(t, value)`，`tree_remove(t, value)`，`tree_get(t, sorted_index, fallback)` |
| Graph | `graph_add(g, vertex)`，`graph_remove(g, vertex)`，`graph_contains(g, vertex)`，`graph_connect(g, from, to)`，`graph_disconnect(g, from, to)`，`graph_has_edge(g, from, to)`，`graph_degree(g, vertex)` |

Deque/LinkedList 的 `_push` 和 `_pop` 是尾部操作的别名。

索引从 0 开始。空容器、键不存在、负索引或越界时返回 `fallback`，且不会弹出或修改其他元素。`fallback` 必须与元素类型一致，并按普通函数参数规则求值。重复删除不存在的键/顶点/边不报错。Graph 连接要求两个顶点已存在，否则不添加边；degree 是出度，不存在的顶点出度为 0；删除顶点同时清理入边和出边。

## 复杂度与边界

List 索引 O(1)，追加 O(n)。标量 Map、Set 和 Tree 查找、修改 O(log n)；含复合类型参数的 Map/Set 当前线性查找 O(n)，相等最坏 O(n²)，每次元素比较的代价另计。栈和双端队列常规端点操作为摊销 O(1)，链表端点操作 O(1)；链表按索引读取、Tree 排序索引读取为 O(n)。图邻接表使用有序容器；删除顶点需扫描其他顶点以清理入边。

List 已支持 `for item in items` 按顺序遍历，元素类型必须已知；有类型的空列表不执行循环体。可运行样例见 [for_list.ths](../../examples/for_list.ths)。

这些是第一版基础集合：List 已支持 `len`、安全 `get`、不可变追加和 `for ... in` 遍历；其他集合提供各自的构造、查询和基本修改操作。通用入口及 eager snapshot 组合子见 [iterators.md](iterators.md)。仍未提供其他集合的直接 `for in`、树的父子节点 API、图遍历/最短路或直接 println。完整可运行样例见 [collections.ths](../../examples/collections.ths)。

## 结构相等（工作包 1.2）

`==` 和 `!=` 支持 List、Map、Set、枚举、Option、Result 以及由它们组成的可比类型。List 比较长度及同一位置的元素；Map 比较键值内容，Set 比较成员，均与插入顺序无关。枚举须是同一变体且每个字段相等；Option 与 Result 只比较当前有效分支。Text 按内容比较；不同分配地址不影响结果。

闭包、Iterator 及仍未定义结构比较的其他集合类型不能比较（`T0411`）。不可比成分藏在未选中的枚举变体里也会被静态拒绝，诊断指出字段路径。`<`、`<=`、`>`、`>=` 不因此对集合开放。

List 的平面相等比较为 O(n)，使用循环而非按元素递归，不随元素个数消耗调用栈。复合 Map/Set 采用通用相等回调做成员查找；相等比较的最坏时间为 O(n²)。泛型 Set 的 `iter` 快照按插入顺序，原标量 Set 保留既有顺序。

可运行正反行为见 [equality.ths](../../examples/equality.ths)；未定的 `[]`、`None` 可从另一侧或类型注解补全，双方都没有具体元素类型则拒绝。
