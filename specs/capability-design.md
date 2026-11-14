# 能力参数：设计稿

状态：**设计稿（2.1）**。范围是「怎么让碰外部世界的函数在签名里带能力」，不是完整的 I/O 实现——
具体函数列在 ROADMAP-DETAIL §2.3（文件与流），本稿只定形状。

## 0. 要解决的问题

例子是 thesis 的卖点，而例子必须能跑、必须确定。今天 `println` 是内建，任何函数一句
`println("x")` 就把自己的输出混进例子的比较里；ROADMAP §6 把这条记为未修。更一般地：
**一个函数碰没碰外部世界，读者必须能只看签名就知道。**

## 1. 形状

碰外部世界的函数在签名里带能力参数：

```thesis-sketch
fn count_lines(fs: Fs, path: Text) -> Result<Int, IoError>
  intent "返回文件的行数；文件不存在是错误。"
  example count_lines(fake_fs_file(fake_fs(), "a.txt", "x\ny"), "a.txt") => Ok(2)
  example count_lines(fake_fs(), "missing.txt") => Err(IoError.NotFound("missing.txt"))
  otherwise → match fs_read(fs, path)
    Result.Err(e) → Err(e)
    Result.Ok(text) → Ok(len(text_lines(text)))
```

能力是**参数类型**，不是什么新语法。`Fs`、`Console`、`Env`、`Clock` 是语言认识的名字，
和 `Text`、`Path` 同级——写在形参位置上解析成能力类型，写在别处是标签不成立（§3）。

六种能力，粒度按 ROADMAP §10 第 5 条「少而粗」：

| 能力 | 管什么 | 假的怎么造 |
|---|---|---|
| `Console` | 标准输出、标准错误、标准输入 | `fake_console()`、`fake_console_input(c, "一行输入")` |
| `Fs` | 文件与目录 | `fake_fs()`、`fake_fs_file(fs, 路径, 内容)` |
| `Env` | 环境变量 | `fake_env()`、`fake_env_var(e, 名字, 值)` |
| `Clock` | 现在几点、睡眠 | `fake_clock(起始时刻)` |
| `Net` | 网络（6.2 才实现，这里只占名字） | 6.7 |
| `Process` | 子进程（7.6 才实现） | 7.6 |

`Net` 和 `Process` 的名字先占住，写出来是「还没有实现」的带码错误，而不是「不认识的名字」。

## 2. 三条规则

**规则一：能力只能从形参来。** 没有别的来源——不能从全局拿，不能从函数里凭空造一个真的。
「真的」只有运行时能给，而运行时只在 `main` 的入口处（2.2）给。

**规则二：能力只能往下传，不能逃逸。**
- 不能被闭包捕获（`Fn` 值会在函数返回之后还活着，捕获一个能力等于让能力活了更久）；
- 不能存进 `List` / `Map` / `Set`，不能作为枚举字段的负载；
- 不能作为返回值。

三条都报同一个新诊断 `T0461 CapabilityEscapes`。理由一致：能力是有作用范围的授权，把它
装进一个能活得更久的值里，授权就跟着那个值走了，而签名不再能说明谁碰得到外部世界。

**规则三：没有能力参数的函数是纯的，由编译器保证。** 这是规则一的直接推论，也是这一整包
的存在理由——纯函数的例子一定可重放。一个 I/O 内建（`fs_read`、`println`、`read_line`…）
只能在「形参表里有对应能力类型」的函数里调用，否则报 `T0462 ImpureCall`。

这条规则反过来也**检查闭包**：闭包不能捕获能力，所以闭包一定纯——`list_sort_by` 传进去的
比较函数不可能偷偷打印。

## 3. 为什么不是「效果系统」

效应（effect）是另一种同样能表达这件事的写法：`fn f() -> Int / {io}`。不选它的理由：

- 效应是**签名之外**的一行附加信息，而能力是普通的参数——读签名的人在读他已经会读的东西。
- 效应要回答「传递规则」「子类型」「合并」「谁处理」四个问题；能力参数只有「能不能捕获」一个问题。
- 效应允许「偷偷发生」，只要在签名里申报；能力参数不允许偷偷发生，因为拿不到真的能力。

