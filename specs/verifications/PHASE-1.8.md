# 工作包 1.8：集合值语义

状态：**完成（2026-11-12）**。实现基线 `2e4cfe5`（浮点数）。

## 语义

- 集合是值：`Map`/`Set`/`List` 每次逻辑更新都返回新的值。修改写成赋值，例如 `m = map_put(m, k, v)`；`map_put`、`map_remove`、`set_add`、`set_remove`（以及 `list_set`/`list_append`）只允许出现在赋值右侧、绑定初值或分支体中，其它位置报 `T0459`。
- 写时复制：更新消费源集合的**一个**所有权。唯一持有（`refs == 1`）时原地修改；共享时分离一次，之后继续原地修改。分离是唯一计入语义拷贝的操作。
- 只有声明它的 `let` 名字能改集合：形参、闭包捕获、`const` 绑定都是只读，赋值分别报 `T0427`/`T0429`。闭包捕获的是那一刻的值，之后的赋值只改名字。
- `List` 追加在唯一持有时原地扩容（容量按倍增成长），因此循环里追加是摊销 O(1)，不产生语义拷贝。
- `Map`/`Set` 按**插入顺序**遍历；替换已有键保持位置，删除后重新插入排到末尾。`for k, v in m` 绑定键和值，`for x in s`/`for x in xs` 绑定单值。循环持有进入时的快照，循环体里对同名变量的赋值不影响本次遍历。
- 空集合用无参构造 `map_new()`/`set_new()`/`[]`，类型来自注解或上下文；推不出来报 `T0403`。带样本的 `map_new(k, v)`/`set_new(v)` 保留为兼容写法。
- 只保留 `List`、`Map`、`Set`。`Stack`、`Queue`、`Deque`、`LinkedList`、`Tree`、`Graph` 的类型名与内建名一律报错。
- `Map` 键与 `Set` 元素必须能比较（1.2 的规则，1.7 的 Float 限制继续生效）；`Map` 值可以是闭包等不可比成分，集合内容比较按结构进行，与插入顺序无关。

运行时只保留一种集合负载：编译期生成的值类型描述符（键、值、种类）决定元素布局，`Map`/`Set` 共用一条插入序实现。集合不再登记进任何全局表，对象头与释放路径和其他托管对象完全一致。

## 验收清单

- [x] 写时复制：唯一持有原地改、共享分离一次、后续更新重新变为唯一。
- [x] 修改位置规则与只读绑定（形参、捕获、`const`）的正反回归。
- [x] 插入序遍历、替换保位、删除后重插、`for k, v in m`。
- [x] 空集合无参构造与无法定型诊断。
- [x] 六种旧集合的类型名/内建名删除，运行时 `registry` 删除。
- [x] 全量 CTest、官方例子逐例内存检查、原生 ASan、JIT 通道。

## 实测结果

- 1.8 的语义夹具 `cpp/fixtures/phase1/ok-collection-cow.ths` 10 条全部通过：别名后修改、插入序与替换保位、`remove` 后重插、循环内更新原名不影响遍历次数、闭包捕获旧值、纯更新结果丢弃、列表增长与列表别名、形参只读、循环快照计数。
- 原生集合目标新增 `test_collection_cow_contract` 与 `test_list_append_contract`：100 次唯一更新后拷贝计数为 0、首次共享写为 1 且之后仍为 1；替换保位、删除重插排末尾；100 次唯一追加后容量按倍增成长且拷贝计数为 0；共享追加分离一次；越界 `list_set` 是 no-op。
- 原生目标整体退出码 0；同一套测试在 MSVC AddressSanitizer 下（`-fsanitize=address`，`/Od /Zi`）运行无报告。
- 12 项 CTest 全部通过（257.06 秒），其中 `collections_runtime`、`phase3`（117 例）、`iterator`（42 例）、`cli`（含 11 个浮点反例矩阵与 20 个 `err-collection-*` 系列）、`typed_examples`、`memory`、`memory_jit` 均过。
- 官方例子 273 条全部通过且逐例 `--leak-check` 为 0 不平衡；`examples/collections.ths` 9 条、`equality.ths` 27 条、`iterators.ths` 4 条、`escape.ths` 8 条、`floats.ths` 29 条、`records.ths` 10 条、`recursive.ths` 11 条为本次改写后重新验证的文件。
- 编译器与运行时源码仍满足单文件行数上限（最长 `parser.cpp` 975 行，新 `types_collections.cpp` 192 行，`emit_collections.cpp` 57 行，`runtime/collections.cpp` 482 行）；`git diff --check` 通过。

