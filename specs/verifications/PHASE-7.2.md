# 工作包 7.2：单文件脚本

状态：**完成（2026-11-18）**。设计稿 [single-file-script-design.md](../single-file-script-design.md)
先于实现合入。

## 范围

ROADMAP §3 阶段 7 的 7.2：

> 一个 `.ths` 文件能直接执行；依赖写在文件头部，不需要 `thesis.toml`。
> **不加顶层语句**——脚本也是 `main` 加函数，否则就有了两种程序形态。

这一包加的不是「`thesis run foo.ths`」（那从 2.2 起就能用），而是**文件头部的依赖声明**：
`#!dep` 被解析、依赖被按内容哈希取用/命中缓存、公开名字进脚本的名字表。

## 做了什么

| 层 | 改动 |
|---|---|
| `package.h/cpp` | `ScriptDependency` / `ScriptHeader` / `readScriptHeader` / `scriptDependencyKey` —— 纯文本 → 结构，不碰文件系统、不调度 git |
| `codes.h` | 末尾追加 `T0473 ScriptDependency` / `T0474 ScriptDependencyMissing` |
| `cli.cpp` | `resolveScript` + `loadTarget` + `fetchScriptDependencies` 接到 `check` / `run`；新增 `thesis scripts`；`run` / `check` 认 `--offline` |
| `tests/script.cpp` | 新 CTest 目标 `script`，27 个用例 |
| `cpp/docs/scripts.md` | 用法页 |
| `LANGUAGE.md` §3.5.10 | 一小节 |

## 语法

```text
#!dep <git 地址> rev=<40 位小写十六进制> hash=sha256:<64 位小写十六进制> [as <键名>]
```

原文示例（`cpp/tests/script.cpp` 里造出来的那条）：

```thesis-sketch
#!dep C:/Users/…/Temp/thesis-script-…/textkit rev=4d68767f0da3d8704b82a3e0d13a696281d8eaa5 hash=sha256:08bc0fa5e0fe299794f35c5f726f326e34bbb7c1174c982162c8c82f9a312042

fn main(out: Console) -> Unit
  intent "用依赖里的函数算一下。"
  otherwise → println(out, text_from_int(half(9) + triple(4)))
```

### 为什么是注释

`#!dep` 是**注释**：词法层对 `#` 的处理是「吃到行尾」（`lexer.cpp` 的空白行判定与
注释跳过都在 `#` 处生效），所以这门语言的文法**一个字节都没改**。这正是
「不加顶层语句」那条约束的落点 —— 脚本仍然是「`main` 加函数」。

「头部区」的定义（从第一行到第一个既不是注释也不是空行的行）让「写在文件头部」
这句话可判定，同时让 `check` 能看见它。写在 `fn` 之后的 `#!dep` 报 `T0473`，
不是静默忽略。

## 验收清单（ROADMAP-DETAIL §8 7.2）

| 标准 | 结果 |
|---|---|
| ① 一个带依赖声明的 `.ths` 文件在干净的机器上一条命令跑起来 | ✅ `script_tests` 的 `one_command_runs_a_script_with_a_declared_dependency`：本地 `git init` 造依赖 → `thesis add` 拿 rev/hash → 写进脚本头 → `thesis run tool.ths` → 输出 `16`（`half(9)`+`triple(4)`）。**不联网**（地址是本地路径） |
| ② 第二次运行不联网 | ✅ 同一条用例的后半段：第一次跑完把**依赖仓库整个删掉**（模拟断网），再 `thesis run --offline`，仍然输出 `16`。第三次 `run`（不写 `--offline`）也通过 —— 命中缓存就不该去联网 |
| ③ 依赖声明写错时报带码的诊断 | ✅ `T0473` 的十三条错误形状逐条钉住（见下表）；`T0474`（依赖不是包）、`T0471`（离线无缓存）也各有一条端到端用例 |

### `T0473` 覆盖的错误形状

| 形状 | 用例名 |
|---|---|
| 缺 `rev=` | `header_rejects_every_broken_shape` / `缺 rev` |
| 缺 `hash=` | 同上 / `缺 hash` |
| `rev` 不是 40 位 | 同上 / `rev 不是 40 位` |
| `hash` 不是 `sha256:` | 同上 / `hash 不是 sha256` |
| `hash` 大写 | 同上 / `hash 大写` |
| 未知键 | 同上 / `未知键` |
| `registry=`（这一版不做） | 同上 / `registry` |
| `#!dep` 后面什么都没有 | 同上 / `#!dep 后面什么都没有` |
| `as` 没值 | 同上 / `as 没值` |
| `as` 的键名不合法（数字开头） | 同上 / `as 的键名不合法` |
| 同一个键两次 | 同上 / `同一个键两次` |
| 地址里的空格（不可表达） | 同上 / `地址里有空格（不可表达）` |
| 头部之外的 `#!dep` | `header_rejects_a_dep_after_the_header`（断言行号是 4） |