代价我们接受：`fn main(out: Console)` 比 `fn main()` 长，最小的 hello world 也得带一个参数
（ROADMAP §9 第 2 条已经裁定归 `Console`）。

## 4. 实现形状（给实现看的部分）

- 类型模型加一个 `Ty::Kind::Capability`，记能力名（`Console`/`Fs`/`Env`/`Clock`/`Net`/`Process`）。
- **运行期是一个机器字**（`ptr`，和 `Collection` 一样），不是零尺寸。
- 真假编码在指针本身：`null` 是**真的** OS 能力（长生不死，引用计数为 0 时 retain/release 已经是空操作），
  非 null 是**假的**能力，握着一份假的存储。
- 假存储是**运行期宿主表**，不是 thesis 的集合（实现时按此落地）：2.1 只到「读」为止，
  假能力只是输入、读不回来（§5），所以 `runtime/capability.cpp` 用一张宿主
  `std::map<std::string, std::string>` 就够了，最省也最直白。（初稿写的是复用
  `Map<Text, Text>` 载荷；等 2.6/6.7 需要「假 fs 里现在有什么」可观察时，再把这层换成集合 ABI。）
- 新增运行期函数四个，都在 `runtime/capability.cpp`：`thesis_fake_fs_new`、
  `thesis_fake_fs_put`（假的 `Fs`）、`thesis_fs_read_raw`（`fs == null` 走真文件系统，
  否则查假表；只回报「一个 `Text` 或 `null`」加一个原因码）、`thesis_text_lines`
  （按行切分，`List<Text>` 的堆类型由发射器作为参数传进来，运行期不猜）。
  `Result` 与 `IoError` 的**布局仍然只由发射器构造**，运行期不依赖编译器内部表示。

### 为什么不是零尺寸

初稿写的是「能力在 ABI 上和 `Unit` 一样不占参数」。**这行不通**：同一个函数在 example 里
拿到假的、在 `thesis run` 里拿到真的，真假是**动态**的，零尺寸没有地方携带这个区分，只能
靠一个全局或线程局部的标志位。标志位一旦设错，`thesis run` 会静默地走假实现——标准④
（真假行为一致）就变成一句空话。一个机器字的指针把「真/假」变成值的一部分，错不了。

代价是能力成了一个普通的值，所以 §2 的「不能逃逸」必须由编译器真的执行，而不能靠
「反正它没有表示」。这条约束没有变。

### 谁分配

不需要为参数分配任何东西：实参本身就是表达式，`fake_fs_file(fake_fs(), "a.txt", "x")`
作为调用实参在**调用点**求值，句柄在那里创建，然后作为指针传进去。这一点是我核对过
`emit_functions.cpp` 的参数绑定后才写下的——形参直接绑到 SSA 实参上，不分配。

## 5. 剩下的问题

**怎么断言一个函数写出了什么。** 比如 `fs_write(fs, "a.txt", "x")` 之后，example 只能看
返回值 `Ok(())`，看不到「假 fs 里现在有 a.txt」——因为假能力只是输入，不能当输出读。
第一版的做法：**让函数把要写的内容作为返回值，由 `main` 去写。** 这条留给 2.6/6.7 再解决
（6.7 的「录制回放」是候选）。

写在这里是为了不让它变成实现之后才发现的意外。

## 6. 过 ROADMAP §4 的两问
**问一：它让六条原则里的哪一条变弱了？**

原则 1.3「类型明确，但不啰嗦」变弱了一点：`fn main(out: Console)` 比 `fn main()` 多三个词，
而且每个碰 I/O 的函数签名都变长。我们接受这个代价，因为换回来的是原则 1.2「示例即规格」变强——
例子从「不可信」变成「由编译器保证可重放」。这一条写进提交说明。

**问二：它有没有让「意图和例子进语法」这个卖点更强？**

有，而且这是本包唯一的存在理由。今天 `println` 让例子不可信；能力参数之后，
「这个函数会不会打印」由签名回答，「这个例子的输出是不是确定的」由编译器回答。
`count_lines` 那两条 example 就是证据：它们不需要造一个真的临时文件，也不需要吞掉 stdout。

