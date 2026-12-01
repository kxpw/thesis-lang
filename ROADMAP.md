# thesis 路线图

> 2026-11-11 定稿，同日按提交 `dd805d9` 的实测状态重写成完整版，并把终点延伸到「通用语言」（阶段 6–9、§1.2、§10）。
> **2026-11-19 按阶段 5 全部合入后的主分支（`50643e6`）重写 §1.1**，并同步 §5、§9、§10 里过时的现状；
> 各阶段状态列与 [ROADMAP-DETAIL.md](ROADMAP-DETAIL.md) 的快照数字一并更新。
> 这份文件回答四件事：**这门语言要去哪、先从哪打、现在在哪、每一步怎么算做完。**
>
> 它和其他文档的关系：[LANGUAGE.md](LANGUAGE.md) 说语言是什么，[design-rulings.md](design-rulings.md)
> 说每条取舍的证据，这份说**顺序**。三者冲突时，§2 的裁决表以本文件为准——
> 被它取代的旧结论列在 §2.1，相应文档在工作包 1.13 统一改写。
>
> [INTERPRETER.md](INTERPRETER.md) §5 的「下一步」清单是早期的实现待办，已被这份取代（1.13 里删掉它）。
>
> 每个工作包**写出来长什么样、怎么算做完**（语法与测试标准）在 [ROADMAP-DETAIL.md](ROADMAP-DETAIL.md)；
> 那份文件为了写出语法新做了十个决定，列在它的 §11。
>
> 编号约定：阶段 N 的第 M 个工作包写作 **N.M**。代码注释和测试里的「阶段 0 第 2 项」就是 0.2。

---

## 0. 一条规矩

**进度只看阶段出口，不看特性数量。** 每个阶段有一条可以跑出来的验收条件；
出口不过，不进下一阶段，也不提前做后面阶段的特性。

这条规矩针对的是这份仓库已经发生过的事：泛型、trait、迭代器、八种集合在三天里进来，
而 `Result` 和 `example`——这门语言的两个卖点——从 v0.1 起就没有补实（§6）。

---

## 1. 定位

- **终点**：与 Python、Go、Node 同场的通用语言。「通用」的判据见 §1.2。
- **战场的顺序**（每一个都要先赢再开下一个）：
  1. 命令行工具和数据处理脚本，**由 AI 写函数体、人审 `intent` 和 `example`**（阶段 2–3）；
  2. 网络服务——Go 和 Node 的地盘（阶段 6）；
  3. 脚本、自动化与数据——Python 的地盘（阶段 7）；
  4. 浏览器、边缘和被别的语言嵌入——靠 WebAssembly（阶段 8）。
- **永久不进入**：内核、驱动、没有运行时的嵌入式（Rust 和 C 的地盘）。「通用」不等于「什么都能写」——
  Python 也写不了内核。自动回收、没有引用是这门语言的地基，不为这个场景松动。

为什么从这里打：四门对手语言都是先在一个场景里赢，再扩成通用语言的。thesis 手里唯一别人没有的东西是
「意图和例子进语法」，而它恰好同时服务两个读者：

| 读者 | 得到什么 |
|---|---|
| 模型 | `intent` 是写在代码里的需求，`example` 是现成的验收；诊断码、JSON、`explain` 构成自动的反馈回路 |
| 人 | 不读函数体，只看 `intent` 和 `example` 就能判断「这是不是我要的」 |

分工因此是固定的：**人写或审意图和例子，模型写函数体。** 三样都出自模型时，它们可以互相一致、却都不是用户要的。

这个卖点现在有两个缺口，分别是阶段 1 和阶段 3 的主题：例子靠不住（比较的是打印文本），
以及模型没见过这门语言（所以语言必须小、写法唯一、报错里直接给改法）。

### 1.1 现在在哪（阶段 7 合入后，2026-11-24 复核）

| 方面 | 状态 |
|---|---|
| 能跑的语言 | `fn` / `intent` / `example` / `let` / `const` / `when` / `match`（枚举、`Option`、`Result`，可嵌套）/ 循环（整数区间、列表遍历、`for k, v in m`）/ 闭包 / 泛型函数与泛型枚举 / 模块与包（本地路径 + git 依赖） / `List`、`Map`、`Set` / `text_*`、`Bytes`、`Path` / `Float`、记录与递归类型 / `trait` 与 `impl` / `extern fn` 与 `Foreign` / 数值 `Decimal`、`BigInt`、`FloatArray` / 能力参数（`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`；`Net` 6.2 起可用，阻塞 IPv4 TCP）/ `spawn` / `join` / `join_until` / 有界 `channel` / `enum … derive Eq, Show` / 单文件脚本 `#!dep` / 正则三内建（自写线性引擎）/ HTTP 客户端与服务端（明文与 `https`，服务端含 `http_serve_tls`）/ gzip、zstd、SHA-256、AEAD 与 Argon2id 内建 |
| `Result` | 两支各有带类型的位置：成功支任意类型，失败支必须是 enum、可带字段；只能 `match`，没有 `?` |
| 内存 | `Text`、列表缓冲、闭包环境、集合句柄引用计数；2.10 的最后使用转移已接进发射器，`list_append(acc, …)` 不再整表拷贝（**0.00 次/追加**，验收按拷贝次数）。1.8 的值语义让集合不能包含自己，语言层没有别名环；`Text`/列表/聚合字段/闭包环境/临时值的按类型释放由 1.4 接管 |
| 工具 | `check` / `test` / `run`（进程内 JIT，不启链接器）/ `build` / `format` / `codes` / `explain` / `cache` / `workbench` / `example add` / 包工具 `add`、`fetch`、`api-diff`、`docs`、`audit` / 脚本 `scripts` / 独立 `thesis-lsp`；**105 条诊断码**，三种渲染 |
| 测试 | **85 个 CTest 测试**（`CMakeLists.txt` 的 `add_test` 计数；本轮未重跑全量）；**60 个示例文件、1880 条 example 全过**（`thesis.exe test ../examples`，2026-11-28 实测；新增 2 条 Json 派生示例）；回归语料 47 份 `ctest -R corpus` 编译；文档代码块与 `thesis docs` 的生成一致性另有测试 |
| 平台 | 本机只有 **Windows**（2.7 已把 `build.cmd` 的写死路径换成 `vswhere` / `.llvm\*` / `llvm-config` 发现，并新增 `cpp/build.sh`）；CI 有 `windows.yml` 与三平台 `automation.yml`，**ubuntu / macOS 两格本机没跑过**，靠 CI 验 |
| 性能 | `thesis run` **75–88 ms**（JIT，基线 3.96 s，约 45–50×）；5.3 把 8 个基准与 Go / Python 并排，已知差距是 `map_set` 比 Python 慢 2.76× |
| 写不了的程序 | 剩余缺口集中在 [LANGUAGE.md](LANGUAGE.md) §3.5.16：独立 `namespace`、`match` 分支条件、远程 registry 与版本求解、JIT 的 IPC 边界；网络一侧还有 HTTP/2、代理/重定向/自动解压、mTLS、epoll/kqueue 的平台验证；安装与单文件发行（2.8 的 `thesis new` 与发行包）仍未开始 |
| 规格 | [LANGUAGE.md](LANGUAGE.md) 已覆盖泛型、记录、`Float`、trait、能力参数、`extern`、数值与脚本；关键字与保留字以 [specs/reserved-words.md](specs/reserved-words.md) 为准（**30** 个真关键字 + 14 个外来写法 + 3 个保留） |
| CI | **有**：`windows.yml`（缓存并校验 LLVM 23.1.5，构建 + 全量测试）与 `automation.yml`（同一份 `tools/build.ths` 在三个平台各跑一遍）——后者只有 Windows 格在本机验过 |
| 许可证 | **MIT**（[LICENSE](LICENSE)）。1.0 工作包已把它放进仓库根目录 |

### 1.2 「通用语言」怎么算到了

五条判据，全部可以检查。数字是目标，不是预测。

| # | 判据 | 怎么检查 |
|---|---|---|
| 1 | **广度** | 命令行与自动化、网络服务、数据处理这三个互不相干的领域里，各有至少一个**作者之外的人**在生产里用的项目 |
| 2 | **自足** | 编译器、包管理器、注册表服务端、语言服务器这四样里，至少两样是用 thesis 自己写的 |
| 3 | **生态** | 一张 20 项的日常清单（HTTP 客户端与服务端、JSON、数据库驱动、时间、日志、命令行解析、压缩、加密、正则、模板……）每一项都有在维护的包 |
| 4 | **稳定** | 1.0 之后两年内写的代码，不改一行能用当时最新的编译器编译 |
| 5 | **不依赖作者** | 作者离开三个月，项目照常发版、照常修安全问题 |

第 2 条是对「通用」最硬的检验：一门只能写玩具的语言写不出自己的工具链。
第 5 条是最容易被忽略的：前四条都可以由一个人硬撑出来，第五条不行。

### 1.3 时间上的参照

| 语言 | 从动手到 1.0 | 当时背后有什么 |
|---|---|---|
| Python | 1989 年底 → 1994 年初 | 一个人起步，研究所支持 |
| Go | 2007 → 2012 | Google 的全职团队 |
| Rust | 2006 → 2015 | 个人项目起步，2009 年起 Mozilla 资助 |

到 1.0 是 4 到 9 年，到「通用」还要再加几年，而且除了早年的 Python 都有全职团队。
thesis 现在是一个人加 AI。所以这份路线图**不写日期**，只写顺序和出口；并且把话说在前面：

- **阶段 0–3 一个人做得完。** 它们的产物是一个数字（阶段 3 的出口）。
- **阶段 4 起，每个阶段都以「多了几个人」为前提。** 那个数字就是找人的筹码；没有它，后面的阶段不该开工。
- AI 写代码能压缩的是「写」的时间，压缩不了「有外人在生产里用了一年」这种只能等的时间。

### 1.4 卖点怎么随规模长大

「意图和例子进语法」不能只停在函数这一层，否则生态一大它就被淹没了。它在三个尺度上各有一个落点：

| 尺度 | 落点 | 在哪做 |
|---|---|---|
| 函数 | `intent` 是需求，`example` 是验收，签名上的能力参数说明它能碰什么 | 阶段 1–2 |
| 包 | 注册表的包页面就是它导出函数的 `intent` 和 `example`；**新版本跑不过旧版本的 example 就是破坏性变更**，由工具判定而不是由作者自觉；一个依赖能碰什么（文件、网络）从它的签名汇总出来 | 4.2、5.5 |
| 生态 | 人和模型都按「意图」找包、用「例子」验包；审一个依赖不用读它的源码 | 阶段 6 之后 |

中间那一行是别的语言给不了的：语义化版本在别处靠约定，在这里可以靠例子**算出来**。

---

## 2. 裁决

| 问题 | 决定 | 理由 | 落在 |
|---|---|---|---|
| `?` 的去留 | 删除。失败的传播写成 `match` 里的一支 | 它藏控制流，而且是「同一件事的第二种写法」；回到 [design-rulings.md](design-rulings.md) §1 最初的否决。代价见 §2.2 | **已做** |
| `Result` 的错误类型 | 必须是 enum（`T0402`） | 原则 04：错误是具名类型 | **已做** |
| 集合的别名语义 | 改成值语义 + 写时复制；只有声明它的 `let` 名字能改它，形参、闭包捕获、`const` 绑定的集合只读 | 让「没有别名 ⇒ 计数就是权威」和「闭包捕获是快照」真的成立；值不能包含自己，所以计数环从此不可能出现 | **已做**（1.8） |
| 修改操作的位置 | 只能出现在语句位置，不能出现在 `when` 的条件或结果里 | 「表的每一行可以单独读」要求行与行之间没有隐藏状态 | **已做**（1.8）：更新只能作赋值右侧、绑定初值或分支值，否则 `T0459` |
| 泛型函数、泛型枚举 | 保留 | `Result` / `Option` / 集合都要建在它上面 | — |
| trait | ~~冻结到阶段 4~~ **已解冻（4.3）**：写进规格、范围重审完毕、报错已是中文 | 通用语言需要它，但现在没有核心特性依赖它 | 4.3 |
| `map` / `filter` / `fold` 等迭代器组合子 | 删除 | 「推进状态用循环」已经是答案，这是第二种写法 | **已做**（1.9） |
| 集合种类 | 只留 `List`、`Map`、`Set` | 其余等语言能自己写库时再回来 | **已做**（1.8） |
| 标准 API 的 fallback 参数 | 去掉，统一返回 `Option` | 哨兵值正是「错误是值」要消灭的东西 | **已做**（1.9） |
| `None` 的写法 | 表达式里只留 `None`；`none` / `None()` / `Option.None` 报错并给出改法；`match` 的模式里仍写全名 `Option.None` | 同一件事的第二种写法会让人以为它们有区别；模式位置是变体位置，不是表达式 | **已做**（1.10） |
| 返回类型 | 必填，不返回值也要写 `-> Unit` | 漏写时读者分不清「没有结果」和「忘了写」，而后者会让错误推到调用点 | **已做**（1.10） |
| 别的语言的习惯写法 | `if` / `return` / `null` / `try` 等进关键字表，各给一句本语言的替代；`extern`、`spawn`、`derive` 先预留后转正（4.1 / 6.1 / 6.4），`select` / `type` / `where` 仍在预留 | 模型和人都会按习惯写；报错要能照着改，而且不能是「看不懂的 token」 | **已做**（1.10） |
| I/O | 显式能力参数 | 同时回答「有 I/O 的函数怎么写 `example`」 | 2.1 |
| 包注册表 | 做 | 要竞争就必须有 | 4.2 |
| 与 Python 互通 | **不做**（2026-11-11 裁决）。不进语言，也不进标准库 | 它会把 Python 的环境问题一起带进来，而那正是这门语言要替用户免掉的 | — |
| 内存模型与并发 | 机制不换，仍是引用计数；计数分「线程本地」和「共享」两条路，值跨任务时才转成共享 | 单线程程序不为并发付费；值语义下任务之间没有共享的可变状态，不需要锁。见 §2.3 | 1.4、1.8、4.4、6.3 |
| 宏、继承、追踪式 GC、方法链 | 不做 | 宏让「读一遍能懂」不成立；方法链是调用的第二种写法。没有宏的代价（序列化怎么办）见 §10 | — |
| 自举 | 1.0 之前不做；之后是「通用」的判据之一（§1.2 第 2 条） | 1.0 之前它对任何出口都没有帮助；之后它是最硬的自证 | 9.2 |

