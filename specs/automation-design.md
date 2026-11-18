# 自动化：设计稿（ROADMAP 7.6）

状态：**设计稿**。先于实现合入（沿用 2.1 / 2.3 / 4.5 的先例）。
范围是 ROADMAP §3 阶段 7 的 7.6 行——「子进程、路径匹配、环境——让它能替掉
shell 脚本和构建脚本」，验收是 ROADMAP-DETAIL §8 的那一句：
**「把仓库自己的 `build.cmd` 用 thesis 重写并在三个平台上用起来」**。

格式照 [const-design.md](../const-design.md)：问题 → 候选 → 选了哪个 → 已知不做。
代码里的注释只留结论，理由都在这里。

---

## 0. 一句话结论

7.6 只往语言层加 **两个内建**（`path_match`、把 `Env` 变成真能力），
**不新增诊断码**，其余全部是「用已有的东西把 `cpp/build.cmd` 写成
`tools/build.ths`」。也就是说：这一包的产物不是一个新语言特性，而是一份
**能跑的证据**——同一份脚本在三个平台上做同一件事。

---

## 1. 要解决的问题

ROADMAP 给 7.6 的三个词是「子进程、路径匹配、环境」。按「现在有什么」对一遍：

| 需要的能力 | 4.5 之后的状态 | 7.6 要做什么 |
|---|---|---|
| 跑一条命令、看退出码、拿输出 | **有**：`run_process(proc, command) -> Result<ProcessOutput, ProcessError>` | 直接用 |
| 列目录 | **有**：`fs_list(fs, dir) -> Result<List<Text>, IoError>`（2.3） | 直接用 |
| 读写文件 | **有**：`fs_read` / `fs_write` / `fs_exists`（2.3） | 直接用 |
| 路径匹配（glob） | **没有** | 新增一个纯内建 |
| 读环境变量 | **半有**：`env_get(name)` 是 1.9 之前的**纯内建**，不碰能力 | 变成真能力：`env_get(env, name)` |
| 列全部环境变量 | **没有** | **不做**（§7） |

所以 7.6 真正的语言层工作只有两格：**glob 与 `Env`**。剩下的工程量在
`tools/build.ths` 本身——它必须真的能把编译器编出来，这比加两个内建难。

---

## 2. 路径匹配（glob）

### 2.1 候选

| 候选 | 为什么不要 |
|---|---|
| ① 用 thesis 自己写一个库函数（`examples/automation.ths`） | 每次用都要 `import` 一份、每个脚本都要复制；而且它要按码点走 `text_slice`，一次匹配几十次调用，7.6 的脚本里要匹配的是几十个目录名，性能无所谓但**写法**会很长（一个 `fn path_match` 八十行，读者要在一个构建脚本里读一段字符串算法） |
| ② 接现成的 C 库（`fnmatch` / `glob`） | Windows 的 CRT 没有 `fnmatch`；`glob(3)` 只有 POSIX。三平台要么各接一个，要么自己写——正是 4.5 §2.3 那张表说的情况 |
| ③ 用正则 | 正则库没有（4.5 §5 如实记了）。为 glob 引入正则，等于把一个 7.6 的问题变成 4.5 的问题 |
| ④ **运行期内建**（选中） | 和 `fs_read`、`text_contains`、`path_join` 同一层：一个 C++ 函数，三平台一份实现，例子可以直接钉语义 |

**选 ④**，理由和 4.5 的「子进程是内建不是 `extern fn`」同源：能写进 thesis 签名里的
只有那五种类型，所以**标准库自己的 C++** 是实现层，语言层只暴露签名。

### 2.2 语法子集：三个通配符，就三个

```
*    任意个字符，但**不跨**路径分隔符（`/`、`\`），可以是 0 个
?    正好一个字符，同样不跨分隔符
**   任意个字符，**跨**分隔符，可以是 0 个
```

