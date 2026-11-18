# 工作包 6.6：部署

状态：**部分完成（2026-11-19）**。Windows 静态产物与 Windows → Linux 交叉编译
**实测**；容器镜像只有脚本；「Linux 产物通过全部测试」**阻塞**并如实标出。
设计稿 [deploy-design.md](../deploy-design.md)。

本文的每一节都按证据类型标注：**实测**（本机跑过、附输出）、**脚本**（文件在、
没条件跑）、**设计**（只有决定和理由）。

环境：Windows，MSVC 14.51 + LLVM 23.1.5（外部 clang/lld），CMake/Ninja 并行度 2。
WSL 里有 Debian 13（x86-64，GCC 14，clang 19——**不是** 23，所以不能拿来跑
Linux 原生 thesis）。

---

## 1. Windows 静态单可执行文件（实测）

### 1.1 改动

- `Toolchain::link` 新增 `LinkMode { Dynamic, Static }`；`Static` 在 Windows 上加
  `-fms-runtime-lib=static`，在 GNU 目标上加 `-static`，在 macOS 上抛
  「macOS 不提供静态 libSystem」而不是静默退回。
- `thesis build [--static] <项目目录>`；缓存键分开（`exe` / `exe-static`）。
- `deploy/check-deps.sh`（依赖审计）、`deploy/static-windows.cmd`（构建+审计+运行）。

### 1.2 静态构建 + 运行 `examples/main.ths`

```text
$ cpp/build/bin/thesis.exe build --static hello
built    C:\Users\...\hello\build\hello.exe
         静态 CRT 链接（不依赖 VC++ 运行库）
$ llvm-objdump -p hello/build/hello.exe | grep "DLL Name"
    DLL Name: KERNEL32.dll
$ hello/build/hello.exe
hello, from thesis
```

- 产物 372,224 字节，导入表只有 `KERNEL32.dll`。
- 默认 `thesis build`（不加开关）依赖相同：`KERNEL32.dll`。默认就静态是 clang
  驱动对 MSVC 目标的实现细节，`--static` 把它写死为承诺。

### 1.3 多包 fixture

`cpp/fixtures/packages/app`（依赖 alpha、文本、堆）静态构建：

```text
$ cpp/build/bin/thesis.exe build --static packages/app
built    ...\packages\app\build\app.exe
$ llvm-objdump -p packages/app/build/app.exe | grep "DLL Name"
    DLL Name: KERNEL32.dll
$ packages/app/build/app.exe
3
```

退出码 0。

### 1.4 为什么静态 CRT 真的进来了

`cpp/CMakeLists.txt` 的全部目标以 `/MT` 编译，运行时库的指令表里是
`RuntimeLibrary=MT_StaticRelease`：

```text
$ llvm-readobj --coff-directives cpp/build/lib/thesis_collections.lib
... /FAILIFMISMATCH:"RuntimeLibrary=MT_StaticRelease" ...
    /DEFAULTLIB:"libcpmt" ... /DEFAULTLIB:"LIBCMT" /DEFAULTLIB:"OLDNAMES"
```

### 1.5 审计脚本与反向校验

```text
$ THESIS_LLVM_BIN=<llvm>/bin deploy/check-deps.sh hello/build/hello.exe
== ...\hello.exe
   KERNEL32.dll  [系统]
   -> 只有系统 DLL                       # 退出码 0
```

反向校验：同一台机器上 `clang++ -fms-runtime-lib=dll` 编出的 hello 导入
`VCRUNTIME140.dll` + 六条 `api-ms-win-crt-*`，脚本全部标 `[非系统！]`，退出码 1。
说明脚本确实会失败，不是永远 0。

`deploy/static-windows.cmd` 的完整实测输出：

```text
$ deploy\static-windows.cmd ...\hello
built    ...\hello\build\hello.exe
         静态 CRT 链接（不依赖 VC++ 运行库）
== ...\hello\build\hello.exe
   KERNEL32.dll  [系统]
   -> 只有系统 DLL
hello, from thesis                       # 退出码 0
```

---

## 2. 最小容器镜像（脚本，未实测）

新增：

| 文件 | 内容 |
|---|---|
| `deploy/windows/Dockerfile` | `FROM nanoserver:ltsc2022`，`COPY` 静态产物，无 VC++ 运行库 |
| `deploy/linux/Dockerfile` | `FROM scratch`，`COPY` 静态产物 |
| `deploy/linux/Dockerfile.sysroot` | Debian bookworm 装 `libc6-dev libstdc++-12-dev gcc g++`，用于导出 sysroot |

**未实测**：本机 `docker` 与 `podman` 都不存在（`command -v` 均失败），也没有
Windows 容器宿主。容器里「能不能跑」目前只能由静态依赖证据间接支持
（§1、§3.3），**不写成通过**。

---

## 3. Windows → Linux 交叉编译（实测到单程序，全部测试阻塞）