### 2.1 被这张表取代的旧结论

| 位置 | 旧结论 | 现在 |
|---|---|---|
| [memory-design.md](memory-design.md) §5 | 值语义（方案 B）已否决；`boolean_values()` 证明别名共享是既定语义 | 推翻。那条样例要改。回收仍用引用计数，这一点不变 |
| [memory-design.md](memory-design.md) §0 | 没有引用 ⇒ 没有别名 | 论证在当前实现下不成立（集合就是共享可变引用）；改成值语义之后才成立 |
| [memory-design.md](memory-design.md) §3.5、§4 第 1 条 | 图自环会让计数永不归零 | 与运行时不符：图是 `std::map<Value, Set>`，自环只是集合里的一个值，不构成句柄环。1.13 里更正 |
| [design-rulings.md](design-rulings.md) §1 | 「不引入任何隐式向上传播的语法」，后被 `?` 整体取代 | 恢复最初的否决：删除 `?`。该节开头那段「此实现取代本节结论」的说明作废 |
| [design-rulings.md](design-rulings.md) §2、§7 第 9 条 | 保持不做用户定义泛型 | 泛型已经存在并保留；§3 里「无 trait、无单态化」的编译速度优势不再成立，性能预算要重定（2.9） |
| [design-rulings.md](design-rulings.md) §6 | 把「不做包注册表」写进非目标 | 推翻 |
| [design-rulings.md](design-rulings.md) §7 第 10 条 | 先明确「不做 async，也不做线程」 | 推迟到 4.4 再定，硬约束见那里 |
| [LANGUAGE.md](LANGUAGE.md) §9 第 3 条 | 「目前要求例子是纯的」 | 由能力参数取代（2.1）。§9 第 3 条已按此改写：例子传假能力，无能力形参的函数由编译器保证是纯的 |
| [cpp/docs/collections.md](cpp/docs/collections.md) | 集合是可变的引用语义，赋值、传参共享同一个对象 | 推翻 |
| `codes.h` 的 `T0402` | 「Result 的两个分支没法用同一种表示」 | 那条规则已不存在；这个码改成了「错误类型不是具名类型」。**含义变了**，见 §9 |

### 2.2 删掉 `?` 的代价，以及顺序

`when` 只看 `Bool`，拆不开一个 `Result`；**顶替 `?` 的是 `match`，不是 `when`**。
所以顺序是硬的：先让 `Result` 能 `match`，再删 `?`——反过来做，`Result` 会有一段时间完全没有出口。
（两步都已完成。）

代价是连续几步都可能失败时，`match` 会一层套一层：

```text
otherwise → match parse(a)
  Result.Err(e) → Err(e)
  Result.Ok(x)  → match parse(b)
    Result.Err(e2) → Err(e2)
    Result.Ok(y)   → Ok(x + y)
```

这是有意接受的：每一个失败出口都写在表里，读的人不用在表达式里找问号。
两层以上就该把后半段抽成一个函数——那个函数有自己的 `intent` 和 `example`，正好是原则 01、02 想要的形状。
阶段 1 的出口里因此有一条实测：写一个三步都可能失败的函数，看它读起来能不能接受；
不能接受时，答案是改进 `match` 或抽函数的写法，**不是把 `?` 请回来**。

### 2.3 内存模型怎么为多线程留路

> 这一节是摘要。完整设计——主流语言的做法对照、对象头与类型表、写时复制、值怎么跨任务、任务与调度、取消、资源、
> 例子的确定性、代价、九步落地顺序——在 [concurrency-memory-design.md](concurrency-memory-design.md)。

结论：**不换机制，仍然是引用计数；把计数分成两条路，值跨任务的那一刻才从便宜的那条换到贵的那条。**
并发本身在 4.4 才设计、6.1 才落地；这一节定的是**现在**要守住什么，免得到时候改不动。

thesis 适合这条路，靠的是三个性质（第二个要等 1.8）：

- **没有引用，集合是值** ⇒ 两个任务不可能改同一块内存。数据竞争在语言层面不存在，语言里不需要锁。
- **值不能包含自己** ⇒ 没有环 ⇒ 不需要环检测器，也就没有全局停顿。延迟是确定的。
- **顶层只有 `const`** ⇒ 没有全局可变状态。

三种做法：

| 做法 | 谁在用 | 代价 | 结论 |
|---|---|---|---|
| 所有计数都用原子操作 | Swift、Rust 的 `Arc` | 单线程程序也要付原子操作的钱；多核读同一个对象时争用同一条缓存行 | 不选 |
| 每个任务一个堆，跨任务一律深拷贝 | Erlang | 传大对象很贵，内存翻倍 | 不选（但小对象可以这么做，见下） |
| 计数带一个「共享」状态，跨任务时才标记 | Lean 4、Koka | 跨任务时要沿着对象走一遍；共享对象不能原地修改 | **选它** |

设计：

1. **计数有三种状态。** `refs > 0`：线程本地，普通加减。`refs < 0`：共享，原子加减。`refs == 0`：永久（字面量、冻结的数据），不计。
   快路径只比现在多一次符号判断，没有并发的程序不执行任何原子操作。
2. **跨任务的口子只有三个**：启动任务时传进去的值、通道里发送的值、任务的结果。值过口子时，运行时沿着它走一遍，
   把经过的对象标成共享。足够小的值可以直接拷一份，留在线程本地。
3. **共享对象永不原地修改。** 写时复制的判据是 `refs == 1`；共享对象的计数是负数，永远不满足，所以写它一定先拷出一份线程本地的。
   这一条让「读共享数据不用锁」无条件成立。
4. **可变状态只有一个主人。** 多个任务要共用的可变状态（缓存、计数器、连接池）由一个任务持有，别的任务通过通道请求它。
5. **分配器按线程分池**，用现成的（mimalloc 就是为这种运行时设计的），不自己写。运行时里只有一处 `malloc`，换起来便宜。

已知代价和对策：

- 值过口子时有一次与对象图大小成正比的标记。对策：小值拷贝；大的不可变数据标一次之后传递只是加一。
- 被很多任务同时读的热数据（配置、路由表）会在原子计数上争用。对策：只读的传参不动计数（借用）；
  进程级的数据在启动后**冻结成永久**，之后读它零成本。
- 一次释放一个很大的结构会让那个线程停顿。对策：释放改成迭代、分批，不递归。

现在就要守住的约束：

| 约束 | 现状 | 落在 |
|---|---|---|
| 所有计数对象用同一种对象头，`refs` 在同一个偏移；每种类型由编译器生成一份「怎么走到它的子对象」的胶水——现在用于释放，以后同一份用于标共享 | **1.4已做**：所有canonical对象统一8字节refs/type头，值visit与heap visit/drop分离，共用只读类型表 | 1.4 |
| 「永久」的编码从 `-1` 换成 `0`，把负数留给「共享」 | **1.4已做**：字面量与永久空List为refs0；负数保留共享编码，当前单线程fail-fast | 1.4 |
| 计数的加减只经过运行时的一组入口，发射器不内联计数逻辑 | **1.4已做**：统一retain/release/is_unique；类型专用visit不自行改计数，归零后队列迭代释放 | 1.4 |
| 运行时没有全局可变状态 | 成立：集合的全局 `registry` 已删除 | **已做**（1.8） |
| 「是不是唯一持有者」的判断只在运行时一处 | 成立：写时复制只经 `thesis_is_unique` | **已做**（1.8） |
| 语言不暴露对象的身份和地址（没有指针相等） | 成立 | 写进 1.13 |
| 不加全局可变变量 | 成立 | 写进 1.13 |
| 没有用户可见的析构；文件、连接的关闭不绑在计数归零上 | 成立：资源（`Listener`/`Connection`、`FileReader`/`FileWriter`）按求值作用域关闭，与计数无关 | 2.1 |

最后一条的理由：一旦关闭资源依赖「计数什么时候归零」，释放时机就成了程序可观察的行为，运行时就不能再推迟、分批或换线程释放。

---

## 3. 阶段

总览。规模是相对量：**小** = 一处落点，**中** = 类型层和发射层都要动，**大** = 改变一类值的语义或新增一个子系统。3.x–7.x 每个工作包的**逐条状态、证据与缺口**汇总在 [specs/STATUS.md](specs/STATUS.md)。

| 阶段 | 主题 | 出口 | 状态 |
|---|---|---|---|
| 0 | 止血 | 审计里的崩溃和悬垂全部变成正确结果或带码的诊断 | 4/5 完成 |
| 1 | 兑现核心 | 六条原则在编译器里都成立；规格与实现一致 | **14/14 完成（1.0–1.13），阶段 1 出口已过** |
| 2 | 第一个真实程序 | 三个 300 行以上的命令行工具，三个平台 | **完成（2026-11-29）**。2.1–2.11 全部有状态（2.7、2.8 于本轮补齐）；出口的三个工具 [tools/lines.ths](tools/lines.ths) 355 行 / [examples/json_tool.ths](examples/json_tool.ths) 451 行 / [examples/csv_tool.ths](examples/csv_tool.ths) 516 行，全部 ≥300 行，**三个平台都由 CTest `tool_lines` / `tool_json_tool` / `tool_csv_tool` 跑过**（Windows 本地、Ubuntu CI 76/76、macOS CI）。**出口已过** |
| 3 | 验证卖点 | 公开一个对照数字；不更好就回头 | **已开工：5/6 完成（3.1–3.5）；3.6 未开始。3.3 代码完成但出口需人工（见 §7）；3.5 的「跑真模型」需要 API key，没有跑。**出口未过**（核心句「公开一个数字」还差 3.6）** |
| 4 | 生态 | 外人发布了一个包 | **已开工：5/6 完成（4.1–4.5，4.4 为设计稿）；4.6 部分（`-g` 已落地，lldb 断点与变量已验收，缺 VS）。出口未过**（出口是「有外人用它写出并发布了一个包」，需要外部用户） |
| 5 | 1.0 | 规格冻结，兼容承诺 | **完成（2026-11-29），出口已过**。① 阶段 2 的三个工具不改一行地通过 1.0 的编译器：`lines.ths` 355 行、`json_tool.ths` 451 行、`csv_tool.ths` 516 行，CTest `tool_*` 在 Windows / Ubuntu / macOS 全绿；② 规格里没有未实现的写法（`LANGUAGE.md` §3.5.16 只列「还没做」，六条各自带诊断码）；③ §10 十二条各有决定（[freeze-decisions.md](specs/freeze-decisions.md) §1–§12）。版本 `1.0.0`（`project(VERSION)`），[CHANGELOG.md](CHANGELOG.md) 按 [compatibility.md](specs/compatibility.md) §6 建立；兼容条文自此生效。[验收](specs/verifications/PHASE-5.6.md) |
| 6 | 第二个战场：网络服务 | 注册表服务端用 thesis 写，连续运行 90 天内存走平 | **已开工：5/8 完成（6.2、6.4、6.5、6.7、6.8）+ 3 部分（6.1、6.3、6.6）；出口未过**（注册表服务端未写，90 天外部运行无法在本机验证） |
| 7 | 第三个战场：脚本与数据 | 从零到跑起来不慢于 Python；有人用它换掉了现有脚本 | **工作包全部完成：6/6（7.1–7.6）；出口未过**。7.1 秒开（`thesis run` 75–88 ms，基线 3.96 s）、7.2 单文件脚本、7.3 交互（43.5 ms）、7.4 数值、7.5 表格数据（1 GB vs Python 2.72×）、7.6 自动化（`tools/build.ths` 真跑通，Windows）。**出口要的两件事都还没满足**：①「没装过 thesis 的人从零到跑出结果不比 Python 长」需要外部人实测；②「有作者之外的人用它换掉了一个在用的脚本」需要外部用户。另外 7.5 的 Parquet/Arrow 未实现（本机无 Arrow，且 4.1 白名单装不下 `ArrowArray`） |
| 8 | 平台广度 | 同一份程序不改一行跑在三个桌面平台和 WebAssembly 上 | 未开始 |
| 9 | 可持续 | §1.2 的五条判据全部成立 | 未开始 |

阶段 0–5 是「做出一门能用的语言」，6–8 是「一个战场一个战场地扩」，9 是「让它不依赖任何一个人」。
6、7、8 之间没有硬依赖，谁先做取决于阶段 3 的基准和阶段 4 来的人最想要什么；这里的顺序是默认值。

### 阶段 0：止血

