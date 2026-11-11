# 工作包 1.4：按类型释放与统一对象头

状态：**完成，2026-11-11**。基线 `6458b67`；实现契约见 [runtime-abi-1.4](../runtime-abi-1.4.md)。12个CTest目标全部通过，232条官方example逐例leak-check通过；普通输出字节与基线一致。

## 实现范围

- canonical managed 指针前8字节为 refs:i32/type_index:u32，0永久，本地计数统一经 retain/release/is_unique；负数编码保留，饱和不溢出。
- 值描述符 size/equal/retain/release/print/visit 与堆描述符 fixed_size/size/visit/drop 分离。对象归零入TLS队列，先算长度、visit释放拥有边、drop清native辅助存储，最后free；不递归destroy深链。
- Text 值指向length+bytes，内部 raw CString 独立常量池；List 值改为单指针，payload为initialized_count/capacity/elements。Fn仍code/env，env按具体捕获布局分配；Iterator状态与snapshot buffer纳入真实RC。
- 发射器使用独立TempId/显式Trivial、Immortal、Borrowed、OwnedTemp和typed ScopeFrame，覆盖参数借用、返回拥有、字段/元素/capture、分支、循环、break/continue、self-assignment、get/next/collect和每例输入/输出临时。
- AOT使用只读模块heap表，host/JIT使用执行器TLS provider；native resolver只进入测试目标，不进入AOT archive。JIT校验ABI，结束时drain并回基线才恢复/卸载；Module/LLVMContext在错误路径也按正确顺序析构。
- --leak-check使用内部报告v2，每个R后须有L对象/字节before/after，严格检查模式、顺序、完整结束。比较通过且两项基线恢复才通过；不是在进程结束时强制清空registry。registry仅保留非owning旧诊断，1.8仍负责物理删除及COW。

## 已验证证据

1. 所有232条普通example结果、函数输出、stderr，与1.3基线原始字节完全一致（31份源文件）。基线/新输出留于本机临时验收目录。
2. Native完整套件MSVC运行通过：头偏移、永久0、饱和、负数/非法heap/错误size死亡测试、partial初始化、共享边、重入drain、100000节点非递归链、Collection disarm/destructor、旧Text/集合API；最终live_objects/live_bytes/collection_live均0。
3. 同8份native源在clang++ -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer下编译/运行均0，ASAN_OPTIONS=halt_on_error=1:alloc_dealloc_mismatch=1，UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1；无sanitizer运行报告。
4. Unicode CSV profiler实测10000次Text分配：唯一采样row为10000,1,18,4702208，字段精确且不污染stdout。
5. ownership语言夹具15/15，通过逐例对象/字节基线；覆盖内部符号同名、相同Fn签名不同capture、自赋值、临时get/next、boxed remove后存活、循环continue/break、for临时源与返回借用值。
6. 百万轮语言压力最终复跑通过：5000000次分配、500个RSS样本，第一1%分配（50000次）后baseline=min=max=4362240字节，波动0%，满足±5%；6条压力例子全部回对象/字节基线。首次整合采样为4358144字节且同样平坦。内容包括Text、List、Option、Result成功/错误、记录、闭包和函数间借用返回。原始最终CSV保存在本机临时验收目录final-memory.csv，源码夹具与采样解析随仓库保留。
7. JIT正式目标15 cases/0 failures：独立typed leak sessions/Unicode路径、不同heap256布局、旧TLS sentinel和table恢复、8种错误ABI干净拒绝、同Session重复模块拒绝、managed main返回值drop与真实JIT泄漏死亡检查。
8. 当前108个单元测试通过，闭包free-variable回归加入原有capture契约测试，未删除覆盖。

## 整合中发现并修复的边界

- Bind/Stmt的逻辑Unit不按child的managed类型分类；Unit assignment先求RHS再处理无physical slot。
- 不再通过短命stmtToExpr深拷贝地址缓存closure thunk。
- 前端原先捕获所有外层名字，产生未使用Map的假RC环；改为typed AST的实际自由变量，处理嵌套closure、参数、match/for/block绑定。真正引用自身容器的旧alias循环仍由leak检查拒绝，COW归1.8。
- 原测试中的旧List双字布局/旧env_new/旧thunk临时名字断言迁移为新ABI语义，并增加IR验证。
- 十万元素标量列表构造出现编译性能退化：未降低测试规模或放宽超时。对至少64项且全部是Int字面量的无副作用列表，使用私有常量数据memcpy到独立canonical List，然后一次发布count；其它表达式不触发，managed元素仍逐项take/store/count，原部分初始化安全不变。隔离100000元素测试最终耗时2.587秒，比较及leak基线均通过；JIT注册了intrinsic lowering所需的C内存函数。
- Int/Text各3项的未优化IR策略检查：前者count仅写[3]，后者写[1,2,3]，两者data+16仅计算一次，两个例子均0不平衡。

## Native sanitizer源哈希（已与当前8份源复核一致）

```text
9197A203482A0354B1A23A1F3E3499F9A5B628BF17E6D8DF156F07C2ADBB0A10 runtime/memory.cpp
522B17313C74FC402520930A190ED1F0BDB571914F1964F6116CCC854871FA4D runtime/text.cpp
0686DFF471CD566515BC06513C16771F1DA53671C359509EFB67B36E6197D820 runtime/collections.cpp
C9BEF161199BE929498E468C0CB4BC40778355F668222E84CAA66555D5B662A8 runtime/test_report.cpp
5D13585BD8BF9FAE82C33EFFA113251805124D77C26AF19843F172ED6958CA45 tests/collections_runtime.cpp
9DC24C748BF645F654165FEBF93FFF722860D05AC706C1D46DC0CFB7FF5B1858 tests/value_collections_runtime.cpp
53B92555C43971885308A0CD5BE0130C83247124AD875E825DA94C448E161482 tests/runtime_type_resolver.cpp
E1DF39933D831FA421B614D960866BBE7B10F980B51D213A3C2453CFCBDF724B tests/memory_runtime.cpp
```

## 最终收口

- 12/12个CTest目标通过：最后全跑中11个通过（含memory、memory_jit、108单元、typed协议及golden）；仅CLI三处旧IR名字断言需按新ABI迁移，保留覆盖补跑后45.23秒通过。编译器实现未再因这些断言改动，最终全部目标为绿。
- memory目标涵盖全232例逐例--leak-check、15条所有权例子、真实alias循环应失败的负例、百万轮RSS/live与greet/scalar/sign IR检查。真实native held-object负例和objects-only/bytes-only统计反例证明检查器不是硬编码0；v2 writer缺L/重复/错编号/错误模式死亡测试均过。
- 原有example数量和用例覆盖未删除，普通模式232例输出原始字节完全相同；十万元素比较保留规模并恢复正常编译耗时。
- 单个cpp/src/thesis源文件仍≤1000行，git diff --check通过；Native ASan/UBSan八份源哈希与保存日志逐一匹配。
- 文档与路线图同步；Text/NUL运算语义改进仍归2.4、COW/registry删除仍归1.8。当前JIT单闭合模块与无managed逃逸的约束明确，不承诺未来多模块embedding。
