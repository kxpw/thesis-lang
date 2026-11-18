# 工作包 7.6：自动化

状态：**完成（2026-11-18）**，**三个平台里只有 Windows 实跑过**（见 §5）。
设计稿 [automation-design.md](../automation-design.md) 先于实现合入。

## 范围

ROADMAP §3 阶段 7 的 7.6：「子进程、路径匹配、环境——让它能替掉 shell 脚本和构建脚本」。
验收：**把仓库自己的 `build.cmd` 用 thesis 重写并在三个平台上用起来。**
依赖 4.5（子进程）。

## 1. 落地的东西

| 能力 | 形状 |
|---|---|
| **子进程** | 复用 4.5 的 `run_process(proc, command)`（**只有 shell，没有 `execve`**） |
| **路径匹配** | `path_match(pattern, path) -> Bool`，**只有三个通配符**：`?`（一个码点、不跨分隔符）、`*`（任意多字符、不跨）、`**`（跨分隔符） |
| **环境** | `Env` 从占位名变成**真能力**：`env_get(env, name) -> Option<Text>`（未设置 `None`、空串 `Some("")`）；新增 `fake_env_var(env, 名字, 值)` |

三条钉住的语义（设计稿 §2.3）：**全串匹配**（不是「包含」）；**两个分隔符一视同仁**
（模式写 `\` 也匹配 `/`，所以例子与平台无关）；`**` 是「任意多个字符」，
**不是**「零层或多层目录」。

`Env` 与 `Process` 都在 `isIoBuiltinName` 那张表里 → 纯函数里调它们是 `T0462`。

## 2. 核心交付：`tools/build.ths`

用法（脚本自己也是 `main` + 函数，**没有顶层语句**，见 7.2 的规矩）：

```text
thesis run tools/build.ths                # 配好并编译（默认 cpp/build）
thesis run tools/build.ths --dry-run      # 只打印将要执行的命令行
thesis run tools/build.ths thesis         # 额外参数原样交给 ninja（目标名）
```

三条形态上的决定（设计稿 §5）：

1. **能纯的部分全纯**：拼命令行、挑 LLVM 目录、解析 `vcvars64.bat` 的 `set` 输出——
   这些函数带 `intent` 和 example。**改一条命令行而例子没跟着改就编译失败**，
   这是「意图和例子进语法」在构建脚本上的落点。
2. **失败是值**：`main` 返回 `Result`，`Err` 带上「哪一步、那条命令、退出码、详情」；
   运行期打到 stderr、退出码 1。
3. **Windows 与 POSIX 的差别只有一个地方**：`is_windows(env)` 读 `OS=Windows_NT`。
   Windows 每一步用 `call vcvars64.bat >nul 2>&1 && <命令>` 包一层——因为
   `vcvars64.bat` 改的是**它自己那个 cmd 进程**的环境，而 `run_process` 每次都起新 shell。
   POSIX 走 `bash -lc '<命令>'`。

## 3. 实测：`tools/build.ths` 真的替代了 `build.cmd`

**`--dry-run`**（真实输出）：

```text
[cmake] (dry-run) call "E:\Microsoft Visual Studio\18\BuildTools/VC/Auxiliary/Build/vcvars64.bat" >nul 2>&1 && cmake -G Ninja -S cpp -B cpp/build -DCMAKE_BUILD_TYPE=Release -DLLVM_DIR=F:\thesis-lang\.llvm\clang+llvm-23.1.5-x86_64-pc-windows-msvc/lib/cmake/llvm
[ninja] (dry-run) call "E:\Microsoft Visual Studio\18\BuildTools/VC/Auxiliary/Build/vcvars64.bat" >nul 2>&1 && ninja -C cpp/build
```

它自己找到了 VS（`vswhere` + `Microsoft.VisualStudio.Component.VC.Tools.x86.x64`）与
仓库内的 LLVM，命令行与 `build.cmd` 一致。

**真跑一次**（`THESIS_BUILD_DIR=cpp/build-76check`，**一个全新的空构建目录**）：

```text
[cmake] call "...\vcvars64.bat" >nul 2>&1 && cmake -G Ninja -S cpp -B cpp/build-76check -DCMAKE_BUILD_TYPE=Release -DLLVM_DIR=.../lib/cmake/llvm
[cmake] ok
[ninja] call "...\vcvars64.bat" >nul 2>&1 && ninja -C cpp/build-76check
[ninja] ok
```

**121 秒**，从零配置到编译出 `thesis.exe`（69 076 480 字节）。
这是「用 thesis 重写构建脚本」这句话在 Windows 上的实证。

## 4. 回归与测试

| 项 | 结果 |
|---|---|
| `ctest` | **30/30 通过**（基线 29 + 新增 `automation`） |
| `thesis test examples` | **1025 条通过**（基线 1004 + `automation.ths` 的 21） |
| `automation` 目标 | 路径匹配正反例、`Env` 真假两条路、`build.ths` 的 `--dry-run` |

**一个真实的发现**：`examples/automation.ths` 一开始**末尾少一个换行**，于是
3.4 的 CI 把关点（`everyExampleIsFormatted`）让它失败。测试进程的表现是
**`0xC0000409` 且一行输出都没有**——因为未捕获的 `require` 走到 `std::terminate`，
而 MSVC 的 `terminate` 用 `__fastfail`，退出码就是这个数，**不是**栈溢出。
这一条值得记下来：以后看到 `0xC0000409` 而没有输出，先怀疑「未捕获异常」，
不要先去查栈。

## 5. 三个平台：只有 Windows 实跑过

- **Windows**：§3 的两次真实运行就是证据。
- **Linux / macOS**：`tools/build.ths` 的 POSIX 分支（`bash -lc`）**写好了但没有跑过**——
  本机没有这两个平台，也没有 runner。
- 交付了 `.github/workflows/automation.yml`（三平台矩阵，**只追加，不动 `windows.yml`**）。
  **它没有在 CI 上跑过**：远端 CI 的验收状态与 1.0 一样，仍待远端。

**所以「在三个平台上用起来」这句话只完成了三分之一。** 说它「完成」是指
**代码与 CI 编排完成、Windows 实证**，不是三平台都验过。

## 6. 没有做的

- Linux / macOS 的实跑（§5）。
- **没有 argv 数组形式的外部调用**（只有 shell 字符串）。
- **没有并行任务编排**：命令一条一条跑。
- **没有增量构建判定**（归 6.8）。
- **不解析 shell 语法**：`&&`、管道、重定向都由被调的 shell 处理。
- `Env` 只能读，不能写。
