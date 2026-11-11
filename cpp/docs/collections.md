# 集合 API

## 类型和语义

- `List<T>`：保留原有同构、连续存储表示；`list_append` 返回新列表，不修改旧值。
- `Map<K,V>`：按键内容查询的字典，同键写入覆盖旧值；标量键使用有序存储，复合键不要求用户提供排序。
- `Set<T>`：唯一值集合。
- `Stack<T>`：后进先出；`Queue<T>`：先进先出。
- `Deque<T>`：双端队列；`LinkedList<T>`：双向链表。
- `Tree<T>`：标准库平衡搜索树，有序、去重；不是任意父子结构的通用树。
- `Graph<T>`：有向、无权、无重复边的图，允许自环。

`Map`、`Set` 支持复合值，例如 `Map<Text, List<Int>>`、`Set<List<Option<Text>>>` 和枚举。Map 的键与 Set 的元素必须能结构比较且不含Float（NaN不构成等价关系）；Float可作List元素和Map值。Map 的值可以是闭包，但含闭包的整个 Map 不能用于 `==` 或 `!=`。其他集合类型参数仍只接受现有标量类型。阶段1.6已支持具备有限构造基底的递归枚举，递归字段自动装盒；无有限基底报T0457。有限递归值可置于List、Map和Set中并按结构比较，见[递归类型规则](recursive-types.md)。文本键按内容比较，不按地址比较。除 List 外，当前集合仍是可变的引用语义：赋值、传参共享同一个对象；值语义与写时复制归工作包 1.8。

## 内存生命周期（已知边界）

工作包1.4统一了所有计数对象：canonical指针前8字节是 `i32 refs | u32 heap_type`，0为永久，本地计数通过同一组retain/release入口；归零后按只读heap表访问子对象，由迭代队列释放，不对长链递归调用析构。List值是单指针，负载为初始化个数、容量和连续元素，不再使用旧elemKind三态头。

形参借用，返回值拥有；let/const、字段、元素、闭包capture拥有。临时Text、Option/Result/枚举的活动字段、闭包环境、Iterator状态及snapshot buffer都纳入typed所有权。自赋值先取得新owner再释放旧owner，get/next从父容器复制拥有引用后才可释放父源。**没有追踪式GC，也没有语言层手动销毁API**。

`registry` 本包只保留非拥有的旧membership诊断，不再负责计数或free；物理删除及COW仍归1.8。`graph_connect(g, 1, 1)` 只保存顶点值，不构成句柄环；但现共享可变Map存入捕获该Map的闭包确实能形成RC环。默认短命进程可运行这类程序，`thesis test --leak-check`会明确报告不平衡，1.8值语义将排除此类环，本包没有引入环检测器或退出时强行清空来掩盖它。

使用 `thesis test --leak-check 文件或目录` 逐例核对对象数与请求字节数回到基线，程序stdout/stderr仍独立显示。JIT目前限一个闭合执行域，managed对象与literal不能逃逸到域外；退出前必须drain并回基线，才能卸载类型胶水。

[ABI/所有权契约](../../specs/runtime-abi-1.4.md)描述布局、类型表和执行域；[验收记录](../../specs/verifications/PHASE-1.4.md)记录原生检查器、深链、逐例leak与压力验证。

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