只做这三个。**不做**：字符类 `[abc]`、`[a-z]`、取反 `[!a]`、花括号展开 `{a,b}`、
转义 `\*`、POSIX 的 `[:alpha:]`。理由是**每多一种写法，就多一种模型会写错、
而读者要花时间确认的东西**（ROADMAP §5「模型没见过这门语言」）。这三个已经能
表达「某个目录下有某种后缀的文件」这一类全部真实需求——`build.ths` 里唯一需要
匹配的是 `clang+llvm-*`。

`[`、`{` 在模式里是**普通字符**（想匹配文件名里的 `[` 就直接写 `[`）。
这样「模式」这件事只有三条规则，不需要记任何转义。

### 2.3 三条容易含糊、必须钉住的语义

**① 全串匹配，不是「包含」。** `path_match("a*", "xay")` 是 `false`。
要包含就自己写 `"*a*"`。这一条和 `text_contains` 对照着读：一个是子串查找，
一个是整串匹配，**名字里都有 `match` 才容易混**，所以 `path_match` 的参数名是
`pattern` / `path`。

**② 两个分隔符，三平台一视同仁。** 路径匹配是**文本**操作，不是文件系统操作：
`/` 和 `\` **在所有平台上都算分隔符**，而且**在模式与路径之间可以互换**
（模式里的 `\` 匹配路径里的 `/`，反之亦然）。理由只有一个，但它足够硬：
**例子是规格**（ROADMAP §1.2）。如果 Windows 上 `\` 是分隔符、Linux 上不是，
那么 `path_match("a/*", "a\\b")` 就会在不同机器上给出不同答案，例子不再是规格。
真正的跨平台脚本也只需要写一种分隔符：`path_match("build\\*.ths", "build/x.ths")`
在三个平台上都成立。真正走文件系统的那几个内建（`fs_*`）仍然按平台规则解释路径
——那里**必须**如此，而且它们本来就不返回「平台相关的布尔值」，而是返回内容。

**③ 按码点，不按字节。** `?` 匹配**一个 Unicode 码点**，所以
`path_match("?", "汉")` 是 `true`（UTF-8 是 3 个字节，但它是 1 个字符）。
和 `text_len` 同一个单位——这门语言里「一个字符」只有一种意思。

**大小写敏感**，三平台相同。Windows 的文件系统不区分大小写，但那是**文件系统**
的性质，不是模式的：`path_match("*.THS", "a.ths")` 是 `false`。
脚本要大小写无关就写两次，或者调用 `text_lower`。

### 2.4 接口形状

```thesis-sketch
fn path_match(pattern: Text, path: Text) -> Bool
```

**它是纯的，不是能力。** 这一条要单独说清楚，因为它看起来像「碰外部世界」的东西：

> `path_match` 只比较两个 `Text`。它不读目录、不读文件、不看环境。
> 按 2.1 的规则（「没有能力参数的函数是纯的，由编译器保证」），
> 它必须留在纯的那一侧——否则每个要在 example 里测匹配的函数都得揣一个假能力，
> 而那个假能力**什么也不授权**。那会让 2.1 的规则变成「大部分函数带能力形参」，
> 一句话的规则就退化成一张表。

列目录的那一半（`path_list`）**不新增**：2.3 的 `fs_list` 已经是它了。
两个拼起来就是「某个目录下匹配某个模式的文件」：

```thesis-sketch
fn llvm_dirs(fs: Fs, root: Text) -> List<Text>
  intent "仓库里 .llvm 下面所有 clang+llvm-* 目录的名字，按字节序。"
  example llvm_dirs(fake_fs_file(fake_fs(), ".llvm/clang+llvm-23.1.5/bin/x", "")) => ["clang+llvm-23.1.5"]
  let names = match fs_list(fs, path_join(root, ".llvm"))
    Result.Err(_) → []
    Result.Ok(xs) → xs
  for name in names
    when path_match("clang+llvm-*", name) → name
  otherwise → []
