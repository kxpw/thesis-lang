# 部署设计（阶段 6.6）

状态：**Windows 静态产物实测通过；Windows → Linux 交叉编译实测通到「静态可执行文件
在 Linux 上跑起来」，但「全部测试」仍是阻塞——Linux 原生 thesis 需要 Linux 版
LLVM 23，本机没有。容器只有 Dockerfile 与脚本，没有 Docker 可实测。**

验收记录：[verifications/PHASE-6.6.md](verifications/PHASE-6.6.md)。日期 2026-11-19。

ROADMAP-DETAIL 与 ROADMAP §8 给 6.6 的判据是两条：

1. 静态链接的单个可执行文件在空白容器里运行；
2. 从 Windows 交叉编译出的 Linux 产物通过全部测试。

本文逐条说明走到哪、证据在哪、剩下的卡在什么地方。**没有实测的一律标出来，
不拿脚本当通过。**

---

## 1. 支持矩阵

| 目标 | 机制 | 状态 | 证据 / 缺口 |
|---|---|---|---|
| Windows x64，`thesis build --static` | `clang -fms-runtime-lib=static` + 运行时库以 `/MT` 编出 | **实测** | 产物只导入 `KERNEL32.dll`，运行 `examples/main.ths` 输出 `hello, from thesis`（PHASE-6.6 §1） |
| Windows x64，默认 `thesis build` | clang 驱动对 MSVC 目标的默认值本来就是 `libcmt` | **实测** | 依赖与 `--static` 相同；开关的价值是把这个默认值写死（§2.3） |
| Windows 容器（Nano Server） | `deploy/windows/Dockerfile` | **脚本，未实测** | 本机没有 Docker / Windows 容器宿主 |
| Linux x64，Windows 交叉编译 | `deploy/cross-linux.sh` + Debian sysroot | **实测（单程序）** | `main.ths`、`collections.ths`、`text.ths`、`option.ths` 四个产物无 `NEEDED`，在 WSL Debian 13 里输出与 Windows 一致（PHASE-6.6 §3） |
| Linux x64，「全部测试」 | 需要 Linux 原生 thesis 跑 `ctest` 与 `thesis test examples/` | **阻塞** | 没有 Linux 版 LLVM 23.1.5；交叉产物只能逐个程序验证（§4.4） |
| Linux 容器（scratch） | `deploy/linux/Dockerfile` | **脚本，未实测** | 本机没有 Docker；产物本身已实测无动态依赖 |
| macOS 静态产物 | —— | **不支持** | 系统只提供动态 libSystem；`--static` 当场报错（`toolchain.cpp`） |

---

## 2. Windows：静态单可执行文件

### 2.1 产物由两段拼成

产物 = 编译器从 IR 生成的 `.obj` + 运行时静态库 `thesis_collections.lib`，由 clang 链接。

1. **编译期**：`cpp/CMakeLists.txt` 的全部目标用 MSVC 的 `/MT` 编译（`build.ninja`
   里是 `-MT`，运行时库的 `.lib` 里带 `RuntimeLibrary=MT_StaticRelease`、
   `DEFAULTLIB:LIBCMT`、`DEFAULTLIB:libcpmt`）。所以运行时库里没有 `__imp_`
   形式的 CRT 导入符号。实测：

   ```text
   $ llvm-readobj --coff-directives cpp/build/lib/thesis_collections.lib
   ... /FAILIFMISMATCH:"RuntimeLibrary=MT_StaticRelease" ... /DEFAULTLIB:"libcpmt" ...
       /DEFAULTLIB:"LIBCMT" /DEFAULTLIB:"OLDNAMES"
   ```

2. **链接期**：`Toolchain::link()` 在 `LinkMode::Static` 时加
   `-fms-runtime-lib=static`（clang 驱动对 MSVC 目标的有效开关）。这样即使换一份
   clang 发行版、或驱动默认值变了，承诺也不变。

`--static` 只作用于 `thesis build`。`run` / `test` 的临时产物不加：它们不需要
分发保证，保持原来的链接时间。缓存键分开（`exe` / `exe-static`），不会拿到
上一次动态 CRT 的旧产物。

### 2.2 实测依赖

```bash
# 把 examples/main.ths 放进一个最小项目
mkdir -p hello/src && cp examples/main.ths hello/src/main.ths
printf '[package]\nname = "hello"\n' > hello/thesis.toml

cpp/build/bin/thesis.exe build --static hello
llvm-objdump -p hello/build/hello.exe | grep "DLL Name"
hello/build/hello.exe
```

```text
built    ...\hello\build\hello.exe
         静态 CRT 链接（不依赖 VC++ 运行库）
DLL Name: KERNEL32.dll
hello, from thesis
```

