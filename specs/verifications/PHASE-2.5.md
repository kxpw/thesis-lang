# 工作包 2.5：列表与映射

状态：**完成（2026-11-15）**。基线是 2.4 合入后的 `feat/2.4-text`。

## 范围

ROADMAP-DETAIL §2.5 的七个内建（多出一个 `list_concat` 的实现细节和一个新增的
`list_has` 相等路径）。运行期算法在 [`runtime/list_ops.cpp`](../../cpp/runtime/list_ops.cpp)（新）。

## 设计要点

1. **全部返回新列表。** 值语义：原列表不动。元素整块 `memcpy` 搬运，然后通过
   List 堆类型的 visitor 给新缓冲的每个元素各 retain 一次 —— 和
   `thesis_text_lines` / `thesis_list_append_take` 是同一套规则。
2. **排序不动引用计数。** 排序是**置换**所有权，不是复制值，所以既不 retain
   也不 release。自底向上的稳定归并，先把元素搬进临时缓冲再逐轮并回去。
3. **`list_has` 复用结构相等。** 运行期收一个 `int64_t (*)(const void*, const void*)`
   的薄壳（两个参数都是元素地址），薄壳由发射器按元素类型生成、内部调那个类型
   自己的相等函数。所以 `==` 和 `list_has` 不可能给出不同答案。
4. **`list_sort_by` 的键函数也是这样接的。** 闭包是 `{ 代码, 环境 }` 两个机器字，
   只有编译器知道怎么按 `T` 的 ABI 把元素摆进去。发射器生成
   `int32_t (const void* a, const void* b, void* ctx)` 的比较薄壳：从 `ctx`（闭包
   所在的那块栈内存）取代码与环境，各取一次键，按键的类型比较。返回 `Text` 的
   键在比较后释放 —— 否则每比较一次漏一份。
5. **`Float` 的 NaN 有决定。** NaN 排在所有数**之前**。IEEE 只说 NaN 与任何数
   无序；不作决定的话排序在这些输入上就不是全序，稳定性也无从谈起。
6. **`map_keys` / `map_values` 按插入顺序。** 走 1.8 的
   `thesis_collection_at_copy`，它给的是**持有**的副本，所以直接放进列表就是列表
   的引用，不再加一次。

## 修复的真实缺陷

**往只读的永久空列表写 `count` 会崩。** `thesis_list_alloc(heap, 0, …)` 返回的是
`memory.cpp` 里那块 `const EmptyList`（heap 4，在只读段）。新写的 `allocate` 一开始
无条件写 `count`，于是 `list_slice(xs, 0, 0)`、`map_keys(空表)` 这类空结果直接
访问冲突（0xC0000005）。修法：`count == 0` 时不写它的 `count`（本来就是 0），
`retainChildren` 也先看 `count` 再决定要不要调 visitor。

这一类陷阱在 1.8 就已经埋下（谁能想到「返回空列表」返回的是只读对象），只是
2.5 是第一次有内建**在别人的列表上构造新列表**。

## 验收清单（对应 ROADMAP-DETAIL §2.5 测试标准）

| 标准 | 结果 |
|---|---|
| ① 每个函数的边界 example（空、单元素、越界） | ✅ [examples/list_ops.ths](../../examples/list_ops.ths) **55 条 example**，16 个函数；空列表、单元素、越界、`from > to`、等长键的稳定性都有 |
| ② `list_sort` 对 10 万个随机数的结果与参考实现一致；稳定排序有专门用例 | ✅ `tests/list_runtime.cpp` 的 `testSortMatchesReference`（10 万个 `mt19937_64` 随机整数与 `std::stable_sort` 逐项比对）、`testSortIsStable`（2 万个键的 `list_sort_by` 与参考稳定排序一致） |
| ③ `xs = list_append(xs, v)` 摊销 O(1) | ✅ 1.8 的 `test_list_append_contract` 已钉住，2.5 未改动该路径；`examples/list_ops.ths` 的 `append_n` 另有一条语义用例 |
| ④ 100 万个键的 `Map` 每次操作耗时 | ⚠ **不做计时**：CI 上计时不可信。正确性由 `examples/list_ops.ths` 的插入顺序用例覆盖；耗时上限归 **2.9 性能预算**（那才是把时间钉进 CI 的工作包） |

## 实测结果

- `ctest`：**18/18 通过**。
- `thesis test examples`：**416 个例子通过**（2.4 是 361，2.5 新增 55）。
- `tests/collections_runtime` 新增 `testListRuntime`，并入既有的逐步骤内存基线检查。
- 单文件行数：`cpp/src/thesis` 与 `cpp/runtime` 全部 ≤1000 行。

## 未在本包内完成

- **`Map` 的 `keys` 排序**：`map_keys` 给的是插入顺序；要排序就 `list_sort(map_keys(m))`，
  不新增 `map_sorted_keys`（一种写法原则）。
- **`list_sort_by` 的键限制在 `Int`/`Float`/`Text`**：其它类型要先映射到这三种之一。
  这是刻意的——语言里只有这三种有全序。
- **`list_max` / `list_min` / `list_sum` 之类的聚合**：没有进 2.5 的清单，也不新增。