```

> 上面最后两行**只是示意**：`for` 体里不能产生值（循环是语句），真实写法是
> `let out = []` 再 `out = list_append(out, name)`。设计稿里的草图为了短，
> 把「累积」写成了示意形式。

### 2.5 实现在哪

新文件 `cpp/runtime/path_match.cpp`（`+ .h`）：一个码点级的回溯匹配器，
`*` 走「记住上一个星号、失配时只回退路径那边」的贪心+回退（线性空间，最坏
`O(模式长 × 路径长)`），`**` 与 `*` 共享同一套回退，只在对分隔符的判断上不同。
`Runtime: int64_t thesis_path_match(const void *pattern, const void *path) noexcept`
（1 = 匹配）。发射器在 `cpp/src/thesis/emit_automation.cpp`（新文件）里只负责
「两个实参 → 一次调用 → `!= 0` 就是 `true`」。

---

## 3. 环境（`Env` 变成真能力）

### 3.1 现在是什么

`Env` 从 2.1 起就在能力表里（ROADMAP-DETAIL §9 的内建类型名，
`capability-design.md` §1），但一直是**占位名**：`fake_env()` 存在、能在
`main` 里当形参、`T0461`/`T0462` 都认它，可是**没有任何内建真的用它**。
`env_get(name)` 是 1.9 写的**纯内建**——它读的是进程环境，却没有能力形参，
所以「纯函数里不能碰外部世界」这句话今天有一个**例外**。7.6 把它关掉。

### 3.2 接口形状

```thesis-sketch
fn env_get(env: Env, name: Text) -> Option<Text>
fn fake_env() -> Env                                     # 已有名字，有状态
fn fake_env_var(env: Env, name: Text, value: Text) -> Env # 新增：预置一条（和 fake_fs_file 同形状）
fn fake_env_value(实际不做)                                # 列全部——§7 说不做
```

- **返回 `Option`**：1.9 已经定了（`env_get(name, fallback)` → `env_get(name) -> Option<Text>`）。
  7.6 只在**第一个参数**上动手，返回值不变。变量未设置是 `None`；
  **空串是 `Some("")`**（和 1.9 那条裁定一致：Windows 上「设为空」和「未设置」
  是两件事，`GetLastError` 分得开）。
- **`fake_env_var`**：名字来自 ROADMAP-DETAIL §9 那张能力表的第四列
  （`fake_env()`、`fake_env_var(e, 名字, 值)`），本包把它实现掉。
  假 `Env` 是一张宿主表：空表里**每个名字都是 `None`**（和空的假 `Fs`、
  空的假 `Process` 同一个约定：假能力是输入，预置数据只影响输入这一侧）。

### 3.3 候选：为什么 `env_get` 一定要带能力形参

| 候选 | 为什么不要 |
|---|---|
| ① 保持纯内建 `env_get(name)` | 这正是 7.6 要修的洞。「纯函数不碰外部世界」是编译器保证，而环境变量是外部世界；留着它，保证就有一个反例 |
| ② 加一个 `env_get_checked(env, …)` 而保留旧的 | 两套写法、一条规则两个例外，模型会写错（ROADMAP §5）。1.9 已经把「旧写法报参数个数错误 + 提示新写法」做成了标准流程 |
| ③ **改成 `env_get(env, name)`**（选中） | 一处改动、一条规则，旧写法立刻报 `T0413` 并给改法 |

### 3.4 真假两条路的语义

- **真 `Env`**（`null`）：读本进程的环境（Windows `GetEnvironmentVariableA`，
  POSIX `getenv`）。名字比较**按平台规则**：Windows 不区分大小写，POSIX 区分。
- **假 `Env`**（非 null）：读那张宿主表，同样**按平台规则**比较名字。
  「真假一致」是 2.1 测试标准④的要求，所以这里不让两边不一致；
  例子只要用**全小写、无歧义**的名字（`"thesis-demo"`），结果就与平台无关。

**这一条和 `Clock` 不同**：4.5 的假时钟故意与真时钟不同（假的是虚拟的、UTC 的），
因为时间的真值本来就不可重放。环境变量不同：同一个进程里，真假两个 `Env`
读同一个名字，**应该给出同一个答案**——它可重放。

### 3.5 实现在哪

新文件 `cpp/runtime/env.cpp`（`+ .h`）：假 `Env` 的宿主表与三个原语（建表、
预置、查）。真的那一半复用 2.3 就已经在 `runtime/text.cpp` 里的
`thesis_env_get(name)`（**那个函数一行不改**，名字也不改：它是「真 OS 环境」
的原语，7.6 只是不再让语言层直接看到它）。发射器在
`cpp/src/thesis/emit_automation.cpp` 里把「`env == null` 走真、否则走假」
放在同一个运行期入口 `thesis_env_lookup(env, name)` 里——和
`thesis_process_run_raw` 的「真假都在运行期分」同一个分工。

**`fake_env()` 的旧实现要换掉**：今天它走 `isFakeCapabilityBuiltin` 的
「哨兵指针」分支，返回一个 `inttoptr 1`——**没有状态**，所以 `fake_env_var`
无处可放。改成和 `fake_process` 一样：专门的发射函数 + 运行期 `new`。

---

## 4. 子进程：4.5 的 `run_process` 够不够？

**够。** `build.ths` 对每一步的需求正好是三个字段：

| 需求 | `ProcessOutput` 的字段 |
|---|---|
| 跑了哪条命令（报错时要说清楚） | `command` |
| 退出码非 0 就算这一步失败 | `code` |
| 失败的详细原因（编译错误） | `stderr`（与 `stdout` 分开捕获） |

`examples/stdlib2.ths` 的 `build_two_steps` 就是这个形状。7.6 **不改 `run_process`**，
也不加 `run_process_env`（要传环境变量？§4.2 说不用传）。

### 4.1 一个必须说清楚的限制：只有 shell，没有 `execve`

`run_process` 是把命令交给系统的 shell（Windows `cmd.exe /c`、POSIX `sh -c`），
所以：

- 命令行里的 `&&`、`|`、重定向**由 shell 解释**，thesis 不解析。这正是
  「7.6 不做 shell 语法解析」（§7）的落点：**这一层语法已经是别人的**，
  我们只是把一行文本递给它。
- **`run_process` 在整条命令行末尾追加两条重定向**（4.5 §2.2 的裁定二，
  为了分开捕获 stdout/stderr），所以 `a && b` 只有 `b` 被重定向。
  要整条链的输出，就**把它包一层**：`cmd /c "a && b"` —— 这时追加的重定向
  落在最外层那个 `cmd` 上，链上每个命令的输出都在里面。**`build.ths` 里所有
  多命令的步骤都是这个形状**，理由写在设计稿这一行，因为它不是显然的。

### 4.2 环境变量怎么传给子进程（7.6 最不显然的一件事）

`vcvars64.bat` 是**一个 `cmd` 脚本**：它做的事是**改自己所在的那个 `cmd`
进程的环境**（`INCLUDE`、`LIB`、`PATH`…），然后退出。而 `run_process`
每次起一条**新的** shell，环境是从 thesis 进程继承的——**拿不到** `vcvars` 的改动。

三条候选：

| 候选 | 为什么不 |
|---|---|
| ① 让 thesis 设自己的环境变量（`env_set`） | 那是一个**写**外部世界的能力，语义（父子进程、线程、Windows 的 `SetEnvironmentVariableA` vs CRT 副本）都还没设计；7.6 只需要「让某一条命令带上某个环境」，不值得为它开一个新内建 |
| ② 解析 `vcvars64.bat && set` 的输出，再把每个 `NAME=VALUE` 拼接回命令行 | 值里可能有 `&`、`"`、`%`、空格；拼回去就是**自己写一个转义器**，而 4.5 已经说清楚「这是 shell 的事」 |
| ③ **每一条要用 MSVC 的命令自己先 `call vcvars64.bat`**（选中） | 一步一行 `cmd /c "call <vcvars64.bat> >nul 2>&1 && <真正的命令>"`。代价是每条命令多花约 1 秒；`build.ths` 只有两步要 MSVC，代价可接受 |