产物 372,224 字节。仓库里的多包 fixture `cpp/fixtures/packages/app`（依赖 alpha、
文本与堆）同样只有 `KERNEL32.dll`，运行输出 `3`，退出码 0。

依赖审计脚本 `deploy/check-deps.sh` 把这条判据变成可执行检查：PE 只放行系统
DLL，ELF 要求没有 `NEEDED`。

```bash
THESIS_LLVM_BIN=<llvm>/bin deploy/check-deps.sh hello/build/hello.exe
#   KERNEL32.dll  [系统]
#   -> 只有系统 DLL          （退出码 0）
```

反向校验（证明脚本不是永远返回 0）：同一台机器上用
`clang++ -fms-runtime-lib=dll` 编的 hello 导入 `VCRUNTIME140.dll` 与六条
`api-ms-win-crt-*`，脚本逐个标成 `[非系统！]` 并退出 1。

`deploy/static-windows.cmd <项目目录>` 把「构建 → 审计 → 运行」串成一条命令，
实测通过。

### 2.3 为什么默认构建也是静态的，还要加开关

实测 `clang++ -### -static` 直接给出 `-defaultlib:libcmt`、`-defaultlib:oldnames`：
clang 对 MSVC 目标的默认 CRT 本来就是静态。但那只是驱动的实现细节；`--static`
把它写进 thesis 的接口，换成 clang-cl 或别的发行版时行为不变。默认构建是否
静态不由 thesis 承诺，分发时请显式写 `--static`。

---

## 3. 最小容器镜像

两个镜像都**只允许**产物自己进去。镜像里没有 thesis、没有 LLVM、没有 VC++
运行库；跑不起来就说明静态化没做到。

### 3.1 Windows：Nano Server

```bat
cpp\build\bin\thesis.exe build --static examples\hello
docker build -t thesis-hello -f deploy\windows\Dockerfile ^
  --build-arg APP=hello.exe examples\hello\build
docker run --rm thesis-hello
```

- 需要 Windows 容器宿主（Windows 10/11 Pro 以上或 Windows Server），amd64，
  宿主版本与镜像 tag 匹配。
- `nanoserver` 不带 VC++ 运行库，所以「容器里能跑」是静态 CRT 的真实检验。
- **本机无 Docker，未实测。**

### 3.2 Linux：scratch

```bash
LINUX_SYSROOT=<含 usr/ 的目录> deploy/cross-linux.sh examples/main.ths build-cross-linux
docker build -t thesis-linux-static -f deploy/linux/Dockerfile build-cross-linux
docker run --rm thesis-linux-static
```

`scratch` 里连 libc 和动态加载器都没有；能启动就等价于「完全静态」。产物无
`NEEDED` 已实测（§4），镜像本身**未实测**。

---

## 4. Windows → Linux 交叉编译

### 4.1 原理

`thesis emit` 产出的 IR 目标无关，clang 23 自带 Linux 后端。缺的只是 Linux 的
CRT、libc/libstdc++ 静态库和头文件——一个 sysroot。

### 4.2 sysroot 从哪来

两种方式，产物都只要 `usr/`：

1. **WSL（本机实际走的这条）**，Debian/Ubuntu 自带 glibc 静态库与 libstdc++：

   ```bash
   # 在 WSL 里、仓库根目录
   bash deploy/linux/export-sysroot-wsl.sh /mnt/c/tmp/sysroot.tar.gz
   # 在 Windows 上
   mkdir C:\tmp\sysroot && tar -xzf C:\tmp\sysroot.tar.gz -C C:\tmp\sysroot
   ```

   脚本用 `cp -aL` 解引用符号链接：Windows 的 `tar` 默认建不了链接，而
   `/usr/include/x86_64-linux-gnu/asm`、`c++/14` 里全是链接。实测导出 86 MB
   （GCC 14）。

2. **Docker**：`deploy/linux/Dockerfile.sysroot`（Debian bookworm + libc6-dev +
   libstdc++-12-dev），把 `/usr` 导出。未实测。

sysroot 至少要有：

- `usr/include/`：glibc 与 libstdc++ 头文件；
- `usr/include/x86_64-linux-gnu/`：multiarch 头（`bits/wordsize.h` 等）——
  Windows 上的 clang 不会自动加，脚本显式 `-isystem`；
- `usr/lib/x86_64-linux-gnu/`：`crt1.o`、`crti.o`、`crtn.o`、`libc.a`、`libm.a`；
- `usr/lib/gcc/x86_64-linux-gnu/<ver>/`：`crtbeginT.o`、`crtend.o`、
  `libstdc++.a`、`libgcc.a`、`libgcc_eh.a`。