### 3.1 sysroot 来源

用 WSL 的 Debian 13：

```bash
# WSL 内
bash deploy/linux/export-sysroot-wsl.sh /mnt/c/tmp/sysroot.tar.gz
# Windows 上
tar -xzf sysroot.tar.gz -C C:/tmp/sysroot
```

导出 86 MB（GCC 14）。脚本用 `cp -aL` 解引用链接（Windows tar 建不了符号链接；
`asm/`、`c++/14` 里全是链接）。实测导出成功。

### 3.2 流水线

```bash
THESIS=cpp/build/bin/thesis.exe \
CROSS=<llvm>/bin/clang++.exe \
LINUX_SYSROOT=C:/tmp/sysroot \
  deploy/cross-linux.sh examples/main.ths build-cross-linux
```

实测输出：

```text
[1/4] thesis emit + clang++.exe -c
[2/4] 交叉编译 cpp/runtime/*.cpp
[3/4] -static 链接
[4/4] 依赖审计（要求没有 NEEDED）
== build-cross-linux/prog
   （无 NEEDED：完全静态）
完成: build-cross-linux/prog（完全静态的 Linux x86-64 可执行文件）
```

`file`（WSL 内）：

```text
ELF 64-bit LSB executable, x86-64, version 1 (SYSV), statically linked,
for GNU/Linux 3.2.0, not stripped
```

**踩坑记录**：Debian 的 `libm.a` 是链接脚本，内含绝对路径
`/usr/lib/x86_64-linux-gnu/libm-2.41.a`；`--sysroot` 必须指向**含 `usr/` 的根**，
指向 `usr/` 本身会报 `cannot find ... inside <sysroot>/usr`。multiarch 头目录
（`usr/include/x86_64-linux-gnu`）要显式 `-isystem`，Windows 上的 clang 不会自己加。

### 3.3 四个产物在 Linux 上运行（实测）

`deploy/cross-linux.sh` 对四个例子各产出一个 ELF，在 WSL Debian 13 里运行，
stdout 与 Windows 原生 `thesis run --aot`（剔除 `warning:` 行）逐字节一致：

| 例子 | Linux 退出码 | stdout 与 Windows 一致 |
|---|---|---|
| `examples/main.ths` | 0 | 一致（`hello, from thesis`） |
| `examples/collections.ths` | 0 | 一致（无输出） |
| `examples/text.ths` | 0 | 一致（`hi thesis, 1`） |
| `examples/option.ths` | 0 | 一致（`finished`） |

每个产物都通过 §1.5 的审计：无 `NEEDED`。

### 3.4 「全部测试」：阻塞，未通过

ROADMAP 6.6 的判据是「从 Windows 交叉编译出的 Linux 产物**通过全部测试**」。
当前只做到「四个例子能编、能跑、输出一致」。要闭环还缺：

- Linux 原生的 `thesis`（`cpp/build.sh` + Linux 版 LLVM 23.1.5）——本机没有，
  WSL 里是 clang 19，不能编译这个后端；
- 用它跑 `ctest` 与 `thesis test examples/`（基线 1025 例），并与交叉产物逐字节比对。

这一条**没有打勾**，留给阶段 8.3 或平台工作包。`deploy/cross-linux.sh` 只承诺
「一个入口文件 → 一个完全静态的 ELF」，不承诺测试套件。

---

## 4. `--static` 接口与回归（实测）

```text
$ thesis --help | grep static
  build    构建项目到 build/（--static 用静态 CRT，产物可分发）
  --static                          build 用静态 CRT 链接（产物不依赖 VC++ 运行库）

$ thesis check --static examples/main.ths
<input>: 未知选项 --static
  hint: thesis --help 看全部选项          # 退出码 1（开关只属于 build）
```

回归：

| 项 | 结果 |
|---|---|
| `ctest -R "^cli$"` | 通过（最终一次 215.04 s，包含一次静态构建），其中新增 `build --static` 用例 |
| `ctest -R "^unit$"` | 通过（7.07 s） |
| `thesis test examples` | **1025 个例子通过**（与基线一致） |

`cli_tests` 新增断言：`build --static <fixture 项目>` 退出码 0 且输出里有
「静态 CRT」。

---

## 5. 未完成 / 未实测清单

| 项 | 类型 | 说明 |
|---|---|---|
| Windows Nano Server 镜像实跑 | 脚本 | 本机无 Docker/Windows 容器宿主 |
| Linux scratch 镜像实跑 | 脚本 | 本机无 Docker |
| Linux 交叉产物「通过全部测试」 | 阻塞 | 缺 Linux 版 LLVM 23 原生 thesis（§3.4） |
| macOS 静态产物 | 设计 | 系统只有动态 libSystem，`--static` 明确报错 |
| 包级交叉编译 | 未实现 | `thesis emit` 目前只收单入口文件 |
| 容器 CI | 未实现 | 无 Windows 容器 job / Linux 交叉 job |