**但**验收要求「拿到 `vcvars64.bat` 的设置」，所以 `build.ths` **仍然解析一次**
`call vcvars64.bat && set` 的输出——用途有两个，都不是「把值拼回命令行」：

1. **先确认工具链真的能起来**（输出里必须有 `INCLUDE=` 和 `LIB=`）。
   没有它，用户会在几分钟的 `cmake` 配置之后才看到「cl.exe 找不到」，
   而且看不出是哪一步的事。
2. 读 `VSCMD_VER` / `VCToolsVersion` 打在 banner 上（`--dry-run` 也打）。

这也是 §4.1 那条「包一层 `cmd /c`」的另一个用处：`call vcvars64.bat && set`
的**输出**要被完整捕获，才解析得出来。

---

## 5. 构建脚本的形态（7.6 的工程裁定）

### 5.1 必须是 `main` + 函数，**没有顶层语句**

7.2 已经定了这条规矩（`single-file-script-design.md`）：脚本也是 `main` 加函数，
否则就有了两种程序形态。`tools/build.ths` 因此长这样：

```thesis-sketch
enum BuildError
  Usage
  MissingTool(step: Text, hint: Text)
  StepFailed(step: Text, command: Text, code: Int, detail: Text)

fn main(proc: Process, env: Env, fs: Fs, out: Console, args: List<Text>) -> Result<Unit, BuildError>
```