**踩过的坑**：`libm.a` 是链接脚本，里面写绝对路径 `/usr/lib/...`。`--sysroot`
必须指向**含 `usr/` 的根**，不能指向 `usr/` 本身；否则 lld 报
`cannot find /usr/lib/x86_64-linux-gnu/libm-2.41.a inside <sysroot>/usr`。

### 4.3 脚本

```bash
THESIS=cpp/build/bin/thesis.exe \
CROSS=<llvm>/bin/clang++.exe \
LINUX_SYSROOT=C:/tmp/sysroot \
  deploy/cross-linux.sh examples/main.ths build-cross-linux
```

| 段 | 动作 | 缺条件时的退出码 |
|---|---|---|
| 1 | `thesis emit` → IR → `clang --target=x86_64-linux-gnu -c` → ELF `.o` | 1 |
| 2 | 交叉编译 `cpp/runtime/*.cpp`（15 个） | 3（sysroot 不全，打印缺的清单）/ 4 |
| 3 | `-static` 链接 `prog` | 5 |
| 4 | `deploy/check-deps.sh`（要求无 `NEEDED`） | 6 |
| 运行 | `LINUX_RUNNER` 设置时执行 | 7 |

实测结果（2026-11-19）：

```text
$ deploy/cross-linux.sh examples/main.ths build-cross-linux
[4/4] 依赖审计（要求没有 NEEDED）
== build-cross-linux/prog
   （无 NEEDED：完全静态）
完成: build-cross-linux/prog（完全静态的 Linux x86-64 可执行文件）

# 在 WSL Debian 13 里运行
prog: ELF 64-bit LSB executable, x86-64 ... statically linked, for GNU/Linux 3.2.0
hello, from thesis
```

四个例子的 Linux 产物输出与 Windows 原生 `run --aot` 的输出逐字节一致
（`main`、`collections`、`text`、`option`，见 PHASE-6.6 §3）。

### 4.4 「通过全部测试」还差什么

交叉编译只覆盖了「单个程序能编、能跑」。ROADMAP 6.6 的判据是**全部测试**：

- 需要 Linux 原生的 `thesis`（`cpp/build.sh` + Linux 版 LLVM 23.1.5）；
- 用它跑 `ctest` 与 `thesis test examples/`（当前基线 1025 例）；
- 交叉产物与该原生产物的输出逐字节一致。

本机没有 Linux 版 LLVM，WSL 里只有 clang 19，语言后端对不上。这不是
`cross-linux.sh` 能补的：**这一条仍然是阻塞，不能在验收表里打勾。** 留给有
Linux runner 的工作包（阶段 8.3，或平台工作包）。

---

## 5. CLI 接口

```text
thesis build [--static] <项目目录>
```

- `--static` 可以写在项目目录前后；build 只接受一个位置参数（多写参数报错，
  不再静默忽略）。`--help` 的选项表里有一行。
- 静态链接成功时多打印一行 `静态 CRT 链接（不依赖 VC++ 运行库）`。
- macOS 上 `--static` 直接报错「macOS 不提供静态 libSystem」，不静默退回动态。
- `cli_tests` 新增一例：`build --static` 成功产出且带那行提示。

---

## 6. 未实现项

| 项 | 说明 | 归属 |
|---|---|---|
| Linux 原生构建与全部测试 | 见 §4.4；需要 Linux 版 LLVM 23 | 8.3 / 平台工作包 |
| `--target` / `--sysroot` 进 CLI | 交叉编译现在靠 `thesis emit` + 外部 clang；目标平台还不由 thesis 决定 | 8.3 |
| 容器 CI | Windows 容器 job 与 Linux 交叉 job 都还没有；本机无法预演 | CI |
| 镜像瘦身 / 非 root / 只读根 | 当前镜像只验证「能启动」，不是生产运行时 | 后续 |
| 把 lld 与 CRT 一起发 | 2.8 单文件安装要「装一个文件就能用」，需要随包带 `lld` 和 MSVC CRT | 2.8 |
| macOS 静态产物 | 技术上不可行（动态 libSystem），文档明确不做 | —— |
| 包级交叉编译 | `thesis emit` 目前只接受单个入口文件；多包项目要等 CLI 的 `--target` | 8.3 |

---

## 7. 复现命令

```bash
# 1. 构建编译器
cd cpp && cmd //c build.cmd thesis && cd ..

# 2. Windows 静态产物 + 依赖审计 + 运行
mkdir -p hello/src && cp examples/main.ths hello/src/main.ths
printf '[package]\nname = "hello"\n' > hello/thesis.toml
deploy/static-windows.cmd hello

# 3. Linux 交叉编译（sysroot 见 §4.2）
export THESIS=cpp/build/bin/thesis.exe
export CROSS=F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc/bin/clang++.exe
export LINUX_SYSROOT=C:/tmp/sysroot
deploy/cross-linux.sh examples/main.ths build-cross-linux
```