## 实现要点

- **取件路径和 4.2 是同一段代码。** `fetchScriptDependencies` 用 `cacheDir` /
  `ScratchDir` / `fetchGitVerifyOnly`，和 `cmdFetch` 共用。脚本没有自己的取件语义，
  它只是换了个「声明从哪来」。所以「第二次运行不联网」和「fetch 重复跑不联网」
  不会是两条各自演化的逻辑。
- **命中缓存也重新算哈希**（4.2 的规矩）：缓存目录被改过、磁盘坏了，只有这一步能发现。
- **先核对后落盘**：取到临时目录、算哈希、和声明核对，通过了才 rename 进
  `.thesis/packages/<hash>/`。缓存目录一旦存在就是「这些字节可信」。
- **缓存根往上找**：从脚本所在目录往上找第一个已有的 `.thesis`（最多 64 层）。
  所以 `tools/gen.ths` 用项目根那一份缓存，同一个依赖只存一份。
- **依赖公开名字直接可用，不需要 `import`。** `loadImports` 对非 entry 的包
  **不带名字前缀**地导出 —— 和 `thesis.toml` 项目里本地依赖的行为完全一致
  （`cpp/fixtures/packages/app` 的 `alpha_value()` 就是直接可调的）。
  这一条是设计稿 §5.1 定的：两套形状要是连这件事都不一样，「脚本也是 `main` 加函数」
  就只对了一半。
- **`thesis scripts` 是查询，不是校验**：只读头部、看缓存命中，不编译不取件不联网。
  缺失不算失败（退出码 0）；要失败用 `run --offline`。它上面的 `--offline` 明确拒绝
  而不是静默忽略。
- **`--offline` 写在文件之前**：文件之后的参数要原样交给被构建的程序
  （ROADMAP 2.2 标准①），把 `--offline` 从那里吃掉就等于改程序看到的东西。

## 实现过程中撞到的三件事

1. **粗筛只扫头部会漏诊断。** `hasScriptDependencies` 初版在遇到第一个非注释行时
   返回 false，于是写在 `fn` 之后的 `#!dep` 让整条脚本路径不触发 —— 设计稿 §3.4
   承诺的那条 `T0473` 永远到不了。改成扫全文（`find("#!dep")`）：筛宽了只会多解析
   一次，筛窄了会漏诊断。这个 bug 是被手跑 `late.ths` 抓到的，不是被单测抓到的 ——
   补的用例是 `header_rejects_a_dep_after_the_header`。

2. **`identifier()` 允许数字开头，而依赖键不能。** `as 1bad` 本来能过，但那个键要
   直接当 `import` 的别名用，而首字符是数字的名字不是标识符。`keyName` 比
   `identifier` 严一档。注意 `scriptDependencyKey`（推出来的键）遇到数字开头会补
   `dep_` 前缀 —— 那是「工具替你规范化」，而 `as` 是**人写的**，人写的就报错。

3. **`codes.h` 的宏行尾反斜杠。** 新码插在 `T0472` 之后、`T0474` 之前，所以
   `T0473` 那一行末尾必须也有 `\`，否则宏在第一行就结束，`enum class` 直接崩
   （表现为一串「DiagCode 未声明的标识符」）。

另外一条不是 bug，是**测试夹具的教训**：`ScriptHeader` 的地址不能有空格（空格是
字段分隔符），所以 `script_tests` 的 `asUrl` 在临时目录路径含空格时直接跳过并
打印原因，免得在别人的 `%TEMP%` 下神秘失败。

## 实测结果

```
$ ctest --test-dir build
100% tests passed, 0 tests failed out of 26        （main 基线 25，本包新增 script）

$ ./build/bin/thesis.exe test examples
737 个例子通过                                      （main 基线 737，一条没变）

$ ./build/bin/script_tests.exe ./build/bin/thesis.exe
script 自证：27 个用例全部通过

$ ./build/bin/thesis.exe codes
94 条诊断码；thesis explain T0101 看某一条的说明      （main 基线 92，本包 +2）

$ ./build/bin/thesis.exe explain T0473
T0473  脚本头的 #!dep 写得不对
…

$ ./build/bin/thesis.exe explain T0474
T0474  脚本声明的依赖取不到或不是包
…
```

`thesis test examples` 一条没变，是因为脚本头是**注释**：`examples/` 里的 737 条
一个字节都没改，而 `loadTarget` 对没有 `#!dep` 的文件直接走老的 `load`。

一次真实的手跑（依赖是本地仓库，全程不联网）：

