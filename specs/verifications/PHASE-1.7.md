# 工作包 1.7：Float

状态：**完成（2026-11-12）**。实现基线 `17acc72`（递归类型）。12项CTest、125条单元测试、282个官方例子逐例leak-check均通过；运行范围、位模式往返与检查器证据如下。

## 语义与实现

- Float是64位IEEE 754（LLVM double）。字面量要求digits.dotdigits，可带指数；与Int无隐式转换。同Float支持+、-、*、/和比较，余数不开放；除零是IEEE inf/NaN，不走整数陷阱，不启用fast-math。
- float_from_int使用有符号转浮点；int_from_float先按ordered比较检查[-2^63,2^63)，只有safe分支执行fptosi，NaN/inf/越界直接None。截向零，不能先转换再猜错误。
- Text转换采用规范canonical Text和完整字节区间；thesis_runtime::parseFloat/formatFloat在运行时、前端纯常量及后端顶层const共享，避免locale、NUL或leading+规则分叉。runtime解析通过out-pointer返回，避免平台聚合C ABI差异。
- 文本格式为最短可往返数值，finite位模式（含负零/子正规数）恢复；NaN payload不属于文本协议。source formatter强制保留小数点，不将Float格式化成Int。范围错误字面量（含解析器报out_of_range的下溢）使用T0458，不猜指数捏0。
- Float可在List/Option/Result/枚举/递归盒以及Map值中存在，比较为精确IEEE相等；Float及含Float复合值不能作Map键或Set元素，诊断T0414。NaN不构成集合需要的等价关系。
- 引用计数将Float视为trivial，无RC边；纯Float函数IR应不产生RC调用。文本转换返回值遵守拥有约定。

不新增控制流、约等于语法或隐式转换，六条原则不削弱；四个显式转换函数是新的标准数值边界。需要容差时使用显式数值/Bool计算。

## 验收清单

- [x] 四则与比较、0.1+0.2不等0.3、IEEE特殊值和转换边界。
- [x] 10000个有限随机bit patterns文本往返精确相同，含signed0/subnormal/max有限数边界；每次Text释放后回基线。
- [x] Float字面量、混合运算、Int形参、集合键、余数、指数与范围错误的check/test三种格式回归，JSON真实解析。
- [x] 常量求值与运行时规则一致；格式化重复稳定，AST JSON合法；整数范围循环不变。
- [x] Float容器/递归字段、逐例内存检查、JIT转换调用与heap metadata。
- [x] 完整CTest及官方example通过；生成代码ASan/native UBSan与安全fptosi IR验证。
- [x] 文档、路线图和审计状态同步，源码行数与diff检查。

## 实测结果

- 完整Release构建通过，12个CTest目标全过，耗时268.48秒。随后仅补入最后的unit/CLI断言与underflow夹具，增量构建后125条单元测试和CLI目标再次通过（56.55秒）；编译器行为实现其间没有再更改。原有119条单元覆盖保留，本包新增6条，涉及tokens/AST JSON/source格式、范围、严格类型/键、常量IEEE及转换oracle、泛型/递归/容器与Iterator<Float>。
- `examples/floats.ths` 29条例子通过，包含0.1+0.2!=0.3、inf/NaN、±0、FP转Int上下边界及向零截断、Text转换、子正规数、List/Option/Map值、递归枚举Float字段、顶层常量和0..n范围。官方全目录34个文件、282条例子逐例leak-check全过，0不平衡。
- 原生 `float_runtime.cpp` 在既有collections_runtime目标中执行10000个确定性随机有限binary64位模式的Text往返（逐次比较原始64位），另测±0、±1、min正常值、min子正规、max有限值及符号。每次往返后live对象/请求字节回基线；全套native目标末尾也为0。NaN不纳入随机有限集合，特殊inf/nan另测语义，不误称NaN payload保真。
- native解析负例包括空、前后空白、尾随字母、hex形式、坏符号、上溢/下溢和内嵌NUL后尾部；失败不写out。显式正号、整数/指数文本、inf/nan有效。可用非C小数locale时仍输出/解析点号；未修改编译器生产路径的locale。
- 11个err-float夹具×check/test×human/json/short共66项拒绝矩阵通过；22份JSON经Python json.loads实际解析，全部预期码：混合/余数411、Int形参/Float复合键414、坏小数/指数0202、解析范围458；explain458正文通过。
- AST命令输出可被JSON解析，最终Float官方文件含68个Float节点。两次源格式化字节不变；前后AST每个Float literal的binary64位模式一致，格式化产物check/test --leak-check通过，不把Float变为Int、不破坏0..n。
- JIT内存目标由16增至17例，新增Float scalar环境、List<Option<Float>>、textfromfloat/parse native调用和print callback；实际执行通过，TLS域与live基线恢复。纯Float算术函数的IR含fadd/fmul double而无RC或noop call，既有greet/scalar/sign指标仍通过。
- 额外20条后端现场例子全过且0内存不平衡，包含邻接整数边界、nested Option/Result/record/recursive Float、Map值、深层NaN不等与普通println。生成IR检查确认唯一fptosi在float.int.safe块，条件为ordered lower inclusive -2^63与upper exclusive +2^63；invalid块无转换，未启用fast-math。

ROADMAP-DETAIL 1.7与 `cpp/docs/floats.md` 的现行代码块均经check及test --leak-check通过。全部生产编译器源文件仍不超过1000行，最长parser.cpp为972行，git diff --check通过。运行时没有新增source可观察的隐式转换或RC操作。

## 生成代码与原生检查器

独立验收使用Clang23.1.5，命令参数为 `-std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all`，输入为AOT生成IR（自带heap provider）、5个runtime cpp（含float.cpp）和原生边界harness；未链接compiler host provider或test resolver。

52个generated IR define明确添加sanitize_address，再由脚本生成instrumented IR，核实存在真实ASan load/store报告调用。UBSan覆盖native C++运行时/harness前端语义，不将预生成LLVM IR描述成拥有全部C++前端UB元数据。

原生harness通过IR公开wrapper调用真正生成的int_from_float函数，检查15个边界（±0、±3.9、Int边界及nextafter两侧、±inf、qNaN、±subnormal）；另检查10000个有限随机Float的生成转换与Text位模式往返。最终退出0，stdout精确true，stderr仅自检：`Float sanitizer boundaries=15 finite_random_roundtrips=10000 live_objects=0 live_bytes=0`，无检查器报告。主agent独立复验verify_run.py确认输出、统计和插桩。

本机TEMP `thesis-emit-split-20261111/float17-sanitizer/` 保留构建命令、原始/插桩IR、hash清单和日志；`thesis-float17-acceptance/`保留官方例子日志。手动编译runtime使用quote-only include路径，避免项目的float.h遮蔽系统同名头；正式CMake路径始终编译通过。

运行规则见 [floats.md](../../cpp/docs/floats.md)。本包不声称NaN载荷位文本可逆，也不开放Float集合键或整数隐式提升。
