# 工作包 1.6：递归类型与自动装盒

状态：**完成（2026-11-12）**。基线为已验收的记录类型提交 `bba8d24`。递归类型实现、12项CTest、119条单元测试、253个官方例子逐例leak-check及生成代码检查器均通过；下列证据区分实际运行、测试范围与保留边界。

## 实现契约

前端对具体枚举的拥有字段依赖构图，识别强连通分量。函数值的参数/返回签名不等于其实际捕获，不作类型声明的拥有边。最小不动点判定有限构造：某枚举任一变体的字段全可构造则该枚举可构造；Option/List/Map/Set 的空值可以终止递归，Result 的任一可构造分支也可以。无有限构造基底报 T0457。

`Typed.recursiveEnums` 使用具体枚举身份；`Typed.boxedFields` 以枚举、变体与原声明字段序号描述需要间接化的字段。语义 Ty 不改变。List/Map/Set 等根类型本已是 canonical 指针，不再额外装盒；inline 枚举/Option/Result 字段按整值装盒，切断无限内嵌布局。

Box<T> 的负载是字段语义值，使用1.4的动态heap表、统一引用计数和迭代释放。父枚举visitor只报告box这条拥有边，box归零后队列继续访问其负载，不在父visitor中递归解盒。构造、match、1.5记录投影、结构相等、具名显示与顶层常量使用同一字段映射。盒地址不参与结构相等。

本包不添加指针语法、手工释放或第二种递归控制流，保持六条原则；它使树、JSON等有限递归数据可以直接表达。深链释放不消耗线性调用栈；普通用户递归函数、深值的显示/比较调用栈并不因此自动变成常量空间。共享可变Map形成的运行期引用环仍与有限类型递归区分，COW语义归1.8。

## 验收清单

- [x] 直接递归表达式树求值、结构相等与具名打印。
- [x] 互递归枚举，共享有限基础变体。
- [x] List/Option/Map/Result及具体泛型中的递归值。
- [x] 顶层递归常量与投影、boxed Option/Result字段、managed子值拥有关系。
- [x] 循环创建十万节点链再丢弃，无栈溢出，逐例对象数/字节数回基线。
- [x] 无基础变体的直接、互递归及具体泛型类型，在check/test三种格式下前端拒绝，JSON实际解析，explain正文。
- [x] 旧T0453合法递归夹具保留为无环正例，原有错误覆盖按真实规则迁移，不删除夹具掩盖错误。
- [x] JIT递归盒类型表与执行域回基线。
- [x] 全套CTest、全部官方example及leak-check、源码行数和diff检查。

## 实测证据

- 新官方 `examples/recursive.ths` 11条全过；全目录共33个源文件、253条example，`test --leak-check examples`报告253条通过、0个不平衡。
- `ok-recursive-deep.ths` 的0/3/100000节点三例全过，100000条带Text拥有字段的链构造后丢弃，不爆栈，活对象及请求字节回本例基线。释放复用1.4队列，不为递归值加入退出时强制清空。
- `ok-recursive-fields.ths` 五例正式回归通过：permanent递归盒/常量相等/常量投影、whole Option字段解盒、临时父值的字段、whole Result字段、同一指针lane在Text与Box变体间区分。额外13条现场后端探针也通过，包括互递归与十万节点释放。
- 三个无基底夹具×check/test×human/json/short的18项拒绝矩阵进入CLI目标；6份JSON经Python json.loads实际解析，均为T0457。T0457有explain正文。三个原T0453合法递归夹具保留并迁移为有限、无环正例，未丢弃文件以掩盖错误。
- 119条单元测试通过，其中本包新增7个：精确boxed声明字段mask、SCC互递归与无环前向类型、Option/Result有限基底与容器空基底、Fn签名不作拥有边、late/early具体泛型实例与两次infer稳定性、generic wrapper前向注册、无基底与隐藏Fn/资源限制。原112条覆盖保留。
- JIT内存目标16例通过，新用例实际执行递归盒的值比较、具名打印和释放；只读heap表与执行域对象/字节基线验证通过。旧List/Env双模块检查保留，新Box样例单独按实际布局检查，不强求不存在的List/Env。
- 全量首次12目标中11项通过，新增JIT辅助函数原先误要求List和Env至少2种layout，修正为递归Box只读layout检查后，unit119、CLI和JIT增量复验均通过；最终完整构建后再次全跑12项CTest，12/12通过，总耗时301.79秒；包括正式递归fields夹具、119条单测和JIT16例。
- ROADMAP-DETAIL 1.6与 `cpp/docs/recursive-types.md` 的现行代码块各经check和test --leak-check通过。

## 生成代码 ASan / native UBSan

独立验收以编译器输出的AOT LLVM IR（自带只读heap provider）链接四个原生运行时实现，未链接host provider或native test resolver。工作负载含100000节点链、直接/互递归、whole Option/Result字段、permanent常量投影、混合指针lane、Map/List拥有边及结构比较。额外C++ atexit wrapper执行drain并核对live统计。

Clang23.1.5使用 `-std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer`。预生成IR需明确添加sanitize_address属性才会插桩，现场脚本为72个define添加该属性，并另行生成instrumented IR核对存在真实ASan load/store报告调用。UBSan覆盖原生C++与wrapper；不把它描述为已对预生成IR中所有操作补齐C++前端UB检查。

独立复验结果：退出0；stdout为100000及true；stderr唯一自检行是 `recursive sanitizer live_objects=0 live_bytes=0`，无ASan/UBSan运行报告。现场命令、哈希清单和日志在本机TEMP的 `thesis-emit-split-20261111/recursive16-sanitizer/` 保存，主agent再次运行verify_run.py确认了退出码、输出、统计和插桩。

本包不改变runtime ABI。最终语义见 [recursive-types](../../cpp/docs/recursive-types.md)；未承诺任意深的用户递归求值/显示/相等恒定栈空间，也未把共享可变容器环计数回收列为已解决。