| # | 工作包 | 状态 |
|---|---|---|
| 0.1 | 冻结新特性；尚未合入的东西按 §2 过一遍再合 | **未完**。`text_*` 已原样提交（`00089f7`），其中 `text_to_int(文本, fallback)` 是哨兵风格，归 1.9 一起改（1.9 已改为 `text_to_int(s) -> Option<Int>`） |
| 0.2 | 内存安全：闭包环境上堆；所有能装句柄的位置补 retain | **完成**。样例 [examples/escape.ths](examples/escape.ths)。环境本身的释放归 1.4 |
| 0.3 | `check` 与 `test` 用同一套规则；后端校验失败视为前端漏检 | **完成** |
| 0.4 | 所有诊断有码；`--error-format=json` 对每条诊断都输出 JSON | **完成**。新增 `T0451`/`T0452`（`T0453`/`T0454` 后来在 1.11 删除）；只剩「读不了文件」这类环境错误不带码 |
| 0.5 | 把 §6 的探针收进回归测试 | **部分**。`cpp/fixtures/phase0/`、`phase1/` 共 111 个夹具；原 list/result 相等拒例已保留为正例，1.2 新增 22 个规则反例，1.3 新增 30 个反例与 3 个正夹具，1.4 新增 2 个内存正夹具，1.5 新增 6 个字段反例，1.6 新增 3 个有限基底反例与 2 个递归正夹具（并迁移原合法递归拒例），1.7 新增 11 个浮点反例，1.8 新增 20 个集合语义反例并改写 4 个旧集合期望；§6 的条目已随 1.10–1.13 各自的工作包修完并补夹具 |

**出口**：返回闭包的程序结果正确；§6 里的崩溃和悬垂全部变成带码的诊断或正确结果。——**已过**（§6 的状态列）。

### 阶段 1：兑现核心

顺序就是建议的执行顺序。

