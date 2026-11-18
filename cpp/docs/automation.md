# 自动化（ROADMAP 7.6）

`specs/automation-design.md` 是设计稿。这一页讲**现在能写什么**——写的是「替掉 shell 脚本
和构建脚本」需要的那几样。

## 1. 子进程

来自 4.5，见 [stdlib2.md](stdlib2.md)：

```thesis
fn main(proc: Process, out: Console) -> Unit
  intent "跑一条命令，看退出码。"
  let step = run_process(proc, "ninja -C build")
  otherwise → match step
    Result.Err(e)     → println(out, "起不来")
    Result.Ok(output) → println(out, output.stdout)
```

**非零退出码是 `Ok`**，不是 `Err`——它是被调用程序的正常回答。脚本要自己决定
「这个退出码算不算失败」，而那正是调用方才知道的事。

**一个必须说清楚的限制**（设计稿 §4.1）：**只有 shell，没有 `execve`。**
`run_process` 每次都起一个新的 shell（Windows `cmd.exe /c`、POSIX `sh -c`），
所以：

- 命令是**字符串**，不是 argv 数组——引号与转义由 shell 解释；
- 上一次 `cd` 不影响下一次；
- 环境变量要显式传（见 §3）。

## 2. 路径匹配

```thesis
fn llvm_package(name: Text) -> Bool
  intent "7.6 真正需要的那个模式：仓库 .llvm 下的 clang+llvm-*。"
  example llvm_package("clang+llvm-23.1.5-x86_64-pc-windows-msvc") => true
  otherwise → path_match(".llvm/clang+llvm-*", name)
```

`path_match(pattern, path) -> Bool`。**只有三个通配符**（设计稿 §2.2）：

| 通配符 | 含义 |
|---|---|
| `?` | 正好一个码点，**不跨**分隔符 |
| `*` | 任意多个字符，**不跨**分隔符（一层就是一层） |
| `**` | 任意多个字符，**跨**分隔符 |

三条容易含糊、已经钉住的语义（设计稿 §2.3）：

1. **全串匹配**，不是「包含」。
2. **两个分隔符一视同仁**：模式里写 `\` 也能匹配 `/`，所以同一个例子在三个平台上
   给出同一个答案。目录枚举本身（2.3 的 `fs_list`）仍然只输出 `/`。
3. `**` 是「任意多个字符」，**不是**「零层或多层目录」——它不特殊对待 `a/**/b` 这种写法。

## 3. 环境

```thesis
fn var_of(env: Env, name: Text) -> Option<Text>
  intent "环境变量：未设置是 None，设为空串是 Some(\"\")。"
  example var_of(fake_env(), "NOPE") => None
  otherwise → env_get(env, name)

fn named(env: Env, name: Text) -> Text
  intent "未设置就给默认值——这就是 1.9 去掉 fallback 形参之后的写法。"
  example named(fake_env_var(fake_env(), "MODE", "fast"), "MODE") => "fast"
  otherwise → match env_get(env, name)
    Option.Some(v) → v
    Option.None    → "Release"
```

- `env_get(env: Env, name: Text) -> Option<Text>`。**未设置给 `None`、设为空串给
  `Some("")`**——这两个必须分开。
- **一定要带 `Env` 能力形参**：读环境是碰外部世界，纯函数里调它是 `T0462`。
- 假 `Env`：`fake_env()` / `fake_env_var(env, 名字, 值)`（**新增**，和 `fake_fs_file`
  同一个形状：假能力是输入）。

## 4. 用 thesis 重写构建脚本

`tools/build.ths` 就是这个工作包的验收：它替代 `cpp/build.cmd`。

```text
thesis run tools/build.ths                # 配好并编译（默认 cpp/build）
thesis run tools/build.ths --dry-run      # 只打印将要执行的命令行
thesis run tools/build.ths thesis         # 额外参数原样交给 ninja（目标名）
```

换构建目录用 `THESIS_BUILD_DIR` 环境变量。

三条形态上的决定（设计稿 §5）：

1. **`main` + 函数，没有顶层语句**（7.2 的规矩）。所以全部逻辑都能被 `thesis test` 跑。
2. **能纯的部分全纯**：拼命令行、挑 LLVM 目录、解析 `vcvars64.bat` 的 `set` 输出——
   这些函数带 `intent` 和 example，**改一条命令行而例子没跟着改就编译失败**。
   这就是「意图和例子进语法」在构建脚本上的落点。
3. **失败是值**：`main` 返回 `Result`，`Err` 带上「哪一步、那条命令、退出码、详情」；
   运行期打到 stderr、退出码 1。

**Windows 与 POSIX 的差别只有一个地方**：`is_windows(env)` 读 `OS=Windows_NT`。
Windows 每一步都用 `call vcvars64.bat >nul 2>&1 && <命令>` 包一层——因为
`vcvars64.bat` 改的是**它自己那个 cmd 进程**的环境，而 `run_process` 每次都起新 shell。
POSIX 走 `bash -lc '<命令>'`。

## 5. 已知不做

- **没有 argv 数组形式的外部调用**（只有 shell 字符串）。
- **没有并行任务编排**：命令一条一条跑。
- **没有增量构建判定**：那是 6.8。
- **不解析 shell 语法**：`&&`、管道、重定向都由被调的 shell 处理，thesis 这一侧看不见。
- `Env` 只能读，不能写（设环境变量不在这一包）。
