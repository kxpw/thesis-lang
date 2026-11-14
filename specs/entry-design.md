# 程序入口：设计稿（ROADMAP 2.2）

状态：**设计稿**。实现基线 `aaf9d02`（2.1 之后）。2.1 的先例是设计稿先合入再写代码，
本包沿用。

## 0. 要解决的问题（实测，不是推测）

拿现在的编译器实测三种写法：

| 写法 | 现在发生什么 |
|---|---|
| `fn main(out: Console, n: Int) -> Unit` | **后端崩溃**：`生成的 IR 没通过校验: Call parameter type does not match function signature!`——入口包装把每个形参都当成能力递了一个 `null` 指针，`Int` 形参对不上 |
| `fn main(out: Console) -> Result<Unit, AppError>` 返回 `Err(AppError.Usage)` | 退出码 **0**，stderr **空**——返回值被丢掉，退出码硬编码 0 |
| `fn main(out: Console, args: List<Text>) -> Unit` | check 通过；运行时把 `args` 当成能力递了 `null`，`len(args)` 读出垃圾 `1688780885088` |

三条都对不上 2.2 的标准②①。根因是入口包装（`Emitter::emitCFunctions`，
`cpp/src/thesis/emit_test.cpp`）**从不看形参的类型**，也**从不用 `main` 的返回值**。

## 1. 形状

```thesis-sketch
enum AppError
  Usage
  Io(cause: IoError)

fn main(out: Console, fs: Fs, args: List<Text>) -> Result<Unit, AppError>
  intent "打印参数里那个文件的行数。"
  otherwise → match list_get(args, 0)
    Option.None       → Err(AppError.Usage)
    Option.Some(path) → match count_lines(fs, path)
      Result.Err(e) → Err(AppError.Io(e))
      Result.Ok(n)  → Ok(println(out, text_from_int(n)))
```

## 2. 规则

- **`main` 的形参只有两类**：能力（`Console`/`Fs`/`Env`/`Clock`/`Net`/`Process`），或者
  `List<Text>`（至多一个，就是 `args`）。别的类型是编译错误。
- **`main` 的返回类型只有两种**：`Unit`，或者 `Result<Unit, E>`（`E` 任意）。别的类型是编译错误。
- 违反上面两条报新诊断 **`T0463 MainSignature`**，带改法。
- **交付按类型，不按位置**：「顺序随意」的落地就是逐个形参看**类型**——能力形参一律拿
  `null`（2.1 定的「`null` 就是真的 OS 能力」），`List<Text>` 形参拿真的命令行参数。
  位置无关，因为能力那一侧的实参对每个能力都是同一个值。
- **退出码**：`Unit` 或 `Ok` → 0；`Err(e)` → 把 `e` 渲染到 stderr，退出码 1；
  运行时陷阱 → 70（1.12 定的，不变）。三个数互不相同，标准③要求的就是这个。
- **只有入口函数受这套规则约束。** 库里叫 `main` 的普通函数不管（`program.entryFunction`
  才是入口，`imports.cpp:328` 设的）。

## 3. 为什么这样

**为什么校验放在类型检查层，而不是发射层兜底。** 发射层兜底只能「不崩」，给不出改法；
而这是用户最容易写错的地方（2.1 之前全仓 28 处 `println` 就印证了入口写法的影响面）。
诊断要在 `check` 阶段就说清楚「形参只能是能力或 `args: List<Text>`」。

**为什么 `args` 不含 `argv[0]`。** ROADMAP 的例子里 `list_get(args, 0)` 拿的是**用户给的**
第一个参数（要读的文件），不是程序名。程序名不是这个程序的输入。

**为什么用 `i32 @main(i32, ptr)` 而不是别的取参办法。** 这是 C 标准里唯一跨平台正确的
方式。另一条路（`__argc`/`__argv`，或宿主 API 反查命令行）在 Windows 能用，
在 Linux/macOS 就得各写一套、还和 CRT 的参数切分规则有细微出入。代价是 JIT 的
`int()入口` 约定（`jit.cpp`）和一条单测断言要跟着改——那是测试性的路径，改得起。