| # | 工作包 | 内容 | 依赖 | 规模 | 状态 |
|---|---|---|---|---|---|
| 1.0 | 拆文件 + 最小 CI + 许可证 | `types.cpp`（2216 行）、`emit.cpp`（2502 行）按特性拆开；GitHub Actions 上跑 Windows 构建 + `ctest` + `thesis test examples`；根目录加 LICENSE（§9 第 8 条） | — | 中 | **本地完成（2026-11-11），待远端 CI 验收**。全部源文件 ≤1000 行；29 份 example 的 emit 原始字节不变；9/9 CTest、195/195 example 通过；MIT LICENSE、Windows workflow、主分支徽章已加，actionlint 通过。[证据](specs/verifications/PHASE-1.0.md) |
| 1.1 | `Result` 重做 | 任意负载、`match`、`E` 具名、半成品报 `T0403` | — | 中 | **完成**（`dd805d9`）。没做：与用户泛型枚举统一实现（可无限期推迟，效果已等价） |
| 1.2 | 结构相等 | 带字段的变体、列表、`Option`、`Result` 的 `==` 比内容；闭包和不可比的类型明确拒绝 | 1.0 | 中 | **完成（2026-11-11）**。活动字段/分支、List、Map/Set 及复合键值按内容比较；闭包与未知类型在前端拒绝。9/9 CTest、223/223 example、22 个反例三种格式的 check/test、十万元素 AOT/JIT 压力、原生 ASan 全过。现有可比类型已覆盖，Float 与递归类型分别在 1.7/1.6 接入。[证据](specs/verifications/PHASE-1.2.md) |
| 1.3 | `example` 带类型比较 | 期望值按返回类型检查（不符是编译错误）；用 1.2 的相等在程序里比，不比 stdout；变体打印名字；失败时带出 `intent` | 1.2 | 中 | **完成（2026-11-11）**。T0455/T0456、闭合期望值、产物内 typed equality、独立长度帧结果文件、具名结构显示及 intent 失败报告已落地。10/10 CTest、232/232 example、30 个反例三种格式的 check/test、60 份 JSON 实际解析、协议损坏/输出伪造/枚举换序、ASan 和 JIT 通道验证通过。[证据](specs/verifications/PHASE-1.3.md) |
| 1.4 | 按类型释放 | `Result`/`Option`/枚举/闭包环境被丢弃时释放里面的 `Text`、列表、句柄；临时 `Text` 的释放；长循环 RSS 走平的压力样例。同时按 §2.3 统一对象头和计数入口、把「永久」的编码换成 `0`、生成类型表（[设计](concurrency-memory-design.md) §5.2，第 1 步） | 1.0 | 中 | **完成（2026-11-11）**。统一8字节头/0永久/只读heap表/迭代释放，完整TempId与typed ScopeFrame；Text/List/聚合/闭包/Iterator/临时值纳管。12个CTest全过，232例逐例leak且普通输出字节不变；百万轮5m分配/500采样RSS在前1%后平坦，ASan/UBSan、十万深链、JIT15例、十万元素2.59秒及标量IR指标通过。[证据](specs/verifications/PHASE-1.4.md) |
| 1.5 | 记录类型 | 只有一个变体的枚举允许 `u.field`，不加新关键字 | — | 小 | **完成（2026-11-12）**。12 项 CTest、112 条单测通过；新增 10 个记录例子均通过内存检查，6 个反例覆盖 36 项诊断矩阵。[验收记录](specs/verifications/PHASE-1.5.md) |
| 1.6 | 递归类型 | 递归字段自动装箱并计数 | 1.4 | 中 | **完成（2026-11-12）**。具体枚举依赖分析、有限构造基底与 T0457、递归字段自动装盒已落地；12 个 CTest、119 条单测、253 个官方例子逐例 leak-check 通过。互递归/泛型/容器/常量解盒、十万节点释放、JIT 16 例、生成代码 ASan 与 native UBSan 均通过。[验收记录](specs/verifications/PHASE-1.6.md) |
| 1.7 | 浮点数 | `Float` 类型、字面量、算术与比较；与 `Int` 之间只有显式转换 | — | 中 | **完成（2026-11-12）**。IEEE binary64、字面量、四则/精确比较及四个显式转换落地，Float与含Float复合键拒绝。12项CTest、125条单测、282个官方例子逐例leak通过；1万有限位模式文本往返、11反例66项矩阵/22份JSON解析、JIT17例、生成代码ASan与native UBSan通过。[验收记录](specs/verifications/PHASE-1.7.md) |
| 1.8 | 集合值语义 | 写时复制；只有声明它的 `let` 能改；修改只在语句位置；只留 `List`/`Map`/`Set`；空集合靠注解 `let m: Map<Text, Int> = map_new()`；`for k, v in m`。集合变成普通的计数对象，**删除运行时的全局 `registry`**；唯一性判断收在运行时一处（§2.3） | 1.4 | 大 | **完成（2026-11-12）**。写时复制（唯一持有原地改、共享时分离一次）、`x = map_put(x, …)` 的槽所有权转移、插入序遍历、`for k, v in m`、空集合无参构造与可观测 copy 计数已落地；Stack/Queue/Deque/LinkedList/Tree/Graph 六种集合与全局 `registry` 均已删除。12 项 CTest、125 条单测、273 个官方例子逐例 leak 通过，ASan 原生套件与现代码生成路径均过。[验收记录](specs/verifications/PHASE-1.8.md) |
| 1.9 | API 去哨兵、删组合子 | `list_get`/`map_get`/`text_to_int` 等返回 `Option`；删除 `iter`/`next`/`map`/`filter`/`fold`/`collect` 与 `Iterator` | 1.8 | 中 | **完成（2026-11-13）**。`list_get`/`map_get`/`text_to_int`/`env_get` 去 fallback、统一返回 `Option`（旧三参数报 `T0413` 并提示新写法）；六个组合子与 `Iterator<T>` 删除，词法释放这些名字（用户可定义同名函数），遍历用 `for`。`iterator` 目标（42 例）与 `examples/iterators.ths` 删除，phase3 117→112。11 项 CTest、132 条单测、277 个官方例子逐例 leak 通过；20 条去哨兵正夹具与 5 个反夹具三渲染断言全过。`Env` 能力收口归 2.1。[验收记录](specs/verifications/PHASE-1.9.md) |
| 1.10 | 一种写法 | 只留 `None`；分支位置接受 `->`，格式化器统一成 `→`；返回类型必填；重复标注给警告；遮蔽规则与 [const-design.md](const-design.md) §4 对齐 | — | 小 | **完成（2026-11-13）**。表达式里只写 `None`（`none`/`None()`/`Option.None` 报 `T0460`，模式里仍写全名）；`->` 在分支位置被接受、格式化器统一成 `→`；返回类型必填（`T0204`）；多余标注与遮蔽（let/const/形参对顶层 const）各一条警告，多余标注带结构化修复；习惯写法（if/return/null/try/var/class/async）报 `T0205`，`spawn`/`type` 等保留词报 `T0206`。11 项 CTest、137 条单测、277 例逐例 leak 通过；新增 15 个夹具。[证据](specs/verifications/PHASE-1.10.md) |
| 1.11 | 诊断质量 | `T0450` 降为警告或删除；泛型与 trait 的英文报错改中文并带行号；重写 `codes.h` 里描述早期语言的说明 | — | 小 | **完成（2026-11-13）**。`T0450` 降为带 `intent` 的警告（ROADMAP §6 的正当程序通过 `check` 只留提示）；泛型/trait/imports/call/emitter 的英文报错全部中文化并补齐行号与 hint；`codes.h` 的早期说明重写；每一条诊断码都有触发它的夹具并由 `golden.cpp` 的覆盖门对照（80/80）；`explain` 正文与实际行为双向自证；新增 fuzz 目标，`check`/`format` 各跑 100 万输入无崩溃无挂起。13 项 CTest、MSVC+clang 双通过。[证据](specs/verifications/PHASE-1.11.md) |
| 1.12 | 陷阱 | 除零、越界单独成类：文档写明它们是程序缺陷不是失败；运行时给消息和行号，不再是无声的非法指令 | — | 小 | **完成（2026-11-13）**。四类陷阱（除以零含 `%`、内存耗尽、栈溢出、运行时内部错误）统一走 `thesis_trap`：退出码 **70**，stderr 前两行固定为 `thesis: <原因>` 与 `位置 file:line，函数 name`。除法由发射器带源码位置调用；直接递归的调用点探栈；`THESIS_MEMORY_LIMIT` 可确定性地触发 OOM。example 撞陷阱时逐例重跑，撞上的那例显示为失败并带陷阱消息，**同文件其余 example 照常报告**。新增 `trap_tests`；14 项 CTest、MSVC+clang 双通过。[证据](specs/verifications/PHASE-1.12.md) |
| 1.13 | 规格 | [LANGUAGE.md](LANGUAGE.md) 重写成唯一规格（纳入泛型；招牌例子改到符合现行规则）；每个代码块抽出来跑 `thesis check`，进 CI；被取代的设计稿加状态标记；删 [INTERPRETER.md](INTERPRETER.md) §5 | 1.2–1.12 | 中 | **完成（2026-11-13）**。§3.5 补齐现状（泛型、记录/递归/Float、集合值语义、trait 冻结、1.10/1.11/1.12 规则）；招牌例子与 import/组合子块改成现行规则下能编译；非程序片段改用 ```text；被取代的 7 份设计稿加状态标记，删 `INTERPRETER.md` §5；新增 `docs_blocks`/`docs_codes`/`grammar` 三个 CTest 目标。17 项 CTest、MSVC+clang 双通过。[证据](specs/verifications/PHASE-1.13.md) |

**出口**（全部要能跑出来）：

1. [LANGUAGE.md](LANGUAGE.md) 里每一个代码块通过 `thesis check`，由 CI 保证。
2. §6 的状态列没有「未修」。
3. 一个三步都可能失败的函数不用 `?` 写出来，读起来可以接受（§2.2）。
4. 压力样例跑一百万轮，RSS 走平。

### 阶段 2：第一个真实程序

| # | 工作包 | 内容 | 依赖 | 规模 |
|---|---|---|---|---|
| 2.1 | 能力参数设计稿 | 碰外部世界的函数在签名里带能力（`fs: Fs`、`out: Console`、`env: Env`、`clock: Clock`）；`main` 拿到真的，例子里传假的。**没有能力参数的函数是纯的，由编译器保证**——这同时修掉「`println` 污染例子」。先写设计稿再动手 | 阶段 1 | 中（设计） | **完成（2026-11-15）**。[specs/capability-design.md](specs/capability-design.md) 先于实现合入，设计稿 §8 记证据。`Ty::Kind::Capability`（一个机器字：`null` = 真 OS 能力，非 null = 假句柄）、`T0461 CapabilityEscapes`（闭包捕获/容器与枚举字段/返回值三处挂点）、`T0462 ImpureCall`（`println`/`fs_read` 等要对应能力形参）、`println(out, …)` 双形态（`console == null` 走原 printf 字节不变，假 console 静默）已落地；`main` 真能力交付、假能力构造器 `fake_console`/`fake_fs`/`fake_fs_file`/`fake_env`/`fake_clock` 可用。按设计稿 §7.1 自带最小 I/O 切片（`IoError`、`fs_read`、`text_lines`）。17/17 CTest、279 例、golden 88 条。未落地：`Env`/`Clock`/`Net`/`Process` 只是占位名，真行为随 2.3/2.4/6.2/7.6 |
| 2.2 | 程序入口 | `main` 接收能力和命令行参数，返回 `Unit` 或 `Result`；退出码由它决定（`Unit`/`Ok` → 0，`Err` → 1） | 2.1 | 小 | **完成（2026-11-15）**。[specs/entry-design.md](specs/entry-design.md) 先于实现合入。入口 C 形状改成 `i32 @main(i32 argc, ptr argv)`（C 标准里唯一跨平台正确的取参方式），逐个形参**按类型**递值：能力拿 `null`、`List<Text>` 拿真的命令行参数（不含 `argv[0]`）；返回 `Unit` → `ret 0`，`Result<Unit, E>` → `Ok` 走 0、`Err(e)` 渲染到 stderr 走 1，陷阱仍是 70。新诊断 `T0463 MainSignature`（形参只能是能力或一个 `args: List<Text>`，返回只能是 `Unit` 或 `Result<Unit, E>`，带改法）。`thesis run <文件> [程序参数…]` 转发参数。设计稿 §0 记了实现前实测的三条都错的写法（`Int` 形参后端崩溃、`Err` 退出码 0、`args` 读出垃圾）。待定 ⚠：`--` 开头的程序参数会被 `stripFlags` 拦下 | 
| 2.3 | 文件与流 | 读写文件、列目录、stdin/stdout/stderr；错误是具名枚举 `IoError` | 2.1 | 中 | **完成（2026-11-15）**。九个内建（`fs_read`/`fs_read_bytes`/`fs_write`/`fs_append`/`fs_list`/`fs_exists`/`read_line`/`println`/`eprintln`）；新增 `Bytes` 类型的最小切片；`fs_write` 原子（临时文件 + 改名）；`fs_read` 对非法 UTF-8 报 `Invalid`；`Text` 的读路径统一到字节长度（可含 NUL）。假 `Fs` 可写。18/18 CTest、288 例、92 条 golden。[验收](specs/verifications/PHASE-2.3.md) |
| 2.4 | 文本 | `split`/`join`/`trim`/`starts_with`/`find`/大小写；码点与字节的边界写明；拼接不再是 O(n²) | 1.9 | 中 | **完成（2026-11-15）**。十二个内建全部落地（`text_split`/`text_join`/`text_trim`/`text_starts_with`/`text_ends_with`/`text_find`/`text_replace`/`text_upper`/`text_lower`/`text_chars`/`text_bytes`/`text_from_bytes`），`TextError` 按需注入；下标与长度按**码点**、字节只在 `text_bytes`/`text_from_bytes` 出现；`s = s + x` 走所有权移交的可增长 `Text`（新堆类型 6），**摊销 O(1)**（10 万次追加新增分配 < 64 次）。修掉两个真实缺陷：`Bytes` 临时值从不释放（2.3 的 `valueVisitFor` 漏了 Bytes）、`thesis_concat` 在第一个 NUL 处截断。18/18 CTest、361 例、73 条新 example。[证据](specs/verifications/PHASE-2.4.md) |
| 2.5 | 列表与映射 | 追加摊销 O(1)（写时复制下只有一个持有者时原地改）；`sort`、切片；`Map` 的遍历与键序 | 1.8（摊销追加与插入序遍历已在 1.8 落地） | 中 | **完成（2026-11-15）**。新增八个读侧内建（`list_slice`/`list_concat`/`list_reverse`/`list_sort`/`list_sort_by`/`list_has`/`map_keys`/`map_values`）；排序是稳定归并、元素整块搬运不动计数；`list_has` 复用结构相等，`list_sort_by` 的键函数由发射器生成薄壳、排序算法留在运行期。10 万个随机整数的排序与 `std::stable_sort` 逐项一致，2 万个键的稳定性有专门用例。18/18 CTest、416 例（新增 55 条）。[证据](specs/verifications/PHASE-2.5.md) |
| 2.6 | JSON | **用 thesis 自己写**，作为递归类型、记录、`Result` 的第一个真实用户 | 1.5、1.6、2.4 | 中 | **完成（2026-11-15，标准④未过）**。[examples/json.ths](examples/json.ths) **既是库也是示例**：`Json`/`JsonError`/`json_parse`/`json_text`，142 条 example。解析器在 `Bytes` 上扫（`Text` 逐字符是 O(n²)），游标用 `Step.At(值, 下一个下标)` 传；转义用「找下一个反斜杠」的循环 + 一层递归。边界：前导零/`1.`/`1e` 非法、八种转义全支持、代理对按 `BadEscape`、深度超 1000 给 `TooDeep`（1500 层用例通过）。**标准④没过**：5.28 MB 的输入 16.9 秒（Python 0.119 秒）。根因是语言层的：`list_append(acc, …)` 里的 `acc` 是**形参**（共享），每次追加都触发写时复制 → 大数组 O(n²)；2.4 的槽所有权移交只对 `x = x + …` 这种本地绑定生效。**后续（本轮复核）：** `growList`（`cpp/runtime/collections.cpp:411`）在 `!thesis_is_unique(owned)` 时每次完整 memcpy + 重 retain 每个元素，所以这是**值语义的直接后果，不是 bug**。唯一正路是「最后一个使用位置的所有权转移」（last-use analysis），需单独立项，**不归 2.6**。它也是阶段 2 出口（三个 300 行工具）能不能写出来的前提。两个编译器缺陷也记在验收里。[证据](specs/verifications/PHASE-2.6.md) |
| 2.7 | 平台 | Linux、macOS 构建；`build.cmd` 里写死的路径改成发现；CI 三个平台都跑 | 1.0 | 中 | **完成（2026-11-29）**。`build.cmd` 的四处写死路径换成本机发现（`vswhere` + `.llvm\*` 通配 + `llvm-config`），`cpp/build.sh` 四段发现；`automation.yml` 三平台（windows-2025 / ubuntu-24.04 / macos-15）跑全量 ctest，`cc45aa4` 起三平台 73/73 通过；macOS 的 M:N 纤程改手写 `runtime/fiber_switch.S`（`ucontext` 在 arm64 不可用），`__APPLE__` 的线程后端降级已删除。本地 WSL 的 Linux 全量 ctest 也从「`net_http` 必挂」修到 73/73。 |
| 2.8 | 安装 | 单文件发行包，用户不需要知道 CMake 和 LLVM 的存在；`thesis new`。链接器怎么带见 §9 | 2.7 | 中 | **完成（2026-11-29）**。`thesis --version` / `-V` / `version`（版本号唯一来源是 CMake `project(VERSION)`）；`thesis new <目录>` 生成 `thesis.toml` + 可运行可测的 `src/main.ths`（不覆盖已有包，包名非法时整体回滚）；发行产物与安装脚本在 `cli-release.yml` / `thesis-website/public/install.{sh,ps1}`（四平台单文件 + sha256 + 冒烟）。`cli_tests` 钉住版本、生成、拒绝与回滚四条。 |
| 2.9 | 性能预算 | 重测并钉进 CI：`thesis test` 一个 40 函数样本的耗时上限、`check` 的耗时上限 | 1.0 | 小 | **完成（2026-11-18）**。`cpp/tests/bench/perf_budget.py` + 两个样本（40 函数、1 万行），五条预算逐条实测并**全部通过**：check 40 函数 48.7ms（上限 150）、test 40 函数 73.7ms（500）、check examples 148.0ms（300）、**test examples 973ms（8000，基线 24.4 s，25×）**、check 1 万行 354.5ms（2000）。CI job 未接（本地跑不了 CI），脚本可手动跑。[验收](specs/verifications/PHASE-7.1.md) |
| 2.10 | 最后使用转移 | 值的**最后一个使用位置**可以移交所有权，即使它是一个形参、闭包捕获或**可写 `let`**。修 2.6 的 O(n²)：`list_append(acc, …)` 里 `acc` 是形参，现在每次都写时复制。值语义下形参确实共享，所以这必须是**编译器**的 last-use 分析（判断「这之后再也不读也不写这个绑定」），而不是运行期能推断的东西。**设计稿已合入并按实测修正**：[specs/last-use-design.md](specs/last-use-design.md)。**原稿两处被实测推翻**：①「`take()` 是唯一出口」错——`json.ths` 有两个 retain 出口（`take()` 的 `copy.value` 与 `emitArgument` 的 `copy.value4`），只改一处是**零收益**（refs 仍 2，仍整表拷贝）；②「只有不可写的绑定才转移」错——`kept` 是可写 `let`，恰是第二个出口。转移是三元组 `(调用方实参, 被调方形参, 出让方槽)`，少一个即无效或 ASan UAF。验收改成**拷贝次数**（`thesis_collection_copy_count()`）而不是秒数；主验收是 A=1.00/次 → D=0.00/次，且 B/C（只改一处）必须仍是 1.00。秒数验收依赖 2.8 的构建产物 | 2.6 | 大 | **完成（2026-11-19）**。`last_use.cpp`（反向线性扫描 + 形参收养不动点）接进发射器，三元组三处一起做；验收按拷贝次数：D 形状 **0.00 次/追加**（`list_append(acc, …)` 原增长），A/B/C 仍是 **1.00**，内存每轮回基线。[验收](specs/verifications/PHASE-2.10.md)。**没做**：秒数未重测（按设计改用拷贝次数）；闭包捕获不参与转移；ASan 探针未接进 CTest
| 2.11 | 互递归探栈 | **已实现（本轮）**。1.12 的探针判据是 `fn == currentLlvmFn_`，只能接住直接递归；互递归（`array_items` ↔ `array_separator`）一个也没插，于是大输入裸崩溃：**退出码 253**（`0xC00000FD & 0xFF` = Windows `STATUS_STACK_OVERFLOW`），stderr 一个字也没有。**修法**：`collectCallGraph()`（`emit.cpp`）对用户函数调用图跑 Tarjan SCC，探针改为「被调方与自己在同一个 SCC 里」就插（`emit_calls.cpp:398`）。不在环上的纯函数仍然一条指令都不加。**实测**（`jq.ths` 读实际文件，本轮复现）：n=1000 → exit 0 `parsed ok`；n=8000 → exit 0 `parsed ok`；n=30000 → **exit 70 `thesis: 栈溢出  位置 jq.ths:143，函数 parse_value`**（原为 exit 253）。**还未做完的**：探针只能把裸崩变成合规陷阱，**不能**让它真解析 5.28 MB；大输入策略（显式栈 vs 提高栈预算）仍是开放问题 | 1.12 | 中 |

**出口**：用 thesis 写出三个各 300 行以上的命令行工具（建议：行/词统计与查找、JSON 查询与格式化、CSV 汇总），
每个函数都有通过的 example，三个平台都能装、能跑。写的过程中卡住的地方逐条记下来——那是阶段 3 之前最后一次便宜的改语言机会。

**首个工具已落地（2026-11-19）**：[tools/lines.ths](tools/lines.ths) **355 行**、**90 条 example 全过**、
格式化器不改写。`count` 出行/词/码点/字节（多文件补 total），`find` 支持 `-i` / `-v` / `-c`；
`main` 返回 `Result`，错误带文件名与底层 `IoError`。缺口：只读文件不读 stdin、`find` 用的是 `text_contains` 而非正则
（正则内建本身已可用，见 4.5）、只在 Windows 实跑。

**第二个工具已落地（2026-11-19）**：[examples/json_tool.ths](examples/json_tool.ths) **451 行**、
**106 条 example**（`thesis test` 报 248 条，含所导入 `examples/json.ths` 的 142 条）全过、格式化器不改写。
`format` 缩进打印（对象键排序，与解析顺序解耦；`-c` 压缩），`query` 走点路径 `a.b.0.*`，命中逐行打印、
无命中给 `Missing`。**没有另抄一份解析器**：`import json (Json, JsonError, json_parse, json_text)`
直接复用 2.6 的库。复用逼出一个真缺陷：导入层给模块私有声明加 `$mN$` 前缀，而内建调用
（`fs_read` 的 `IoError`、`text_from_bytes` 的 `TextError`）的错误类型是在类型层按硬编码名字合成的，
前缀一加就指向不存在的枚举。修法是 `FnDecl::modulePrefix` + 类型层合成时带上它，发射器一律从结果类型
取枚举名（`types_call.cpp`、`emit_text.cpp`、`emit_calls.cpp`、`emit_net.cpp`、`emit_stdlib2.cpp`），
顺带补上 `text_from_codepoint` 漏掉的 `TextError` 注入；全量 `ctest` 45/45。工具放在 `examples/`
而不是 `tools/`：导入路径不许 `..`（`导入路径越界`），`tools/` 看不见 `examples/`。
缺口：路径只有点语法（字段名带 `.` 写不出来）、`*` 只展开当前层（没有递归下降）、键排序是有意的、只在 Windows 实跑。

**第三个工具已落地（2026-11-19）**：[examples/csv_tool.ths](examples/csv_tool.ths) **516 行**、
**123 条 example**（`thesis test` 报 367 条，含所导入 `examples/tabular.ths` 的 244 条）全过、格式化器不改写。
`head [-n N]`、`stats <文件…>`（每文件一行 `路径\t行\t列\theader`）、
`group --key <列> [--value <列>] [--agg count|sum|max|min] <文件>`，`help`。
同样没有另抄解析器：
`import tabular (…)` 直接复用 2.5 的库，CSV 的引号、换行与 `RaggedRow` 诊断全由它给。
聚合先按 Int 提升试，失败再退到 Decimal（输出固定 4 位小数），`count` 不需要 `--value`；
分组键排序打印，与输入顺序解耦。错误是值：`CsvError.Usage` / `Io(路径, IoError)` / `Table(路径, TabularError)`，
`main` 返回 `Result`，退出码 0/1。**顺带关掉一个 2.2 的缺口**：`thesis run` 外层会把程序自己的
`--key` 当成未知选项，现在 `--` 之后原样转发（分隔符本身不转发），并加了两条 CLI 断言。
工具与库并列放在 `examples/`：导入路径不许 `..`。缺口：只读文件不读 stdin、输出只走 Console
（没有 `--output`）、只支持逗号分隔、只在 Windows 实跑。

### 阶段 3：验证卖点

| # | 工作包 | 内容 | 依赖 | 规模 |
|---|---|---|---|---|
| 3.1 | 机器接口 | `check`/`test` 的 JSON 输出定成稳定的 schema；诊断里带结构化的改法（位置 + 替换文本） | 阶段 2 | 小 | **完成（2026-11-15）**。诊断：`--format=json` 是 `--error-format=json` 的同义词（逐字节相同），每行末尾加 `kind`/`schema_version`，schema 在 `docs/schema/diagnostics.schema.json`。逐例结果：`test --format=json` 在 stdout 上一行一个对象，`kind` 分 `example`（含 `call`/`status`/`expected`/`actual`/`intent`，`--leak-check` 时带 `leak`）/ `output`（程序自己的输出）/ `summary`（`total`/`passed`/`failed`）；编译不过的文件也给 `fail` 行。schema 在 `docs/schema/examples.schema.json`。两道 CI 门（`machineApiShape`、`machineExampleApi`）断言「行里的键 = schema 里的键」、必填齐全、`passed+failed==total==例子行数`。`fix` 仍只有警告带。18/18 CTest、585 例。[证据](specs/verifications/PHASE-3.1.md) |
| 3.2 | 一页说明 | 给模型用的语言说明：语法、规则、常见报错与改法，一页以内 | 1.13 | 小 | **完成（2026-11-15）**。[docs/AGENT-ONE-PAGER.md](docs/AGENT-ONE-PAGER.md) **2199 词元**（上限 4000，由 `cpp/tests/docs_blocks.cpp` 的自动门把关）；每个 `thesis` 代码块都是完整文件并通过 `check`；十条最常见诊断来自 `codes.h`，命令表来自 `cli.cpp`。冷启动实验（标准③）是 3.5 的预实验，需要外部模型，未在本包内跑。 |
| 3.3 | 语言服务器 | 诊断、悬停显示 `intent` 和 example、跳转、格式化；接进现有的 VS Code 扩展 | 3.1 | 大 | **代码完成（2026-11-18），出口待人工**。独立二进制 `thesis-lsp --stdio`（`src/lsp/`，2013 行：自写 JSON 读写 513 + `Server` 648 + 帧循环 155 + 大栈线程 88）；四项功能全部实测。**踩到的两个真 bug**：① 自写 JSON 的 `peek()` 顺手吞字符、调用处又各自 `++pos_`，合法报文被报「尾随内容（偏移 13）」——异常被 `catch` 吃掉，表现成「编辑器里永远没有下划线」而非报错；② Windows 文本模式把帧头写成 `\r\r\n\r\r\n` 且报文体变长。VS Code 侧**没用** `vscode-languageclient`（要打包器，破坏「拷进去就能跑」），改为手写 123 行分帧客户端。20/20 CTest。**未完成**：§7 第 1 条「在装好的 VS Code 里点一遍」需要显示器和人，AI 不能代替签字；帧层因而**无自动测试**（`tests/lsp.cpp` 走进程内 `handle()`，绕过了 `main.cpp` 的分帧）。[设计稿](specs/lsp-design.md) |
| 3.4 | 格式化器 | `→` 按列对齐（[LANGUAGE.md](LANGUAGE.md) §5.2 承诺过）；`->` 规范成 `→` | 1.10 | 小 | **完成（2026-11-15）**。连续分支行按**码点**列宽对齐 `→`（一组 = 同缩进、连续以 `when `/`otherwise` 开头的行）；`->` 在分支位置统一成 `→`；`intent` 与字符串内容一个字节不动（第二遍自己扫引号与 `#`）。`examples/` 39 个文件全部重新格式化，`formatter_tests` **25723 条检查**通过，并新增「examples 全部已格式化」这个 CI 把关点。18/18 CTest、585 例。[证据](specs/verifications/PHASE-3.4.md) |
| 3.5 | 基准设计 | 任务集（命令行与数据处理，带隐藏测试）、模型、指标（一次通过率、修复轮数、人审时间、人审正确率）、对照组（Python、Go，以及**带类型标注和 doctest 的 Python**）。**先写下来再跑** | 阶段 2 | 中 | **设计完成、任务集与流水线完成（2026-11-18）**，**跑真模型的数字没做**（无 API key，归 3.6）。[设计稿](specs/benchmark-design.md)：**63 个任务**（`tasks/` 各带 `task.md` + `meta.json` + `hidden/cases.json`）、四个对照组、模型角色槽位、四项指标（`pass@1`、`rounds_to_pass` 上限 5 轮、人审正确率与时用）、**判定阈值先写死**（更好 = 配对差值 95% 区间下界 > +5.0 个百分点且修复轮中位数 > 0；没有差别 = 区间跨 0 且宽度 ≤ 10；更差 = 上界 < −5；bootstrap 10000 次，种子 20261118，`n_pairs < 200` 一律 inconclusive）、example 形态的三种决定。流水线：`judge.py`（走进程边界）、`run_benchmark.py`（含离线桩）、`stats.py`（配对 bootstrap）、四个语言适配器、`check_refs.py`。**实测**：python 63/63、go 63/63 通过（这验证了任务集本身）；thesis 1/63、python-typed 0/63——上一轮用片段拼装出的 57 份 thesis 参考实现是坏的（`wc-lines` 的 `solution.ths` 里装的是 JSON 解析器片段），已全部删除并如实记录。tag `bench-3.5-freeze` 是「跑之前冻结」的证据。[验收](specs/verifications/PHASE-3.5.md) |
| 3.6 | 跑并公开 | 数据、任务集、脚本一起公开 | 3.2、3.5 | 中 |