- **`main` 返回 `Result<Unit, BuildError>`**：`Ok` → 退出码 0；
  `Err(e)` → 运行期把 `e` 打到 stderr、退出码 1（2.2 的落点）。
  于是「哪一步失败、退出码是多少」不需要脚本自己 `exit`——**失败就是值**，
  这是原则④在构建脚本上的样子。
- **失败信息里带上是哪一步和那条命令**：`StepFailed(step, command, code, detail)`。
  构建脚本最常见的求助是「哪一步挂了」，所以它就是类型的一部分。
- `main` 的形参是四个能力 + `args`：**一个程序能碰什么，看 `main` 的签名就知道**
  （2.2）。这个脚本能起进程、读环境、碰文件系统、打印。
- **不加顶层语句**的额外好处很具体：脚本的**全部**逻辑都能被 `thesis test`
  跑（example 只出现在函数上）。

### 5.2 「从哪个目录跑」：靠标记文件，不新增 `cwd` 内建

脚本不能假设 cwd 是仓库根（用户可能在 `cpp/` 里跑它）。候选：

| 候选 | 为什么不要 |
|---|---|
| ① 新增 `path_cwd(fs) -> Text` | 又一个内建，而它只解决一个脚本里的一行；而且「cwd 是不是根」仍然要判断 |
| ② 读 `PWD` 环境变量 | Windows 的进程环境里**没有** `PWD`（那是 shell 的变量）。这条只在 POSIX 成立 |
| ③ **往上找标记文件**（选中） | `fs_exists(fs, path_join(root, "cpp/CMakeLists.txt"))`：从 `"."` 起，找不到就退一级，最多退三级。命中即根 |

**③ 的代价**：仓库外的目录里跑会找不到根，报 `Usage` 并提示「在仓库里跑」。
这比「猜错了根、在错误的目录里编译」好得多。

### 5.3 纯的规划 + 不纯的执行：脚本自己也要有 example

`build.ths` 里**能纯的部分全部纯**，于是它们可以带 example，被
`thesis test tools/build.ths` 逐条跑：

| 纯函数（有 example） | 干的活 |
|---|---|
| `configure_command(cmake, source, build, llvm_dir) -> Text` | 拼出 `cmake -G Ninja -S … -B … -DCMAKE_BUILD_TYPE=Release -DLLVM_DIR=…` |
| `build_command(ninja, build, targets) -> Text` | 拼出 `ninja -C … <targets…>` |
| `pick_llvm(names) -> Option<Text>` | 从 `.llvm` 的目录名里挑第一个 `clang+llvm-*`（**这里用到 `path_match`**） |
| `env_of(lines, name) -> Option<Text>` | 从 `set` 的输出里取一个 `NAME=VALUE` 的值（**这里用到 `Env` 的形状**） |
| `msvc_ready(lines) -> Bool` | 输出里有没有 `INCLUDE=` 和 `LIB=` |
| `trim_end(s)` / `first_line(s)` | 去掉 `llvm-config --prefix` 输出尾部的 `\r\n` |

