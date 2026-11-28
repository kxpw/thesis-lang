# 工作包 1.4：运行时 ABI 与所有权契约

状态：**2026-11-11 已实现并验收**，见[完整证据](verifications/PHASE-1.4.md)。基线 `6458b67`；232条普通example输出与基线字节完全一致，逐例leak-check、百万轮RSS、原生检查器和12个CTest目标通过。

## 对象头与类型表

所有 canonical managed 指针指向 payload，前8字节恰好为：

```cpp
struct alignas(8) ThesisHeader { int32_t refs; uint32_t type_index; };
using ThesisVisitFn = void (*)(void *child_payload, void *context);
struct ThesisHeapTypeInfo {
  uint64_t fixed_size;
  uint64_t (*size)(const void *payload);
  void (*visit)(const void *payload, ThesisVisitFn, void *context);
  void (*drop)(void *payload);
};
struct ThesisModuleTypes {
  uint32_t abi_version, first_dynamic, count, reserved;
  const ThesisHeapTypeInfo *const *entries;
};
```

- refs==0 永久，正数为本地引用，负数保留共享编码且本包 fail-fast；INT32_MAX 再 retain 粘成永久，不溢出、不从 live 统计里抹去。
- 当前 payload 对齐最多8；没有额外隐藏头或 size registry。合法 heap payload 至少1字节。fixed_size非0时 size为空；变长类型用 size(payload) 算精确分配请求长度。
- 固定 heap IDs：0非法，1 Text/Path，2 native Collection，3 IteratorState，4永久空List；5–255保留。模块动态 IDs>=256，供 List<T> 和有序capture布局的 ClosureEnv 等真实堆布局。值描述符不使用这些 heap IDs。
- header中的索引只能查 heap表，不能把指针值大小或 inline enum/Option/Result 描述符误当heap布局。

`ThesisValueType` 保持现前5字段（size/equal/retain/release/print），末尾增加：

```cpp
void (*visit)(const void *value_slot, ThesisVisitFn, void *context);
```

Value.visit只借用，枚举每条拥有的RC边一次；同一对象出现两条边须报告两次，不去重，不改计数。retain/release胶水从同一遍历知识派生。Fn只访问env，不访问code；enum/Option/Result只访问活动字段；纯标量visit为空。

**2026-11-21 补充（Map/Set 哈希索引）。** `ThesisValueType` 末尾再加一个字段，`ThesisCollectionDesc` 末尾加 `key_kind`，Collection 的 heap 布局随之改变；本节以下关于 Collection 的 boxed 表述已被取代，权威在 `cpp/runtime/value_type.h`、`collections.h` 与 [cpp/docs/collections.md](../cpp/docs/collections.md)。

```cpp
uint64_t (*hash)(const void *value_slot);   // 只借用；equal 判相等的两个值必须同值；可为空
```

- 只有 Map 的键/值、Set 的元素的描述符带 `hash`（编译器按类型生成，与 `equal` 逐项对应）；别处的描述符该字段为空。为空时集合退回逐个比较，行为不变。
- `key_kind`：0 走描述符的 `equal`/`hash`；1 = 键是一个按位比较的 64 位字（Int）；2 = 键是 Text/Path 指针、按内容比较。1 和 2 由运行期直接算，结果与描述符一致。
- Collection（heap 2）改为变长：`size(payload)` = 结构体 + 内联条目区，创建后不变。键和值内联存放在条目里；Collection.visit 对每个活条目调 key/value 的 visit，Collection.drop 只释放条目数组和索引这两块 native 存储。

## 统一 allocator 与释放

权威声明由 `cpp/runtime/memory.h` 提供：

```cpp
void *thesis_alloc(uint32_t heap_type, uint64_t payload_bytes) noexcept;
void *thesis_retain(void *) noexcept;
void thesis_release(void *) noexcept;
int64_t thesis_is_unique(const void *) noexcept;
void thesis_drain() noexcept;
int64_t thesis_live_objects() noexcept;
uint64_t thesis_live_bytes() noexcept;
const ThesisHeapTypeInfo *thesis_type_info(uint32_t) noexcept;
const ThesisHeapTypeInfo *thesis_builtin_type_info(uint32_t) noexcept;
```

引用计数读写只在统一入口。release归零只入TLS队列；最外层drain迭代释放，回调内release不启动嵌套drain。每个待释放对象先计算保存payload长度，再visit释放RC边，再drop析构native辅助存储，最后free(p-8)并减live对象/字节数。字节数包含8字节头，不含malloc rounding和native标准容器辅助容量。

Collection用placement-new；registry本包只保留非拥有的旧membership诊断，明确仍属1.8待删的过渡例外，不再掌握计数/free。Collection.visit通过boxed value.visit枚举边；Collection.drop对boxes明确disarm/free-bytes-only后再析构native容器，不能再触发value.release。普通替换/删除仍正常release旧value。