**出口**：公开一个数字。**thesis 没有更好就回头改设计，不往下走。**
这是整份路线图里最重要的一道关——它检验的是这门语言存在的理由，也是吸引其他人加入的唯一筹码。

### 阶段 4：生态

| # | 工作包 | 内容 | 依赖 | 规模 |
|---|---|---|---|---|
| 4.1 | 调 C 库 | 外部函数声明、`Text` 与缓冲区的边界规则；调外部函数本身需要一个能力 | 2.1 | 大 | **完成（2026-11-18）**。`extern fn`（顶层声明 + `library` / `symbol` 子句）、`Foreign` 首参（`T0464`）、跨界白名单 `Int`/`Float`/`Bool`/`Bytes`/`Text`（`T0465`）、无 `Foreign` 形参时调外部是编译错误（`T0466`）、`library` 找不到时的链接期诊断（`T0467`）、外部函数崩溃归属（线程局部槽 + 向量化异常处理器）全部落地。设计稿 [ffi-design.md](specs/ffi-design.md) 先于实现。[验收记录](specs/verifications/PHASE-4.1.md) 如实记了两处**部分达成**：①本机没有系统 zlib，用同算法最小实现 + zlib 官方测试向量验证（换真 zlib 只差链接参数与一个 `uLong` 宽度适配层）；②MSVC 没有 gcc ASan，用 `.llvm` 的 clang `-fsanitize=address` 编 **C 侧**跑通，thesis 目标码本身没有插桩。`ctest` 21/21、examples 587 条。 |
| 4.2 | 包管理 | 先做「git 地址 + 内容哈希」的锁文件和 `thesis add`，不做版本求解；之后才是注册表索引 | 阶段 3 | 大 | **完成（2026-11-18）**，注册表索引那一半按设计划在 4.2 之后。`thesis.toml` 完整 schema（`[package]` name/edition/version/entry + `[dependencies]` 的 path / git+rev+hash / registry 三形态）、`thesis.lock`、规范化内容哈希（路径排序 + `/` + 行尾归一 + 不含 `.git`）、`thesis add` / `fetch [--offline]` / `api-diff` / `docs` 四条命令、包页面由 `intent` + `example` 生成。设计稿 [package-manager-design.md](specs/package-manager-design.md)。[验收记录](specs/verifications/PHASE-4.2.md)：②③④⑤ 全部达成；①「三平台逐字节相同」本机验证了**规范化口径**（LF/CRLF 同哈希、枚举顺序无关、二进制不改写），三平台实测需 CI runner，已如实标注。新诊断 T0468–T0472。`ctest` 新增 `package` 目标、examples 585 条不变。 | **2026-11-30 补记：**`thesis add --version <区间>` 已落地（tag 选取 + 钉成提交号；`^ ~ >= < *`，缺位补 0；预发布不参与匹配）。**跨包约束求解与注册表索引仍未做。**
| 4.3 | 解冻 trait | 写进规格；重审范围（要不要泛型 impl）；报错中文化 | 1.13 | 中 | **完成（2026-11-17）**。三项都落定：①**写进规格**——[LANGUAGE.md](LANGUAGE.md) §3.5.4 从「冻结」改成正式条目，写明静态分发（无 vtable、无类型标签、无间接跳转）、分发点是**接收者**的静态类型（不上溯、无隐式转换）、`Self` 只许出现在 trait 声明里、约束只约束得住声明过实现的目标、`impl` 必须写具体类型；②**重审范围**——结论是**不做泛型 impl**（`impl<T> Trait for T` 会立刻要求约束求解：重叠判定与优先级，那是另一门语言的中心问题，与本项目「可预测编译时间 + 可读报错」的卖点相悖），兜底 impl / 超 trait / 关联类型 / 默认方法体 / trait 对象同样不做，`derive` 归 6.4 仍为保留字；③**报错中文化**——实测确认**本来就是中文**（「类型 Reading 没有实现 Measure」+「impl 不支持泛型或兜底写法」都带改法 hint），无需改动，已把两条文案逐字抄进规格作为验收锚点。验证：规格里的代码块 `thesis check` 零警告通过（`docs_blocks` 覆盖），`examples/traits.ths` 仍通过。 | **1.0 之后补记（2026-11-29）：**「要不要泛型 impl」当时定为不做；现已收窄实现（`impl<T> Trait for List<T>`，类型参数必须出现在目标类型里，兜底写法仍拒绝，重叠报 `DuplicateName`），理由与反转记录见 [CHANGELOG.md](CHANGELOG.md) 与 [LANGUAGE.md](LANGUAGE.md) §3.5.4。
| 4.4 | 并发设计稿 | 硬约束：**不让函数签名分成两种颜色**（原则 03）。内存一侧按 §2.3：任务之间只传值，可变状态只有一个主人。设计稿要定下 `spawn` / `join` / 通道的写法和取消；形状与约束已在[设计](concurrency-memory-design.md) §8 定下：结构化任务（寿命等于创建它的函数）、有界通道、取消是值 | 1.8、2.1 | 大 | **设计稿完成（2026-11-15）**。[specs/concurrency-syntax-design.md](specs/concurrency-syntax-design.md)：`spawn`/`join`/`Task<T>`、有界通道、取消是值（每个 I/O 错误枚举带 `Cancelled`）、超时只经 `Clock`、显式写明类型系统不产生第二种函数颜色、资源是二等值、陷阱仍终止整个进程；开放的分歧标了 `待定 ⚠`。实现归 6.1。 |
| 4.5 | 标准库第二层 | HTTP 客户端、时间、子进程、正则——经 4.1 接现成的 C 库 | 4.1 | 大 | **完成（2026-11-18；HTTP 与正则在后续工作包落地，本轮复核改状态）**：子进程、时间、HTTP 客户端与正则都可用。设计稿 [stdlib2-design.md](specs/stdlib2-design.md) 先于实现合入。**最重要的实现裁定**：`extern fn` 包 `_popen`/`localtime_s` **走不通**——4.1 的跨界白名单只有 `Int`/`Float`/`Bool`/`Bytes`/`Text`，而它们要 `FILE*`、`struct tm*`、可变缓冲区。所以两者是**运行期内建**（和 `fs_*` 同一层），这不是绕过 4.1，是 4.1 的边界在这里被如实遵守。子进程：`run_process(proc, command) -> Result<ProcessOutput, ProcessError>`，**非零退出码是 `Ok`**（命令的正常回答），stdout/stderr 分开捕获（`_popen` + 两条重定向到临时文件；代价是 `a && b` 只重定向 `b`，shell 语义）；假 `Process` 一律 `Denied`，`fake_process_result` 预置记录。时间：`now_seconds`/`now_millis`/`sleep_seconds`/`format_time`，**`sleep_seconds` 返回睡醒后的 `Int`**（语句位置只认 Unit 调用），假 `Clock` 是固定时刻因而例子与机器时区无关。**实现方式（与设计稿的偏差）**：HTTP 与正则都不是走 `extern fn` 接 C 库——HTTP 客户端/服务端由运行期自己实现（`runtime/http*.cpp`，6.2/6.3 落地），正则是自写的 Thompson + Pike VM 线性引擎（`runtime/regex.cpp`），因为它们要的形状（`FILE*`/缓冲区、`Result` 错误通道、可重放的确定性）都装不进 4.1 的白名单。实测：`ctest` **29/29**、examples **1004 条**、`stdlib2` 目标 6 组用例（含真 Process 起真命令）。[验收](specs/verifications/PHASE-4.5.md) |
| 4.6 | 调试 | 调试信息；运行时陷阱带调用栈 | 1.12 | 中 | ⚠️ **部分（2026-11-29）**：`-g` / `--debug` 与 `THESIS_DEBUG_INFO=1` 等价，发 `.ths` 行号 `!dbg`（`DISubprogram` + `DILocation`），Windows 链接写 PDB；`thesis emit -g` 可直接看。**未做**：lldb/VS 真断点验收。运行时帧表见 6.5。 |

**出口**：有外人用它写出并发布了一个包。

### 阶段 5：1.0

