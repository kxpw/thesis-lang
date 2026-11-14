# 工作包 2.1：能力参数

状态：**完成（2026-11-14）**。实现基线 `aaf9d02`（设计稿合入后）。

## 规则

- **碰外部世界的函数在签名里带能力。** 六个能力名 `Console` / `Fs` / `Env` / `Clock` / `Net` / `Process`
  进类型系统（`Ty::Kind::Capability`）；没有能力形参的函数是纯的，由编译器保证。
- **能力只能从形参来、只能往下传。** 不能闭包捕获、不能进容器或枚举字段、不能作为返回值——新诊断
  `T0461 CapabilityEscapes`。`println` / `fs_read` 只能在带了对应能力形参的函数里调——新诊断
  `T0462 ImpureCall`。因此闭包一定是纯的。
- **一个机器字。** 能力的运行期表示是 `ptr`：`null` 是**真的** OS 能力，非 null 是**假的**能力句柄。
  真假在**调用点**解决，所以同一个函数在 example 里拿假的、在 `thesis run` 里拿真的，行为一致。
- **`println(out, …)`。** 第一个参数是 `Console`。`console == null` 走原来的 printf 路径（字节不变），
  假 console 静默。这就是 ROADMAP §6「`println` 污染例子」的修法。

## 修复的真实缺陷

实现过程中冒出来的、值得记下来的三件事：

1. **`List<Console>` 一开始能通过。** 逃逸检查初版只查「顶层是不是能力」，而 `fake_console()` 的**返回类型**
   就是能力、必须合法。改成在类型声明层递归找容器内的能力：顶层能力合法，嵌在容器/枚举/`Fn`/`Result`
   里面才是逃逸。
2. **`__thesis_test` 被塞了 `main` 的能力实参。** `emitCFunctions` 找入口时先撞上运行器的无参包装
   `__thesis_test`，却仍按 `main` 的形参表递实参，IR 校验报「参数个数不对」。修法：只有真的落在 entry
   上才递。
3. **`IoError` 不能无条件注入。** 第一版给每个程序都合成 `IoError`：无 `pub` 的模块全导出，于是每个被
   导入的模块都带出一个 `IoError`，导入时报同名冲突；`Program::decls` 也多出源码里没有的声明，
   让按位置遍历 `decls` 的检查段错误。改成**按需注入**（扫 token，见到 `IoError` 或 `fs_read` 才注入），
   见[设计稿](../../specs/capability-design.md) §7.4。

## 验收清单（对应 ROADMAP-DETAIL §2.1 测试标准）

| 标准 | 结果 |
|---|---|
| ① 两条 example 通过 | ✅ `examples/capabilities.ths` 的 `count_lines` 两条 example 都 `ok` |
| ② 纯函数调 I/O 内建是编译错误 | ✅ `fixtures/err-impure-call.ths` → `T0462`；`fs_read` 同样拦（手工验证） |
| ③ 三条逃逸反例夹具 | ✅ `err-capability-closure.ths` / `err-capability-container.ths` / `err-capability-return.ths` → `T0461` |
| ④ 假/真行为一致 | ✅ `cpp/tests/cli.cpp` 的 `capability_fake_and_real_agree`：同一个 `count_lines`，example 里假文件 2 行、`run` 里真临时文件 3 行 |
| ⑤ `println` 污染例子的夹具通过 | ✅ `cpp/tests/typed_examples.cpp` 的 `behavior_checks`：例子里的 `R 0 1 0 0` / `END 999` 不再进输出通道 |
| ⑥ 设计稿先于实现、过 §4 两问 | ✅ 设计稿 `aaf9d02` 先合入，§6 回答 ROADMAP §4 两问 |

## 实测结果

- `ctest`（Windows / MSVC / LLVM 23）：**17/17 通过**。
- `thesis test examples`：**279 个例子通过**（新增 `examples/capabilities.ths` 两条）。
- `thesis check examples/`：全部通过。
- golden：**88 条**诊断快照重刷（新增 4 个能力夹具）；诊断码覆盖 **82/82**。
- 文档代码块：`docs_blocks` 抽 40 个 thesis 代码块全部通过。
- **emit 字节稳定**：没用能力的程序 `thesis emit` 逐字节不变——四个新运行期原语是按需声明的
  （调用点调 `runtimeFn`），不像旧内建那样无条件 `declare`。
- 单文件行数：`cpp/src/thesis` 与 `cpp/runtime` 全部 ≤1000 行。

## 本包的范围裁定

按设计稿 §7，2.1 为了能让标准①–④字面成立，自带了两处本该属于后面的最小切片：

- **最小 I/O 切片**（§7.1）：`IoError`、`fs_read`、`text_lines`、`fake_console` / `fake_fs` /
  `fake_fs_file`。2.3 / 2.4 补齐**其余**（写、追加、列目录、stdin、`fs_read_bytes`…），
  不重新定义这几个。
- **最小真能力交付**（§7.2）：`main` 形参里写能力，运行时入口按形参顺序递 `null`。
  2.2 再补「形参还有什么允许、按类型顺序交付、`Err` 的退出码」。
- **迁移是这一包的一部分**（§7.3）：`println(x)` → `println(out, x)` 的 28 处调用点已全部改完
  （`examples/`、`cpp/fixtures/`、`cpp/tests/` 内联源码、文档代码块）。

## 未在本包内完成

- **`Env` / `Clock` / `Net` / `Process` 四种能力只是占位名。** `fake_env` / `fake_clock` 能构造句柄，
  但真行为（`env_get` 的真实现、`clock_now`、网络、子进程）随 2.3 / 2.4 / 6.2 / 7.6 落地。
  `fake_env_var` 还没有实现（能力表里有，代码里没有）。
- **怎么断言一个函数写出了什么**（设计稿 §5）：假能力只是输入、读不回来，第一版靠「让函数把要写的
  内容作为返回值，由 `main` 去写」。留给 2.6 / 6.7（录制回放）。
- **假 `Fs` 的存储是运行期宿主表**，不是 thesis 的 `Map<Text, Text>`；等 2.6 / 6.7 需要「假 fs 里现在
  有什么」可观察时再换。