```
$ thesis scripts tool.ths
ok    …/tool.ths
      缺失  textkit  4d68767f0da3…
            C:/Users/…/textkit
            sha256:08bc0fa5…

1 个脚本：1 个依赖不在缓存里

$ thesis run tool.ths
16

$ rm -rf …/textkit          # 模拟断网
$ thesis run --offline tool.ths
16

$ thesis scripts tool.ths
      缓存  textkit  4d68767f0da3…
1 个脚本：依赖都在缓存里
```

诊断渲染（`--error-format=short`）：

```
$ thesis check bad-norev.ths
…/bad-norev.ths:1:1: error[T0473]: 这一条 #!dep 缺 rev=

$ thesis check bad-late.ths
…/bad-late.ths:5:1: error[T0473]: 第 5 行的 #!dep 不在文件头部

$ thesis check notpkg.ths
…/notpkg.ths:1:1: error[T0474]: 脚本声明的依赖 bare 不是一个 thesis 包，里面没有 src/main.ths
```

## 过 ROADMAP §4 的两问

**第一问：它让六条原则里的哪一条变弱了？**

不变弱。它没有加任何新的表达式或语句形态 —— `#!dep` 是注释，脚本的内容仍然是
「`main` 加函数」。`import` 的语义、能力的传递、纯函数的保证一条都没动：依赖的
`src/main.ths` 按包入口的规则加载，纯函数依旧是纯的。

**第二问：它有没有让「意图和例子进语法」这个卖点更强？**

变强了一点，但只在边缘。被脚本引用的库只要写了 `intent` 和 `example`，就能用
`thesis test` 单独跑（它是 `.ths` 文件，`test` 认它）；而脚本头里的 `rev` + `hash`
让「我审过的那份规格」和「跑起来的那份实现」是同一串字节 —— 这是 4.2 的
`api-diff` 能起作用的前提，7.2 只是把它搬到了单文件上。

代价是：脚本本身没有地方写它的「意图」。一个 2000 行的脚本仍然有 `intent` 和
`example`，和普通 `.ths` 一字不差 —— 7.2 没有为脚本新增任何规格面的语法。

## 未在本包内完成

| 没做 | 理由 |
|---|---|
| **shebang 执行**（`./tool.ths`） | 操作系统的事，不是语言的事：Windows 没有 shebang，POSIX 上要 `thesis` 在 PATH 上并处理「解释器怎么找到自己」。而且它会诱导出「脚本可以没有 `main`」的期待 —— 正是这一包要拦的形态。之后单独评估，那时它是安装器问题 |
| **多文件脚本** | 同目录的 `import ./helpers` 已经能做。松散的「几个 `.ths` 兄弟文件」不再是单文件 —— 那种情况写一个 `thesis.toml` 目录才是对的形状 |
| **版本求解** | 4.2 就没有（依赖钉在提交上）。两条依赖要同一个包的两个提交时工具不裁决（键撞了 `T0473`）。求解器需要一张索引，而索引是注册表那一半的事 |
| **注册表形态**（`#!dep name version`） | 写 `registry=` 报 `T0473` 明说不在这一版 |
| **路径依赖**（`#!dep ../lib`） | 单文件里没有可复现的内容身份（改一个字节哈希就变，而没有声明可以核对）。共享代码用 `thesis.toml` + `path` 依赖 |
| **`thesis add` 回写脚本** | 那要改**作者的源码**；`add` 写 `thesis.toml` 是安全的（那是工具的账本）。一个会自动重写源码的工具，在 diff 里制造的是「我不记得我改过这里」 |
| **锁文件** | 脚本头本身就是锁：`rev` 和 `hash` 都在里面 |
| **全局缓存** | 4.2 §4 的理由照抄：全局缓存会让「离线能过」变成「我机器上碰巧有」 |
| **依赖自己的 `thesis.toml` 依赖** | **这是已知的洞。** 被脚本引用的库如果自己还有 `thesis.toml` 依赖，那部分不会被取 —— 脚本头里没有它们的声明。一个真的带包依赖的库被脚本引用时会缺名字。**触发条件是「库自己声明了 `thesis.toml` 依赖」，而且要到那时才会有正确的修法**：要么让脚本头能声明传递依赖（那就接近锁文件了），要么让依赖的依赖也走同一条 `#!dep` 解析（那要改包的加载路径）。两者都超出 7.2 |

## 三平台

本机是 Windows + MSVC 18 + LLVM 23.1.5 + Ninja。**三平台实测没有做** ——
那需要 CI runner，而仓库里还没有 CI（ROADMAP §5 的最后一条风险）。

不过这一包的形状对三平台是友好的：内容哈希的行尾归一（4.2 §3）让同一个依赖在
Windows（CRLF 检出）和 Linux（LF）上算出同一个哈希；`#!dep` 的解析接受 CRLF 与
BOM（`header_accepts_a_crlf_file_and_a_bom` 测了）；地址一律用 `/` 分隔；
`script_tests` 的 git 夹具用的是 `-C <路径>` 而不是改进程的工作目录。