## payload 和边界

- Text：`[i64 byte_length][UTF-8 bytes][NUL]`，size=len+9；值指向length。`thesis_text_data(const void*) -> const char*`与`thesis_text_byte_length(const void*) -> int64`是显式边界。`thesis_text_from_utf8(raw,len) -> Owned`用于native创建。
- List：`[i64 initialized_count][i64 capacity][T elements]`，size=16+cap*sizeof(T)。语言值改为单指针。`thesis_list_alloc(u32 heap_type,i64 capacity,i64 element_size)->Owned`从count0开始；逐项移交owner后才增加count。cap0可返回heap4永久空对象。全局/字面量空List使用相同安全布局。
- Fn：值仍`{code,env}`，env按capture布局拥有独立heap头，空capture为null；不能用Fn签名缓存env布局。
- Iterator：heap3 payload为`{owned canonical List<T>* snapshot,i64 cursor}`，size16。aliases继续共享cursor；next返回独立拥有的项，collect复制剩余项，不推进cursor。List可共享为不可变快照，mutable collections仍做eager snapshot。
- 语言Text与内部raw CString分池。Expr Text、语言env/path/集合Text参数使用canonical；printf格式、format_raw、metadata词语、test_open路径使用raw。不能猜测指针种类。
- 本包迁移表示并修复释放，不提前更改已有C串/NUL运算语义；若改为全域长度语义须同时更改CT/const/运行时，归2.4。formatter继续按byte_length显示，保留当前已测行为。

## AOT、JIT、native tests

模块生成const heap表、`__thesis_module_types()`和公开`thesis_type_info` accessor，abi_version=1、first_dynamic=256、reserved=0。AOT runtime archive只声明provider，不含host或weak兜底实现。

compiler单独链接host provider：builtin直接查native表，动态查执行器安装的TLS ModuleTypes。JIT添加模块后lookup getter并核对ABI；执行期间安装TLS，结束时drain且live回进入基线，再恢复/卸载。native函数内部已绑定host provider，不能靠ORC同名符号替换。缺getter/旧ABI应干净拒绝。native runtime tests单独链接const test resolver，不把它放进AOT core archive。

本包的执行域是单个闭合模块。managed对象、descriptor、胶水和JIT literal不得跨执行域逃逸；永久标志不延长LLJIT rodata寿命。失败路径也不能在动态对象仍可能被释放时卸载其胶水；优先明确fail-fast，不返回后静默留下悬空dispatcher。多模块embedding另行设计。

## 显式所有权

每次求值有独立TempId，不能退化为按llvm::Value*猜一份owner。使用Trivial/Immortal/Borrowed/OwnedTemp及父owner信息；managed producer必须显式报告合同，不依赖CallInst名字。统一typed ScopeFrame，取代Text/List/Handle三表。

参数借用，返回拥有；let/const、字段、元素、capture拥有。Owned临时可移动，Borrowed复制时retain；full-expression结束释放未转移根。assignment先取得新owner再drop旧owner。分支结果移交到join根后清分支；循环每轮清body，break/continue按深度展开；for先持有源。thunk与普通fn共用正确return/unwind。get/next命中先复制子值，再清parent；fallback各求一次，未选中owner也释放。

纯Int/Bool/Unit不建立RC根，不发noop调用。greet旧IR只有一个concat、0 retain/release；直接fresh返回移动保留该指标。

## leak-check 与内部协议v2

main负责CLI/run/parser/报告，发射器末尾增加`bool leakCheck=false`。普通模式保持1.3协议v1与原始输出。leak模式调用`thesis_test_open_leak(raw_path,count)`，头为`THESIS-EXAMPLES 2 N`。每例：drain，取before对象/字节；求值/比较并写R；清理全部case owner、actual/expected/实参临时；drain；取after；调用：

```cpp
void thesis_test_leaks(void *writer, int64_t index,
                       int64_t before_objects, int64_t after_objects,
                       uint64_t before_bytes, uint64_t after_bytes) noexcept;
```

它在该R后写`L id objects_before objects_after bytes_before bytes_after\n`；每条必须有一个L再接受下一R/END。读取端严格核对模式与完整帧，CLI要求typed status与两项基线都通过；泄漏单独说明，不按显示字符串猜测。失败例同样清理。零例仅check不执行main。

验收包括232例逐例回基线、十万节点非递归释放、百万轮语言压力在前1%后RSS±5%、ASan/UBSan、AOT/JIT寿命、partial初始化、自赋值和控制流、原有输出字节不变以及标量IR开销。内部profile不增加语言builtin，不用强制清空registry伪造通过。