**这就是 7.6 对 ROADMAP §4 第二问的回答**（§6）：一个构建脚本，
它的**命令行是可被 example 钉住的纯值**，只有「真的去跑」这一步不纯。

### 5.4 构建目录

默认 `cpp/build`（和 `build.cmd` 一致）。要换就用环境变量
`THESIS_BUILD_DIR`（相对仓库根，或绝对路径）——**为什么是环境变量而不是
`--build-dir=` 参数**：`--` 开头的程序参数会被 `stripFlags` 当成 thesis 自己的
选项拦下（2.2 的已知限制），而 `--dry-run` 在 7.3 的放行名单里（它已经是
`workbench` 的选项）。用环境变量既绕开了这个限制，又**顺便用上了 `Env` 能力**。

---

## 6. 过 ROADMAP §4 的两问

### 6.1 「它让六条原则里的哪一条变弱了？」

**没有直接变弱，但有一处需要说清楚：**

`path_match` **必须是纯的**。如果把它做成能力形参（「要碰路径就得有 `Fs`」），
那么「没有能力参数的函数是纯的」这句话会变成「大部分函数都有能力形参」——
**原则本身还在，但它不再有区分力**。所以设计上明确：**只比较两个 `Text` 的内建
留在纯的一侧**；`fs_list` 那种「真的去问文件系统」的才要能力。

另一处风险是**脚本的签名变长**：`main` 有四个能力。这不是原则变弱，而是
「能碰什么看签名」的**代价**——一个能编 C++ 的构建脚本确实要碰这四样。
对照 `examples/greet.ths` 的 `fn main(out: Console)`：不需要的能力不写就是了。

### 6.2 「它有没有让『意图和例子进语法』这个卖点更强？」

**更强，而且这一包是它在「工程脚本」这个场景上的第一次真用：**

- `path_match` 与 `env_get` 都**可以**在 example 里钉住：
  前者纯（真值直接写），后者用 `fake_env_var(fake_env(), …)` 预置。
- `tools/build.ths` 的命令行是**纯函数的值**（§5.3），所以
  `configure_command(...)` 的 example 就是「这个脚本会跑哪条命令」的规格。
  **改一条命令行而 example 没跟着改，编译就失败**——`build.cmd` 做不到这件事。
- `main` 返回 `Result`（§5.1），所以「失败」也被写进类型，而不是靠
  `if errorlevel`：这是原则④（错误是值）在一个真实脚本里的样子。

---

## 7. 已知不做

| 不做 | 为什么 |
|---|---|
| **并行任务编排**（同时跑几条命令、依赖图、任务池） | 语言层的并发是 4.4/6.1 的 `spawn` / `join`，7.6 只做「串行步骤」。`build.ths` 的两步本来就是串行（配置 → 编译） |
| **增量构建判定**（哪些文件变了、要不要重编） | 归 **6.8**：那是「改一个包只重编那个包」的编译器问题，不是脚本问题。7.6 把「重不重要重编」整个交给 `ninja`，脚本只负责调它 |
| **shell 语法解析**（`&&`、管道、重定向、引号） | 命令行是**交给 shell 的文本**（§4.1）。自己在 thesis 里解析一遍就是第二套 shell 语义，两边迟早不一致 |
| **列全部环境变量**（`env_all`） | ① `build.ths` 不需要——`vcvars` 的变量是从**子进程的 stdout** 解析出来的，不是读自己的环境（§4.2）；② 三平台的枚举顺序、编码（Windows 的 `=C:` 伪变量、大小写不敏感）都不一致，做成 `List<Text>` 就要先把这些差异定死；③ 增加能力面却没有消费者 |
| **`env_set` / `env_remove`** | 写外部环境是另一个语义问题（父子进程、线程、CRT 副本）。§4.2 裁定 ③ 已经证明不需要它 |
| **`path_cwd`** | §5.2 裁定 ③ 用标记文件解决 |
| **`path_list` / `path_glob` 内建** | `fs_list` + `path_match` 已经能拼出来（§2.4 的例子）。加一个「列目录并按模式过滤」的内建只是把两行变成一行，却让「哪些内建要能力」这件事多一个含糊的成员 |
| **glob 的字符类 / 花括号 / 转义** | §2.2：只做三个通配符 |
| **`run_process` 的改进**（流式输出、喂 stdin、超时、信号） | 4.5 已如实记为未做，7.6 不需要；`build.ths` 每步都是「跑完再读」 |