| # | 工作包 | 内容 |
|---|---|---|
| 5.1 | 规格冻结 | 语法、语义、诊断码、标准库各自的兼容承诺写成条文；之后诊断码的含义不再允许改（§9 的 `T0402` 是最后一次） | **完成（2026-11-19）**。四项全落地：[compatibility.md](specs/compatibility.md)（306 行 / 58 条：G/S/D/L/I/T）、[reserved-words.md](specs/reserved-words.md)（**30 个真关键字 + 14 个外来写法 + 3 个预留词**，与 `lexer.cpp` 双向断言，纠正了 ROADMAP-DETAIL §9 的过时计数）、[freeze-decisions.md](specs/freeze-decisions.md)（§10 十二条逐条决定）、[regression-corpus/](specs/regression-corpus/)（**47 份**现有公开代码，`ctest -R corpus` 全部编译）。**边界**：条文要等打 `1.0` 标签才正式生效；语料只保证「还编译」，不判行为（T4）。[验收](specs/verifications/PHASE-5.1.md) |
| 5.2 | 提案流程 | §4 的两问做成模板；每条新语法一份设计稿，格式照 [const-design.md](const-design.md) | **完成（2026-11-19）**。[proposal-process.md](specs/proposal-process.md)（触发条件指向 compatibility.md 的 I 清单、七个步骤、状态机）、[TEMPLATE.md](specs/proposals/TEMPLATE.md)、真实提案 [0001-move-keyword.md](specs/proposals/0001-move-keyword.md)（`move x`，**结论：拒绝**，自动 last-use 已经够，不再加第二种写法）；[design-rulings.md](design-rulings.md) 新增 §10。[验收](specs/verifications/PHASE-5.2.md) |
| 5.3 | 性能基线 | 与 Go、Python 的几个基准并排公布；做「唯一所有者免计」（[memory-design.md](memory-design.md) §3.4） | **完成（2026-11-19）**。**8 组**同算法基准（启动 / 整数循环 / 递归 / List / Map·Set / 文本 / JSON / CSV），seed 20261119 固定输入，三语言校验和一致才计时；首份基线 [baseline-2026-11-19.json](specs/perf/baseline-2026-11-19.json) + [并排表](specs/perf/README.md)。thesis 快于 Python 的 7 项（int_loop 0.06×、recursion 0.09×…），**慢的 1 项 `map_set` 2.76×**；`--compare/--threshold 5/--explain` 是 5% 回归门。② 由 `ctest -R ir_scalar` 钉住（6 个纯标量函数计数调用全 0）+ 2.10 的 D=0.00 次/追加。**边界**：只在本机 Windows；同提交重测有 17/24 项超 5%（三语言同向漂移），噪声下字面 0% 不可复现。[验收](specs/verifications/PHASE-5.3.md) |
| 5.4 | 文档 | 教程、标准库参考、从 Python / Go 过来的对照指南；官网的例子可搜索 | **完成（2026-11-19）**。教程 / 从 Python / 从 Go 三份指南，仓库 **92** 个 `thesis` 代码块全部过 `check`（`docs_blocks`）；标准库参考由 `thesis docs` 从 `intent` + `example` 生成，编译器枚举 **106** 个内建名 = **91** 条正文 + **15** 条显式排除，**106** 条 example 过 `check` 与 `test`，`gen_stdlib_docs.py --check` 逐字节比对 6 页。**缺口**：官网例子搜索未做（没有站点）；按库页面只覆盖 json / tabular / matrix / traits / math。另发现 `Result<Bytes, E>` 的 example 会让 `check` 段错误——已在合流时修掉（`0b08675`：emit_runtime 漏声明 `thesis_format_bytes` + JIT 符号缺两项 + 正夹具）。[验收](specs/verifications/PHASE-5.4.md) |
| 5.5 | 供应链 | 包的哈希校验、能力参数在依赖边界上的审计（一个依赖能碰什么，从它的签名看得出来） | **完成（2026-11-19）**。`thesis audit [<包>] [--format=json]` 按包图列出公开签名里的能力（Console / Fs / Env / Clock / Net / Process / Foreign），证据带函数签名；`thesis add` 更新同一 git 依赖时在覆盖缓存前读旧版本能力，**新增能力只提示、不阻断**，旧缓存缺失时明说「无法比较」。9 组测试（5 组进程内 + 4 组端到端）。**边界**：签名级上界（声明了未调用也会列）；只读包入口，不展开被 import 的 `.ths`；path 依赖没有升级提示。[设计](specs/supply-chain-design.md) · [验收](specs/verifications/PHASE-5.5.md) |

**出口**：阶段 2 的三个工具不改一行地通过 1.0 的编译器；规格里没有「尚未落地」四个字；§10 的每一条都有了写下来的决定。

### 阶段 6：第二个战场——网络服务

Go 和 Node 的地盘。这里要的不是「能写一个 HTTP 服务」，而是「敢让它跑一年」。

| # | 工作包 | 内容 | 依赖 | 状态 |
|---|---|---|---|---|
| 6.1 | 并发落地（A 期） | 一对一线程、共享状态与原子路径、跨任务标记、mimalloc、确定性调度器（[设计](concurrency-memory-design.md) §12 第 8 步）。结构化的任务（子任务不会活过父任务）、取消、超时（经 `Clock` 能力）。值语义下任务之间没有共享的可变状态，所以不需要锁，也没有数据竞争这一类 bug | 4.4 | ⚠️ **部分完成（2026-11-19）**：`spawn`/`join`（一对一线程）、三态引用计数（正=线程本地、负=共享、0=永久）、`thesis_share` 跨任务标记、单线程零原子计数（原语级计数器）落地；`examples/concurrency.ths`。**本轮复核补记**：有界 `channel`（`channel`/`send`/`recv`/`close`，容量是编译期常量 ≥1）与 `join_until` 已落地，取消位会打断通道等待（`examples/channels.ths`）；M:N Fiber 调度归 6.3。**仍未做**：确定性调度器、虚拟栈（6.3 改用 Fiber 栈）、TSan（MSVC 无）、mimalloc、语言级取消的完整面（现在只接到阻塞原语与原生服务边界）。五条验收标准逐条状态见[验收](specs/verifications/PHASE-6.1.md) |
| 6.2 | 网络能力 | `Net`：TCP、TLS、HTTP 服务端。监听哪个端口、能连哪些主机，从签名和 `main` 里看得出来 | 4.1、6.1 | ✅ **完成（2026-11-19）；本轮复核更新：连接池与 TLS 服务端已经落地，HTTP/2 仍未实现**。阻塞 IPv4 TCP（`net_listen`/`accept`/`connect`/`send`/`recv`/`close`/`local_port`）+ `Listener`/`Connection` + `T0475`；假 `Net` 四个构造器；[examples/net-http.ths](examples/net-http.ths) 最小 HTTP/1.1；**HTTP 客户端** `http_get`/`http_post`（[examples/http-client.ths](examples/http-client.ths)，明文 + `https`，有界 keep-alive 连接池、`chunked`、8 MiB / 30 s 上限）；**TLS 客户端**跨平台：Windows 走 SChannel（系统根证书 + 主机名校验），POSIX 走内置 Mbed TLS 3.6.8 引擎（显式信任根，缺根失败关闭，[`docs/tls-service.md`](cpp/docs/tls-service.md)）；**TLS 服务端** `http_serve_tls`/`http_serve_tls_with_fs` 用同一引擎（显式证书链 + 私钥）。真套接字只在 Windows 实跑过，TLS 的 POSIX 路径靠 CI；HTTP/2、mTLS、0-RTT 没有公开 API。[验收](specs/verifications/PHASE-6.2.md) |
| 6.3 | 高并发（B 期） | M:N 调度、预留虚拟栈、安全点、I/O 轮询（[设计](concurrency-memory-design.md) §8.2、§12 第 9 步）；进程级数据冻结成永久、分批释放；只读传参不动计数与「唯一所有者免计」；泄漏检测进 CI（每个测试结束时活对象数回到基线）。阶段 1 留下的每一处「有界泄漏」在这里必须清零——长命进程里没有「有界」 | 1.4、5.3 | ⚠️ **Windows 高并发运行时与 HTTP/1.1 服务已实现，性能验收部分通过**：M:N Fiber 调度、安全点、JIT 描述符/释放队列隔离、Windows IOCP 与有界 `thesis-http` 服务端；10 万 TCP 和 HTTP 活跃连接均在本机成功建立。独立 CPU 任务吞吐 1→16 worker 12.17×，不代表 HTTP 服务的扩展性；10k 连接稳态 p99 **4.98 ms**（过 10 ms 门，服务端自身每请求 4 µs）；batch 口径 449 ms 是突发排空不是延迟。10 万 TCP+Fiber commit **20.1 KiB/连接**（改进前 24.1）；16 KiB **提交**门被证明没有可行实现（Fiber 栈固定 12 KiB 保护页 + 4 KiB 提交；自管栈加安全余量后同量级），工作集 7.2 KiB 低于该门，建议门槛改为按常驻计或 ≤21 KiB 提交。**本轮复核**：TLS 服务端（`http_serve_tls`，跨平台 Mbed TLS 引擎）与客户端连接池已经落地；语言级取消已接到阻塞原语与原生服务边界（`runtime/sched.h` 的 `cancel`/`cancellationToken`）；POSIX 的 epoll/kqueue 适配已写（`runtime/poller_posix.cpp`），但**本机没跑过**。仍未实现：HTTP/2、永久对象显式冻结。[B 期验收](specs/verifications/PHASE-6.3-B.md) · [HTTP 服务及压力记录](specs/verifications/PHASE-6.3-http.md) |
| 6.4 | 派生 | 没有宏，JSON 编解码、相等、打印、数据库行映射怎么来：编译器内建「按类型结构派生」，只做这几样固定的事（§10 第 3 条） | 4.3 | ✅ **完成（2026-11-19）；Json 编解码于 2026-11-28 落地**。`enum … derive Eq, Show, Json`：`Eq` 与 `==` 同一 helper、`Show` 与 example 报告同一渲染器、`Json.encode` 出确定字节，解码走 `json_decode::<T>(text) -> Result<T, JsonDecodeError>`；只支持非泛型具名枚举，失败是 `Err` 不是陷阱。`T0478` 仍覆盖其余派生错误（`T0475` 被 6.2 的 `ResourceEscapes` 占用后改号）。[examples/derive.ths](examples/derive.ths)。[验收](specs/verifications/PHASE-6.4.md)；Json 补记见那里。 |
| 6.5 | 可观测 | 日志、指标、追踪都是能力；运行时陷阱和未处理的 `Err` 带调用栈；错误带上下文的标准写法（§10 第 9 条） | 4.6 | ✅ **完成（2026-11-19）**。线程局部 64 帧环形帧表（`thesis_frame_push/pop/line`）补齐 4.6 的「调用栈第三行」；`Result` 出口 `thesis_err_note` 记录最先出错的深链；[examples/log.ths](examples/log.ths)（12 例）与 [examples/error_context.ths](examples/error_context.ths)（5 例）。**未做**：`-g` / `--debug` 命令行入口与 lldb/VS 断点验收；`THESIS_DEBUG_INFO=1` 已能生成 `.ths` 行号 `!dbg`（2026-11-28，4.6）。[验收](specs/verifications/PHASE-6.5.md) |
| 6.6 | 部署 | 静态链接的单个可执行文件；交叉编译到 Linux；最小容器镜像 | 2.8 | ⚠️ **部分完成（2026-11-19）**：`thesis build --static` 实测（372,224 字节，导入表只有 `KERNEL32.dll`）；`deploy/` 的依赖审计、WSL sysroot 交叉脚本在；容器镜像**只有脚本**；「Linux 产物通过全部测试」**阻塞**（WSL 的 clang 19 ≠ 23）。[验收](specs/verifications/PHASE-6.6.md) |
| 6.7 | 服务的 example | 假能力不够用时的下一步：把一次真实 I/O **录下来**当作例子的输入重放。让有状态、有网络的函数也写得出例子 | 2.1 | ✅ **完成（2026-11-19），v1 覆盖 `Fs` 六种操作 + `Console.read_line`**。`THESIS_RECORD` 录真、`replay_fs`/`replay_console` 放；8 条磁带夹具可逐字节重录；错序/缺项/坏磁带是运行时陷阱（`thesis_trap`，没有诊断码）。HTTP 磁带与交错种子只写边界（依赖 6.2/确定性调度器）。[验收](specs/verifications/PHASE-6.7.md) |
| 6.8 | 增量编译 | 按包缓存编译结果。现在是整个程序编成一个模块，十万行的服务撑不住（§10 第 10 条） | 4.2 | ✅ **完成（2026-11-19）**。类型推断仍整程序一次，发射/出码按包切（`pkg-<key>.obj` 两级缓存，全命中跳过链接）；`thesis build --stats` 逐包命中；`THESIS_CACHE=off` 对照；增量与全量产物逐字节相同。[验收](specs/verifications/PHASE-6.8.md) |

**出口**：包注册表的服务端用 thesis 写，对外连续运行 90 天，内存曲线是平的，期间的每一次故障都能从日志和调用栈定位。
这同时拿下 §1.2 第 2 条的一半。**未过**：8 条工作包有 5 条落地、2 条部分、1 条切片，但出口本身需要外部 90 天实跑，
今天无法在本机验证；注册表服务端（依赖 6.1/6.2/6.8）也未开始写。

### 阶段 7：第三个战场——脚本与数据

Python 的地盘。Python 赢在「想到就能跑」，不赢在语言本身；所以这里的敌人是**启动成本**，不是语法。

