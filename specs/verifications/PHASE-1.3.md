# 工作包 1.3：带类型的 example

日期：2026-11-11。实现基线：工作包 1.2 提交 `3fe9308`。

## 实现与原则

ExampleSpec 统一保存原始调用、期望值与所属函数，check/test/发射器使用同一批 AST 引用和顺序。先推断实际调用的具体返回类型，再用该类型检查期望值，泛型和 impl 方法共用同一入口。类型不符报 T0455；不属于有限封闭常量表达式的期望报 T0456。错误实参、未知名字/变体、构造参数个数、不可比类型保留原诊断。

编译器验证期望是有限的值表达式：字面量、构造器、列表、顶层 const 和受支持的纯运算。Map/Set 只允许常量样本的 new/empty。禁止用户函数、闭包、I/O、集合读写、运行期名字等。整数运算按回绕处理，MIN/-1 与运行时一致；逻辑/常量 when 保持短路，但死分支也不能藏普通函数调用。

调用和期望在全局作用域检查，不读取所属函数的调用帧。imports 与 types 共用运行期名字收集器；期望使用真正全局 const，局部/循环绑定则给 T0456。函数局部与全局同名声明的统一规则仍在 1.10，本包不提前改变该语义。

原六条原则均不削弱。这一包直接兑现「例子就是规格」：测试产物对两边各求值一次，用 1.2 的按类型相等得到状态，显示文本只用于说明；函数自己的输出不再能改变比较结果。

## 独立结果通道

结果写进每次构建的独占临时目录，使用 binary 模式和字节长度帧：

```text
THESIS-EXAMPLES 1 N\n
R id status expected_bytes actual_bytes\n
<expected bytes><actual bytes>\n
...
END N\n
```

读取端检查版本、数量、连续编号、0/1 状态、长度界限、完整记录、结束记录和 EOF。Text 中的换行、Tab、引号、反斜杠与 NUL 不作为协议分隔符；显示值本身已做转义。只信任产物内的 typed status，不把两份显示文本相等当作通过。写入端检查 open/write/flush/close，未写全的报告不能静默结束。

stdout/stderr 独立保存在报告「输出」栏，按文件展示并保留原始字节。Windows 临时切换输出写入的 CRT binary 模式，随后恢复，避免重写原输出的 CRLF。零例文件仅检查编译，不执行用户 main。普通 run/build/JIT 的 main ABI 保持不变。

## 结构显示

ThesisValueType 在原四个字段后追加 print 回调。编译器生成按地址借用的 formatter：枚举名字与活动字段、Option/Result 活动分支、循环打印 List、Map/Set 原生/盒式存储均覆盖。标量集合中的 std::string 直接按原生字节格式化，不伪装成带头的 Text。Text 使用对象头的字节长度，不以码点数或 strlen 充当显示长度。

失败报告含所属函数 intent、期望及实际的具名结构值。legacy user println 路径保持既有形式；本包更新的是 example 结果显示。一般临时值/闭包/迭代器状态的完整回收仍归 1.4。

## 验收证据

- 新官方 `examples/typed_examples.ths`：9/9 通过；`examples/equality.ths`：28/28 通过。
- 新增 typed_examples CTest 目标：协议恶意/截断/重复编号/缺结束记录/额外字节/长度溢出、相同显示字符串但 status=false、NUL/换行/Tab 的长度帧、原生 writer/reader 配对、open 失败、未完成 close、类型/常量夹具、stdout 伪记录、枚举换序、具名字段错误与 intent、零例 main 不执行。
- 30 个反例的 check/test 共60份 JSON 经过 Python json.loads 实际解析，全部合法并命中预期诊断。专用 CTest 逐条检查 check/test 与 human/json/short，正例包括泛型、Unit、嵌套容器、纯运算、全局同名形参。
- 原生运行时、标量/复合集合结构格式化和引用计数回归在 clang-cl AddressSanitizer 下通过，无 ASan 报告。
- 独立 JIT typed driver：4条记录含一次故意失败，进程退出0，Unicode结果路径完整232字节，头/尾数量一致；stdout只有程序marker。证明新增7个ABI和print回调的ORC注册实际可用。另验证10万个List元素比较的既有1.2覆盖仍保留。
- README 和新 example 文档的有效代码块各自 check/test 通过；half/result 的3条旧 Err 编号已迁移为具名错误。
- **10/10 CTest 目标全部通过**：首次全跑中7个目标通过；将3处旧 Iterator 输出拒绝断言更新为新的不可比较诊断，并将新正夹具改成现有允许的形参同名场景后，原失败的 phase3/iterators/typed_examples 3个目标补跑全过（77.11秒）。其间未再改变编译器实现，原有目标与测试覆盖未删除。
- **232/232 官方 example 全部通过**（223条原有用例 + 9条新官方用例）。诊断快照目标通过，无需重刷；所有编译器源文件保持 ≤1000行，git diff --check通过。

本包验证中另发现内建同名函数的既有解析不一致（如用户 fn text），已记入 ROADMAP §6，归 1.10，不把它当作本包已修复。