---

## 8. 诊断码

**7.6 不新增诊断码。** 三处新规则全部落在**已有**的码上：

| 新规则 | 落在哪条码 |
|---|---|
| `env_get` 的旧 1 参数写法 | `T0413 WrongArgCount` + 提示「`env_get(env, name)`」 |
| 纯函数里调 `env_get` | `T0462 ImpureCall`（它现在真的进 `isIoBuiltinName` 了） |
| 把 `Env` 捕获 / 存起来 / 返回 | `T0461 CapabilityEscapes`（2.1 已覆盖，7.6 只是让 `Env` 有了消费者） |
| `path_match` 参数个数 / 类型错 | `T0413` / `T0414 ArgTypeMismatch` |

理由：7.6 没有引入**新的失败模式**——它把「环境」接进已有的能力规则，
把「匹配」写成一个和 `text_contains` 同形状的纯内建。**新增一条诊断码要能
指着一个新的「怎么改」**，这里没有。

---

## 9. 落地顺序

1. 本设计稿合入。
2. **先修 4.5 留在基线上的两处红**（`jit.cpp` 缺 4.5 的运行期符号 →
   `stdlib2` 失败；`PHASE-4.5.md` 里一个裸签名的 ```thesis 块 → `docs_blocks` 失败）。
   它们挡住「基线全绿」，而 7.6 的验收要求全绿。
3. `runtime/path_match.cpp` + `emit_automation.cpp` 的 `path_match` 发射 +
   类型层 + `imports.cpp` 内建名单 + `tests/automation.cpp` 的正反例。
4. `Env` 变真：`runtime/env.cpp`、`fake_env` 换成有状态的、`env_get(env, name)`、
   `isIoBuiltinName` 加 `env_get`、改 `examples/stdlib.ths` 与
   `fixtures/phase1/err-env-get-fallback.ths`、`tests/cli.cpp` 的提示文本。
5. `tools/build.ths`：先 `--dry-run`，再真的在**一个干净的构建目录**里配好并编出来。
6. 三平台：同一份 `.ths`，运行时判平台；`.github/workflows/` **只追加**一个
   三平台矩阵 job（本地只验 Windows，见 §10）。
7. `cpp/docs/automation.md` + `specs/verifications/PHASE-7.6.md` + `LANGUAGE.md`
   的增量一行（`path_match` 进内建名单、`env_get` 的签名）。

---

## 10. 三平台的如实说明（写在这里，验收也照抄）

本机只有 Windows。所以：

| 平台 | 这一步做到什么 |
|---|---|
| Windows | **完整验证**：`tools/build.ths` 真的把一个干净的构建目录配好、编出 `thesis.exe`，输出贴在验收记录里 |
| Linux / macOS | **写出但本地未跑**：`env_get(env, "OS")` 运行时判平台，POSIX 分支走 `bash -lc '<命令>'`。CI 里有一个三平台矩阵 job（`.github/workflows/` 只追加），但**本机跑不了它**——验收记录里会写「CI 未实际执行」 |

平台的判断规则（唯一一条）：`env_get(env, "OS") == Some("Windows_NT")` → Windows，
否则 POSIX。**这是启发式**：`OS` 是 Windows 自己设的变量，POSIX 上一般不存在。
它没有做成内建（`host_os()`）的理由是：那是一个「语言层知道自己在哪个 OS 上」
的入口，属于 8.x 的交叉编译与平台广度；7.6 只需要一个能跑对的分支，
判错了会立刻在「找不到 `vcvars64.bat`」或「找不到 `bash`」上暴露。