## 7. 本包的范围裁定（实现时发现的两处 ROADMAP 内部矛盾）

### 7.1 2.1 必须自带最小的 I/O 切片

标准①要求 `count_lines` 的两条 example 通过，它们用到 `IoError`、`fs_read`、`text_lines`。
但 `IoError` 的定义写在 ROADMAP-DETAIL §2.3，`text_lines` 在 §2.4。**按字面执行标准①是做不到的。**

裁定：2.1 自带演示能力机制所需的最小切片——`IoError`（§2.3 的六个变体原样搬来）、
`fs_read`、`text_lines`，以及 `fake_console` / `fake_fs` / `fake_fs_file`。
2.3 / 2.4 到时补齐**其余**（写、追加、列目录、stdin、`fs_read_bytes`…），
不是重新定义这几个——它们已经在这里了。

### 7.2 2.1 必须自带真能力交付

标准②要求 `println` 变成不纯的；标准④要求同一个函数在 `thesis run` 里拿到**真的**能力。
但「运行时按类型把真能力交给 `main`」写在 §2.2。

如果只做检查器：全仓 28 处 `println` 会一起报 `T0462`，而**没有任何合法写法**能修好它们
（`main` 拿不到 `Console` 形参的实参，因为没人交付）。语言会当场不可用。

裁定：2.1 带一个最小的真能力交付——`main` 的形参里写能力，运行时在入口处传 `null`
（§4 的「null 就是真的」）。2.2 再补「形参还有什么允许、按类型顺序交付、`Err` 的退出码」。

### 7.3 迁移是这一包的一部分

`println(x)` → `println(out, x)` 是破坏性变更，28 处调用点分布在 `examples/`、`cpp/fixtures/`、
`cpp/tests/` 的内联源码、以及文档代码块里。它们**必须**与本包一起改完，否则仓里没有
一个能通过 `check` 的 `println`。这不是可选的收尾工作。

### 7.4 `IoError` 按需注入，不是无条件注入

`IoError` 的声明由解析层合成（用户自己声明了就不注入）。第一版是**无条件**注入，两个后果
在回归里现形：

1. 无 `pub` 的模块全导出，于是**每个**被导入的模块都带出一个 `IoError`，导入方报「导入的
   名字 IoError 和已有的名字冲突」。
2. `Program::decls` 是「源文件里写了什么」的忠实记录；凭空多一条声明，让按位置遍历 `decls`
   的检查读到源码里没有的声明（`unit_tests` 直接段错误）。

裁定：只有程序**真的会用到**时才注入 —— 扫 token，见到 `IoError` 或 `fs_read` 才注入。
`fs_read` 的结果类型一定要写出来（`Result<Text, IoError>`），所以「用到」必留下这两个
标识符之一。

## 8. 落地证据（标准①–⑥）

| 标准 | 证据 |
|---|---|
| ① 两条 example 通过 | `examples/capabilities.ths` 的 `count_lines` 两条 example，`thesis test examples` 报 `ok` |
| ② 纯函数调 I/O 内建是编译错误 | `cpp/fixtures/err-impure-call.ths` → `T0462` |
| ③ 三条逃逸反例夹具 | `err-capability-closure.ths` / `err-capability-container.ths` / `err-capability-return.ths` → `T0461` |
| ④ 假/真行为一致 | `cpp/tests/cli.cpp` 的 `capability_fake_and_real_agree`：同一个 `count_lines`，example 里假文件 2 行、`run` 里真临时文件 3 行 |
| ⑤ `println` 污染例子的夹具通过 | `cpp/tests/typed_examples.cpp` 的 `behavior_checks`：例子里的 `R 0 1 0 0` / `END 999` 不再进输出通道 |
| ⑥ 设计稿先于实现、过 §4 两问 | 本文件 §6；实现按 §7 的裁定落地 |

回归：`ctest` 17/17 通过；`thesis test examples` 279 条通过；golden 88 条快照重刷（新增 4 个夹具）。
没用到能力的程序 `thesis emit` 逐字节不变：四个新运行期原语是**按需声明**的
（调用点调 `runtimeFn`），不像旧内建那样无条件 `declare`。