### 原地追加的伸缩性

路线图 ③ 要求「10 万次与 100 万次的耗时比在 8 到 12 之间」。实测小于 100 万次时，追加总耗时被进程启动和编译掩盖（100 万次追加本身只有毫秒级），因此改用同一份编译产物、由 `THESIS_APPEND_N` 在运行期决定规模，再用规模 1 的基线扣除固定开销：

| 追加次数 | 端到端中位数 | 扣除基线后的追加耗时 |
|---|---|---|
| 1（基线） | 0.483 s | — |
| 10,000,000 | 0.662 s | 0.179 s |
| 100,000,000 | 2.161 s | 1.678 s |

规模增长 10 倍、追加耗时增长 **9.38 倍**，落在要求的 8–12 倍区间；平方级实现会接近 100 倍。复核脚本已入库：[verify_collection_cow.py](../../cpp/tests/verify_collection_cow.py)（`python tests/verify_collection_cow.py`，退出码 0 表示区间内），同一脚本连续两次运行的比值为 9.84 与 9.38。拷贝计数为 0 由原生 `test_list_append_contract` 独立断言。

### 运行时没有全局可变状态

用 `dumpbin /symbols build/lib/thesis_collections.lib` 枚举本项目的可写数据符号：只剩 `thesis_collection_heap_type` 与 `thesis_text_heap_type` 两个只读 heap 描述符（均带 `const`）。原先的 `std::map<void *, Collection *> registry` 已不存在。其余可写符号全部来自 MSVC 标准库自带的 `__local_stdio_printf_options::_OptionsStorage` 与 locale facet `id`，属于运行库内部状态，不是本语言的集合表；本包不声称消除它们，也没有新增任何项目自有全局表。

## 删除与迁移

- 运行时 `registry`（`std::map<void *, Collection *>`）删除，集合直接使用 1.4 的规范对象头、只读类型表与迭代释放队列。`thesis_collection_live()` 保留符号但恒返回 0，仅作旧调用兼容。
- 旧的标量集合负载改用独立堆类型号 `THESIS_HEAP_SCALAR_COLLECTION`（5），不再复用 16 字节的 `Collection` 负载；这与 1.8 正式路径互不影响。
- `examples/collections.ths` 从 17 例减到 9 例（删除 `stacks`、`queues`、`deques`、`linked_lists`、`trees`、`graphs`、`bool_stack`、`graph_boundaries`）；`equality.ths` 删除 `graph_degree_type` 1 例，共净删 9 条例子。`iterators.ths` 的 `snapshot` 改为 `Set` 值语义快照。
- `cpp/tests/phase3.cpp` 删除了 7 个仅针对旧集合的内联用例体（每个在 bounded/未 bounded 两种模式下各一次），其余类型推导覆盖保留。
- `cpp/tests/memory.cpp` 原先依赖「共享可变集合造成 RC 环」的负例改为写时复制快照的正例；真实泄漏的负例仍由 `typed_examples` 的原生 held-object 测试独立覆盖。

## 未在本包内完成

- 1.9 的 API 去哨兵（`list_get`/`map_get` 改 `Option`、删除 `Iterator` 与组合子）不在本包范围；旧式 `fallback` 参数与 `iter`/`map`/`filter`/`fold`/`collect` 仍保留并通过回归。
- `Map` 的键序仲裁（`sort`、切片等）属于 2.5。
- 线程之间共享集合（计数转共享、跨任务传值）属于 4.4；本包只在单线程下验证写时复制。

## 文档

现行规则见 [collections.md](../../cpp/docs/collections.md)；写时复制与所有权契约的 ABI 层面说明见 [runtime/collections.h](../../cpp/runtime/collections.h)。