| # | 工作包 | 内容 | 依赖 |
|---|---|---|---|
| 7.1 | 秒开 | `thesis run` 不再经过链接器：重新启用进程内 JIT（现在因为 IPC 校验没做完而禁用），并缓存编译结果。目标是改一行到看见结果在 100 毫秒量级 | 2.9 | **完成（2026-11-18）**，`≤100 ms` 这一条**已达成**。设计稿 [fast-start-design.md](specs/fast-start-design.md) §0 查清了 `kJitHostCommand` 那条 IPC 路服务的是「父进程编译、子进程执行」，进程内 JIT 根本不需要它。落地：**编译缓存**（源文件 + import 模块 + 编译器版本 + 链接参数算 key，命中跳过 IR 生成与链接；`THESIS_CACHE=off` 可关）+ **进程内 JIT**（`run` 默认走 JIT，不启 clang/lld；`--aot` 留出口；JIT 拿到真的 argc/argv，三种返回接到与 AOT 相同的退出码）。**实测（合并后主分支）**：`thesis run` **75–88 ms**，基线 3.96 s，**约 45–50×**；2.9 五条预算 5/5 通过。**整合修的一个真缺陷**：JIT 符号表里没有 C 库符号，所以带 `extern fn` 的程序必须自动退回 AOT（`hasExternalDecls`）。[验收](specs/verifications/PHASE-7.1.md) |
| 7.2 | 单文件脚本 | 一个 `.ths` 文件能直接执行；依赖写在文件头部，不需要 `thesis.toml`。**不加顶层语句**——脚本也是 `main` 加函数，否则就有了两种程序形态 | 4.2 | **完成（2026-11-18）**。脚本头用 `#!dep` 注释行声明依赖（**不加新语法、不加顶层语句**），`thesis run --offline` 与 `thesis scripts` 认它；依赖走 4.2 的 `.thesis/packages/<hash>/` 缓存，第二次运行不联网。设计稿 [single-file-script-design.md](specs/single-file-script-design.md)；新码 T0473。[验收](specs/verifications/PHASE-7.2.md)。`ctest` 新增 `script` 目标（用本地 `git init` 的临时仓库，**全程不联网**），examples 不变 |
| 7.3 | 交互 | 一个以 example 为中心的交互环境：改函数体，旁边的例子立刻重跑；试出来的调用一键存成 example。它是 REPL 的替代，不是 REPL 的复制 | 3.3、7.1 | **完成（2026-11-18）**。不做 REPL，交付两条批处理命令：`thesis workbench <文件> [--poll --once --json]`（常驻、轮询、**只重跑受影响的 example**）与 `thesis example add <文件> <函数> "<调用>"`（跑一次拿到返回值、写进 `intent` 下一行）。「受影响」= 按函数算语义摘要（签名 + prelude + clause + example + 每个节点的具体类型；注释/空行/缩进不进摘要），再沿调用者做传递闭包；函数区间之外的字节变了就保守全跑。实测：改 `farewell` → 1 条、改 `greet` → 2 条（含调它的 `shout`）、改顶层 `const` → 3 条、只加注释 → 0 条。**200 ms 达成**：延迟中位数 **43.5 / 43.6 ms**（上限 200，4 倍余量），靠常驻进程 + 进程内 JIT（一个 `.obj` 都不写）。实现的**落盘前先验**修掉了一个真缺陷（显式给错期望值时会把文件改坏）。设计稿 [example-workbench-design.md](specs/example-workbench-design.md)。[验收](specs/verifications/PHASE-7.3.md)。`ctest` 26/26 |
| 7.4 | 数值 | 十进制定点数、大整数、定型的数值数组；矩阵运算经 4.1 接现成的 BLAS | 1.7、4.1 | **完成（2026-11-18）**，矩阵接 BLAS 这一半按设计划在 4.1 之后再接。`Decimal`（`i128` 缩放，**scale 固定 4**，除法向零截断，能做 `Map` 键）、`BigInt`（任意精度，走 1.4 统一对象头，能做 `Map` 键）、`FloatArray`（连续 `double`，值语义，不能做 `Map` 键）三样完整落地；内建以 `decimal_*` / `bigint_*` / `floatarray_*` 分组，**没有新增语法**。金融用例的期望值用 Python `decimal` 独立算出并**逐位**比较，大整数用 Python 任意精度 `int` 对照。矩阵是**纯 thesis 参考实现**（[examples/matrix.ths](examples/matrix.ths) 45 条），BLAS 的接口形状与接入计划在设计稿 §5。设计稿 [numeric-design.md](specs/numeric-design.md)、[验收记录](specs/verifications/PHASE-7.4.md)。**实测**：`ctest` 25/25、examples **737 条**逐例 leak 通过。 |
| 7.5 | 表格数据 | CSV、Parquet、数据帧——经 4.1 接 Arrow，不自己重写 | 7.4 | **完成（2026-11-18）**，**Parquet/Arrow 未实现并如实记录**。用 thesis 自己写：**列式** `DataFrame`（`List<Column>`，列是具名枚举 `Texts`/`Ints`/`Decimals`/`Floats`）+ CSV 读写（引号、转义、CRLF、空字段、非 UTF-8）+ 分组聚合（求和/计数/最值，Decimal 与 Int 两条路）。`examples/tabular.ths` 1482 行 / 244 条 example，**既是库也是示例**。实测：100 MB 14.3 s vs Python 5.11 s（**2.7×**）、**1 GB 127.05 s vs 46.63 s（2.72×）**，8 桶 Decimal 求和**逐分一致**——同一数量级，验收①达成。**代价如实记录**：thesis 峰值 RSS 2054 MB（整文件进内存）vs Python 13 MB（流式）。**Parquet 为什么不做的三个事实**：本机没有任何 Arrow/Parquet 库；4.1 的跨界白名单（Int/Float/Bool/Bytes/Text）**装不下 `ArrowArray`**，需要 C 侧中间层 + 句柄表；CI 里也没有。交付设计稿 §6.2 的 15 个 `extern fn` 形状 + 五步接入计划，且 `parquet_available()` 恒 false 这件事**有测试断言覆盖**。设计稿 [tabular-design.md](specs/tabular-design.md)。[验收](specs/verifications/PHASE-7.5.md) |
| 7.6 | 自动化 | 子进程、路径匹配、环境——让它能替掉 shell 脚本和构建脚本 | 4.5 | **完成（2026-11-18）**，**三个平台里只有 Windows 实跑过**。复用 4.5 的 `run_process`（只有 shell、没有 `execve`）；新增 `path_match(pattern, path) -> Bool`（**只有三个通配符**：`?` 一个码点不跨分隔符、`*` 任意多字符不跨、`**` 跨；全串匹配；两个分隔符一视同仁所以例子与平台无关）；`Env` 从占位名变成**真能力**（`env_get(env, name) -> Option<Text>`，未设置 `None`、空串 `Some("")`；新增 `fake_env_var`）。核心交付 [tools/build.ths](tools/build.ths)：用 thesis 重写的 `cpp/build.cmd`，`main` + 函数、没有顶层语句；**能纯的部分全纯**（拼命令行、挑 LLVM 目录、解析 `vcvars64.bat` 的 `set` 输出都带 example）；失败是值（`main` 返回 `Result`，退出码 1）。**实测**：`--dry-run` 找出了 VS 与仓库内 LLVM 并打印与 `build.cmd` 一致的命令行；**真跑一次**（全新构建目录 `cpp/build-76check`）`[cmake] ok` + `[ninja] ok`，**121 秒**编出 `thesis.exe`。`ctest` **30/30**、examples **1025 条**。**Linux/macOS 只写了 POSIX 分支（`bash -lc`）与 CI job（`.github/workflows/automation.yml`），没有跑过**——「在三个平台上用起来」只完成了三分之一。[验收](specs/verifications/PHASE-7.6.md) |
| 7.7 | ~~与 Python 互通~~ | **不做**（§2）。数值与数据的生态经 4.1 接 C 库（BLAS、Arrow），不经 Python | — |

**出口**：在一组数据处理任务上，一个没装过 thesis 的人「从零到跑出结果」的时间不比 Python 长；
并且有作者之外的人用它换掉了一个在用的 Python 或 shell 脚本。

### 阶段 8：平台广度

| # | 工作包 | 内容 | 依赖 |
|---|---|---|---|
| 8.1 | WebAssembly | 编译到 wasm，跑在浏览器和边缘运行时里。WASI 本身就是按能力授权的——它和 2.1 的能力参数是同一个模型，映射几乎是一对一的 | 2.1、6.6 |
| 8.2 | 被嵌入 | 把 thesis 函数导出成 C 接口，让别的语言调；这是 4.1 的反方向 | 4.1 |
| 8.3 | 交叉编译 | 任何一个平台上编出其余所有平台的产物；ARM64 进第一梯队 | 6.6 |
| 8.4 | 浏览器里的工具链 | 编译器自己编成 wasm：官网上的例子可以直接改、直接跑，不用安装 | 8.1 |

**出口**：同一份程序不改一行，跑在 Windows、Linux、macOS 和 WebAssembly 上；官网首页的例子是活的。

### 阶段 9：可持续

到这里，技术上的事已经不是瓶颈。

| # | 工作包 | 内容 |
|---|---|---|
| 9.1 | 治理 | 核心团队与决策流程公开；5.2 的提案流程对外开放；每个决定留下 [design-rulings.md](design-rulings.md) 那样的记录 |
| 9.2 | 自举 | 编译器前端用 thesis 重写，C++ 版本退役为引导用。它拿下 §1.2 第 2 条的另一半，也是对语言表达力最诚实的一次压力测试 |
| 9.3 | 一致性测试集 | 规格里的每一条规则对应一组 example；它们合起来就是语言的一致性测试集，第二个实现能不能叫 thesis 由它说了算 |
| 9.4 | 版本节奏 | 定期发版；长期支持版本；`edition` 机制让语法可以演进而旧包不用改（§10 第 6 条） |
| 9.5 | 安全 | 漏洞响应流程；注册表的签名与撤回；按能力审计依赖成为默认工作流 |
| 9.6 | 学习材料 | 一本书；从 Python、Go、JavaScript 过来的三份对照指南；面向「让模型写、自己审」这种用法的专门教程 |
| 9.7 | 资金与归属 | 项目归属从个人转到一个中立的实体；有稳定的维护经费 |

**出口**：§1.2 的五条判据全部成立。到这一天，「thesis 是不是通用语言」不再需要这份文件来回答。

---

## 4. 每一步都要问的问题

沿用 [LANGUAGE.md](LANGUAGE.md) §10 的那句，并加一句：

1. 它让六条原则里的哪一条变弱了？
2. **它有没有让「意图和例子进语法」这个卖点更强？**

第一问的答案写进提交说明。泛型之后进来的特性（trait、迭代器、八种集合）当初没有一条回答过它。

---

## 5. 风险

- **继续堆特性。** 见 §0。
- **人手。** 阶段 4 一个人做不完；阶段 3 的数字决定有没有第二个人。
- **模型没见过这门语言。** 训练数据里没有 thesis，`→` 这类符号和非主流语法会让模型更容易写错。
  对策只有三条：语言小、写法唯一、报错里给改法。任何让语言变大的提案都在加重这个风险。
- **阶段 3 的结果可能是否定的。** 那不是失败，是这份路线图存在的目的：在投入生态之前知道答案。
- **1.8 是最大的一次语义改动。** 它推翻一条写进样例的既定语义，现有的集合样例和运行时都要重写。
  它排在 1.2–1.7 之后，是为了让前面的工作包先把测试网织密。
- **CI 只覆盖 Windows。** `windows.yml` 能在 GitHub 上跑通全套测试，三平台 `automation.yml` 也有，
  但 **ubuntu / macOS 两格本机从未跑过**；「三个平台都成立」目前仍只是 CI 上的断言。

长期的：

- **一个战场都没赢就开下一个。** 四门对手语言没有一门是同时在所有领域起步的。阶段 6、7、8 各自的出口都要求「有外人在用」，就是为了挡住这件事。
- **卖点被稀释。** 语言越通用，越容易变成「又一门带类型的语言」。§4 的第二问和 §1.4 的三个尺度是对这件事的全部防线：
  每进一个新领域，都要回答意图、例子、能力在那里的落点是什么。答不出来，说明还没准备好进去。
- **生态的冷启动。** 没有包就没有用户，没有用户就没有包。对策按顺序是：调 C 库（4.1）借现成的生态、
  自己把 §1.2 那张 20 项清单里最要紧的几项写掉、让模型能可靠地写出包（阶段 3 的产物）。
- **AI 写代码的方式会变。** 这门语言赌的是「人审意图和例子、模型写实现」这种分工会长期存在。如果模型强到不需要验收，
  或者人不再审，这个赌注就要重估。阶段 3 的基准应该每年重跑一次，而不是只跑一次。
- **1.0 之前定错的东西。** 见 §10。那里的每一条都是「现在定很便宜，有了生态再改极贵」。
- **作者本人。** §1.2 第 5 条。阶段 9.7 排在最后，但找第二个能合代码的人这件事从阶段 4 就该开始。

---

## 6. 起点：2026-11-11 审计

阶段 0 和阶段 1 的依据。每一条都是用探针程序实测出来的；状态列是 `dd805d9` 上重测的结果。

**内存安全**

| 发现 | 状态 |
|---|---|
| 闭包环境是栈上 `alloca`：返回的闭包读到垃圾值 | **已修**（0.2） |
| 闭包捕获的集合不计数：返回后调用、或捕获后原名字重新赋值，运行时中止 | **已修**（0.2） |
| `List<Set<Int>>` 被前端接受，句柄不计数 | **已修**（0.2） |
| 闭包捕获集合后能看到后续的 `set_add`——「快照」只对标量成立 | **已修**（1.8）。写时复制让捕获的是那一刻的值，`escape.ths` 的 `closure_keeps_set`/`closure_survives_reassign` 覆盖 |
| 闭包错误捕获未引用的全部外层值，可使Map存入不使用它的闭包也产生假RC环 | **已修**（1.4）。typed AST自由变量分析含nested closure/局部binder，原capture单元契约及232例leak检查覆盖 |

**`Result`（原则 04）**

| 发现 | 状态 |
|---|---|
| `Result<Int, Int>`、`Result<Text, Text>` 通过 `check`，运行时才出错 | **已修**（1.1，`T0402`） |
| `Result<Text, E>`、`Result<List<Int>, E>`、带字段的错误枚举全部被拒 | **已修**（1.1） |
| `Result` 不能 `match`，唯一出口是 `?` | **已修**（1.1；`?` 已删） |
| `Result` 的 `==` 要么类型错、要么后端校验失败 | **已修**（1.2）。按标签与活动负载结构比较；含不可比成分仍明确拒绝（`T0411`） |
| 除零是没有消息的陷阱 | **已修**（1.12） |

**`example`（原则 02）**