## 4. 实现形状（给实现看的部分）

- **入口包装**（`emit_test.cpp` 的 `emitCFunctions`）：
  - C 入口从 `i32 @main()` 改成 `i32 @main(i32 %argc, ptr %argv)`。
  - 逐个形参看类型：能力 → `ConstantPointerNull`；`List<Text>` → 调
    `thesis_args_list(listHeapType(Text), %argc, %argv)`。
  - 返回值：LLVM 返回类型是 `void` → `ret i32 0`。是 `Result<Unit, E>` →
    `extractvalue 0`（tag，`i8`，1 = Ok、0 = Err）分支：`Ok` → `ret i32 0`；
    `Err` → 取第 2 个位置（`err` 负载）的地址，调
    `thesis_print_value_stderr(valueDescriptor(E), 那个地址)`，释放返回值，
    `ret i32 1`。
  - `__thesis_test` 作目标时（`thesis test`）保持 `ret i32 0`：例子过没过由报告文件说，
    不由退出码说。用户 `main` 在那种情况下根本不被调用。
- **值渲染不新写**：复用 `Emitter::valuePrinterFor`（`emit_format.cpp:29`）——它已经递归处理
  带负载的枚举和嵌套枚举，`AppError.Io(IoError.NotFound("x"))` 正是它的输出形状。
  发射器只负责把 `E` 的 `ThesisValueType` 描述符地址递过去。
- **运行期新增两个函数**（`runtime/capability.cpp`，接口冻结在 `runtime/capability.h`）：
  - `thesis_args_list(heap_type, argc, argv)`：argv → `List<Text>`（UTF-8），不含 `argv[0]`。
  - `thesis_print_value_stderr(type, value)`：建一个 sink，调 `type->print`，把结果 + 换行
    写 stderr。`print` 为空时写一行兼容提示。
- **`thesis run` 转发程序参数**：`cmdRun`（`cli.cpp:370`）现在只取 `args[0]` 并且
  `inheritProcess(exe, {})` 传空参数——标准①跑不起来。改成 `thesis run <文件> [程序参数…]`，
  文件之后的位置参数原样转发。
- **JIT 契约**：`jit.cpp` 里 `@main` 的 `arg_size() != 0` 检查和 `MainFn = int (*)()`
  跟着改成 `(i32, ptr)`，测试路径用 `(0, null)` 调用。
- **单测断言**：`unit.cpp:2260` 钉的 `define i32 @main()` 改成新签名。

## 5. 过 ROADMAP §4 的两问

**问一：它让六条原则里的哪一条变弱了？**

没有变弱，但把 2.1 的代价坐实了：入口签名现在更长（`fn main(out: Console, fs: Fs, args: List<Text>)`）。
换回来的是原则 1.2「示例即规格」——一个程序能碰什么、失败的形状是什么，全写在
`main` 的签名里。「意图和例子进语法」这条线从函数级延伸到了程序级。

**问二：它有没有让「意图和例子进语法」这个卖点更强？**

有。2.1 让**函数**的可重放性由签名回答；2.2 让**程序**的外部接口（能碰什么、怎么失败、
退出码给谁看）也由签名回答。`AppError.Usage` / `AppError.Io(IoError.NotFound("x"))`
直接进 stderr，就是「错误是值、值是规格的一部分」落到进程边界上的样子。

## 6. 范围裁定

- **2.2 只做 `args`，不做别的 I/O。** `Env`/`Clock` 的真交付仍随 2.3/2.4。
- **`thesis run` 的参数转发是这一包的一部分**：没有它，标准①（给存在的文件输出行数）
  没法测。约定 `thesis run <文件> [程序参数…]`。
- **`thesis build` 出来的可执行文件不受影响**：它本来就是普通的 C 入口，参数由用户自己给。
- **待定 ⚠**：程序参数里以 `--` 开头的位置参数会被 `stripFlags` 当成 `thesis` 自己的选项
  拦下。第一版接受这个限制（`thesis run f.ths -- --weird` 之类留给需要时再定）。