| 发现 | 状态 |
|---|---|
| 比较的是打印文本：返回 `Int` 的函数写 `=> "1"` 通过，返回 `Text "1"` 的函数写 `=> 1` 也通过 | **已修**（1.3）。期望类型不符报 T0455，产物内调用按类型的相等函数 |
| `example f(1) => -1` 必然失败 | **已修** |
| 带字段的变体只比编号：`Shape.Circle(1) == Shape.Circle(2)` 为 `true` | **已修**（1.2）。现在为 `false`，不同字段、不同变体及空变体均有回归 |
| `Err(E.B)` 打印成 `Err(1)`，调换变体顺序会静默改变规格 | **已修**（1.3）。显示具名变体与活动字段，换序仍通过相同例子 |
| 函数里一句 `println` 就会污染比较结果 | **比较已修**（1.3）。结果独立文件与 stdout/stderr 分离，程序输出原样进「输出」栏；纯度检查**已修**（2.1）：`println` 要 `Console` 能力，无能力形参的函数由编译器保证是纯的 |
| 列表 `==`、递归枚举、`const N = g()` 是 `check` 通过、`test` 才失败 | **已修**（0.3） |

**其余**

| 发现 | 状态 |
|---|---|
| 「体内重复标注 → 警告」没有实现；返回类型可以省略 | **已修**（1.10） |
| `const s = set_new(1)` 之后可以 `set_add(s, 99)`；被调函数能改调用者的集合 | **已修**（1.8）。更新必须写成对本地 `let` 的赋值，`const`/形参赋值得 `T0429`/`T0427`，形参只读有反向例子 |
| `when stack_pop(s, 0) > 100 → …`：条件里的修改让后面的分支读到不同的状态 | **已修**（1.8）。更新落在条件、实参、意图值等位置一律 `T0459`，条件不再有隐藏状态 |
| `None`、`none`、`None()`、`Option.None` 四种写法都通过 | **已修**（1.10） |
| 局部 `const` / `let` 与顶层 `const` 同名报「同作用域重复」，形参同名却静默遮蔽 | **已修**（1.10） |
| 分支必须写 `→`，`->` 是语法错 | **已修**（1.10） |
| 约十几条诊断没有码；无码诊断在 `--error-format=json` 下不是 JSON | **已修**（0.4） |
| 泛型和 trait 的报错是英文，多数不带行号 | **已修**（1.11） |
| 用户函数与内建同名时解析不一致：用户 `fn text() -> Int` 被前端接受，发射器却按内建 text 调用，触发后端错误 | **已修**（1.13：用户声明优先于内建同名；`fn text() -> Int` 现在返回 7 而不是 0） |
| `T0450` 把 intent「不处理 Shape.Rect，一律返回 0」配 `otherwise` 的正确程序拒掉 | **已修**（1.11）：`T0450` 降为警告，程序通过 `check` |
| [LANGUAGE.md](LANGUAGE.md) 没有描述泛型、trait 和迭代器；多处诊断码与码表不符；`thesis explain` 的若干说明描述的是早期语言 | **已修**（1.11、1.13） |
| 没有记录类型、递归类型、浮点数 | **已做**（1.5–1.7），分别有记录、递归与Float正式示例及正反回归 |

---

## 7. 贯穿各阶段的纪律

- **每个工作包一个提交序列，结束时工作区是干净的。** 2026-11-11 出现过两个会话的改动缠在同一批文件里的情况。
- **每修一条 §6 的发现，同时加一个夹具**（`cpp/fixtures/phaseN/`）并更新 §6 的状态列。
- **改诊断文案之后重刷快照并看 diff**；诊断码的含义不改（§9 有一个例外待裁决）。
- **文档里的代码必须能编译。** 1.13 之后由 CI 保证；在那之前，改文档里的例子时手动跑一遍。
- **新语法先有设计稿。** 格式照 [const-design.md](const-design.md)：要解决的问题、候选方案、选了哪个、已知不做。
- **每个阶段结束时重读一遍 §2 和 §9**，把已经落地的裁决标成已做，把新出现的分歧写进 §9。

---

## 8. 关键路径

```
1.0 拆文件 + CI
 ├─ 1.2 结构相等 ── 1.3 带类型的 example ─────────────┐
 ├─ 1.4 按类型释放 ─┬─ 1.6 递归类型 ──────┐            │
 │                  └─ 1.8 集合值语义 ── 1.9 去哨兵    │
 └─ 2.7 平台                              │            │
1.5 记录 ─────────────────────────────── 2.6 JSON      │
1.10 / 1.11 / 1.12（互相独立，随时可做）               │
                                                       ▼
                            1.13 规格 ──► 阶段 1 出口
                                               │
                 2.1 能力参数 ── 2.2 / 2.3 ────┤
                 2.4 / 2.5 ────────────────────┼─► 三个工具 ──► 3.5 基准 ──► 3.6 数字
                                               │
                                          2.8 安装
```

最长的一条链是 **1.0 → 1.4 → 1.8 → 1.9 → 2.5 → 三个工具 → 基准**。集合值语义（1.8）在这条链的正中间，
是整份路线图里最该早做设计稿的一项。

基准之后的长链：

```
3.6 数字 ──► 找到人 ──► 4.1 调 C 库 ──┬─► 4.5 标准库第二层 ──► 7.x 脚本与数据
                                      ├─► 4.2 包管理 ──► 5.x 1.0 ──► 6.8 增量编译
                                      └─► 4.4 并发 ──► 6.1 ──► 6.2 网络 ──► 注册表服务端（阶段 6 出口）
                    2.1 能力参数 ─────────────────────────────► 8.1 WebAssembly
                                                   阶段 6 + 7 + 8 ──► 9.2 自举 ──► §1.2
```

三件事各自卡住一大片，值得比它们的编号更早开始想：**能力参数（2.1）** 卡住 I/O、并发、WebAssembly 和依赖审计；
**调 C 库（4.1）** 卡住整个生态；**并发模型（4.4）** 卡住网络服务。

---

## 9. 待裁决

这些我没有替你定，或者定了但值得你再看一眼。每条给了建议。

| # | 问题 | 建议 |
|---|---|---|
| 1 | `T0402` 的含义已经从「两支表示不同」改成「错误类型不是 enum」。按码表的约定只该改文案 | **已落实（5.1）**：接受这一次（旧规则已不存在，码没有外部用户）；「含义不改」已写成硬规则 D1，历史例外记在 [compatibility.md](specs/compatibility.md) D6 |
| 2 | `println` 归不归能力参数（2.1）。归的话，最小的 hello world 要写 `fn main(out: Console)` | **已落实（2.1）**：归。否则「没有能力参数的函数是纯的」这句话不成立，而它是例子可信的基础。落地后 `main` 的形参只收能力和 `args`，退出码由返回值决定（2.2） |
| 3 | 招牌例子（[LANGUAGE.md](LANGUAGE.md) §3）用了三样语言里没有的东西：方法链、命名实参、不带枚举名的变体 | 方法链不做（§2）；变体一律写全名；命名实参推迟到阶段 3 之后，看基准里调用点的出错情况再定。1.13 把例子改成现行规则下能编译的样子 |
| 4 | 链接器：现在要用户自己装 `clang`。单文件安装（2.8）要么把 `lld` 一起发，要么要求系统有 C 编译器 | 把 `lld` 一起发。「装一个文件就能用」是对 Python 环境问题最直接的回答 |
| 5 | `Result` / `Option` 要不要并进用户泛型枚举的实现（1.1 没做的那部分） | 不做。效果已经等价，统一实现不改变任何用户可见的行为 |
| 6 | 溢出：现在静默回绕 | 保持回绕并在 1.12 写明；检查溢出的算术以后作为库函数提供 |
| 7 | 整数与浮点之间的转换（1.7） | 只有显式函数，没有隐式提升——非目标里已经写了「不做隐式转换」 |
| 8 | 许可证 | **已落实（2026-11-11，1.0）**：沿用编辑器扩展现有 MIT，根目录已加 LICENSE，版权归 thesis-lang contributors |
| 9 | 自举从「不做」改成了「1.0 之后做」（9.2） | 接受。1.0 之前它仍然不做；之后它是「通用」最硬的证明 |
| 10 | ~~要不要与 Python 互通（7.7）~~ | **已裁决（2026-11-11）：不做。** 已写进 §2 |
| 12 | 任务里的陷阱（除零、越界）终止**整个进程**，不只是那个任务（[设计](concurrency-memory-design.md) §8.6） | 先接受。任务级隔离需要按任务登记所有权或展开表；等有了长命服务的实际需求再做。**HTTP 服务已例外**：handler 外面有恢复点，带源码位置的陷阱只废掉那一次请求（[设计](specs/http-service-design.md)），代价是被丢弃的帧漏掉的引用计数对象 |
| 13 | 取消是一个值：每个 I/O 错误枚举带一个 `Cancelled` 变体（[设计](concurrency-memory-design.md) §8.5） | 接受。没有异常和展开，这是唯一能让被取消的任务正常释放内存的办法，也符合原则 04 |
| 14 | 资源（文件、连接、通道、任务句柄）是「二等值」：只能往下传，不能返回或存起来；寿命等于创建它的函数（[设计](concurrency-memory-design.md) §9） | 接受。它让资源的关闭确定、不需要 `close`、也不需要生命周期标注；代价是连接池这类东西要由一个长命任务持有 |
| 15 | 语言里永远没有锁和原子变量 | 接受。少数必须共享可变内存的算法经调 C 库的口子交给 C 或 Rust |
| 11 | 系统编程写成了「永久不进入」（§1） | 接受。要进入就得引入引用和手动内存，那会推翻内存模型和原则 03。真有需要时，用调 C 库（4.1）把那一小块交给 C 或 Rust |

---

## 10. 现在不定、以后改不动的事

1.0 之前必须各有一个写下来的决定（5.1 的一部分）。它们的共同点是：现在改只动编译器，有了生态之后改要动所有人的代码。
**5.1 已把十二条各写成一条可复查的决定**（决定 / 理由 / 现状 / 什么会重开它）：
见 [specs/freeze-decisions.md](specs/freeze-decisions.md)。下表保留提出它们时的方案与现在的落地程度。

| # | 问题 | 现状 | 倾向 | 定于 |
|---|---|---|---|---|
| 1 | **文本的表示** | `Text` 是带长度的 UTF-8（2.3 把读路径改到字节长度），`Bytes` 装任意字节；`text_bytes`/`text_from_bytes` 是唯一的转换边界，非法 UTF-8 返回 `Result` | 已定：`Text` 带长度可含 NUL；`Bytes` 独立类型；转换返回 `Result`（2.3 + 2.4） | **已定（2.4）** |
| 2 | **数的种类** | 基础数是 `Int` 与 `Float`；`Decimal`、`BigInt`、`FloatArray` 是 7.4 的内建具名类型；没有隐式转换 | `Int`、`Float`、`Bytes` 就够前三个战场用；定宽整数只在调 C 库的边界上出现 | **已定（1.7 / 7.4）** |
| 3 | **没有宏，派生怎么办** | `Eq` / `Show` / `Json` 已落地（6.4；Json 2026-11-28）；`T0478` 仍覆盖泛型枚举、字段不满足前提、保留名冲突等拒绝路径 | 编译器内建一组固定的派生（相等、打印、JSON 编解码），不开放自定义 | **已定（5.1）** |
| 4 | **包怎么命名** | `thesis.toml` / `thesis.lock` 与 git 依赖全名（4.2）；注册表索引那一半未做 | 从第一天就用带来源的全名（像 Go 的导入路径），不做全局的短名抢注 | **已定（4.2）** |
| 5 | **能力的粒度** | 七种能力已落地：`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`、`Foreign`（`Net` 的 TCP / TLS / HTTP 服务端在 6.2 / 6.3 落地） | 少而粗：文件、网络、控制台、环境、时钟、子进程这一级。太细会让签名变长（原则 03），太粗没有审计价值 | **已定（2.1）** |
| 6 | **语言怎么演进** | `thesis.toml` 从 4.2 起带 `edition`，当前唯一取值 `"2027"` | `thesis.toml` 从 4.2 起带 `edition` 字段，哪怕当时只有一个取值 | **已定（4.2）** |
| 7 | **关键字** | **30** 个真关键字 + 14 个外来写法 + 3 个为将来保留；内建名不是关键字（[保留字表](specs/reserved-words.md)） | 把将来可能要用的词现在就保留下来，免得日后和用户的名字冲突 | **已定（5.1）** |
| 8 | **example 的形态** | 已定为唯一形态：「调用 ⇒ 期望值」；要先准备数据就用顶层 `const` 与假能力，不做表格 / `forall` | 需要设计稿：一组输入的表格写法、「对所有输入都成立」的性质写法、要先准备数据的例子。每加一种都要过 §4 | **已定（5.1）** |
| 9 | **错误的上下文** | 约定已定；6.5 已补齐「调用栈第三行」（陷阱与 `main` 返回 `Err` 都带帧表），4.6 的调试信息已能经 `-g` / `--debug` 或 `THESIS_DEBUG_INFO=1` 发出；缺断点验收 | 约定用变体的字段带上原因（`Config.Read(cause: IoError)`）；调用栈由运行时在陷阱和 `main` 返回 `Err` 时给出，不进类型 | **已定（5.1）** |
| 10 | **编译单元** | 类型推断仍整程序一次；6.8 起按包发射/出码并缓存（类型推断的拆分未做） | 以包为单元；包的接口是它的签名、`intent` 和 `example`——这三样本来就是给人看的接口 | **已定（5.1）** |
| 11 | **并发模型** | 4.4 设计稿已定；6.1 落地了 `spawn`/`join`/`join_until`、三态计数与有界 `channel`，6.3 落地了 M:N Fiber 调度与语言级取消（`runtime/sched.h`） | 见 4.4；硬约束是函数不分两种颜色。内存一侧已定（§2.3），其中对象头和计数编码要在 1.4 就改 | **已定（4.4）** |
| 12 | **泛型约束的范围** | trait 已解冻并实现（4.3）：静态分发；不做关联类型和泛型 impl | 解冻时只做到「够写集合和派生」，不做关联类型和泛型 impl，直到有库被它卡住 | **已定（4.3）** |
