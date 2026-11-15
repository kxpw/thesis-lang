# 工作包 2.7：平台（Linux + Windows，macOS 按决定不做）

状态：**部分完成（2026-11-15）**。Windows 侧完成并验证；Linux 侧**卡在三个明确的
编译问题**上，逐条记在下面。

## 已完成

| 项 | 结果 |
|---|---|
| `build.cmd` 里的写死路径 | ✅ 四处全部换成本机发现：`vswhere` 问 VS 安装位置、优先用 VS 自带的 CMake/Ninja、`LLVM_ROOT` → 仓库内 `.llvm\clang+llvm-*`（通配）→ `PATH` 上的 `llvm-config`；`LLVM_DIR` 兼容「指向前缀」和「指向 llvm 的 cmake 目录」两种写法。**实测 Windows 构建仍然成功** |
| `cpp/build.sh` | ✅ 新增。同样不写死路径：`LLVM_DIR` → `LLVM_ROOT` → `llvm-config --prefix` → `/usr/lib/llvm-*/lib/cmake/llvm` 里版本最高的那个；产物目录默认 `cpp/build-posix/`（**不是** `cpp/build/`），因为同一份工作区里 Windows 与 Linux 两个 CMake 缓存混用会让 CMake 直接拒绝配置 |
| macOS | 按决定不做 |

## Linux 侧卡住的三处（都不是「再调一下就好」）

1. **`cpp/runtime/trap.cpp:57`：`std::_setjmp` 在 POSIX 上不存在。**
   MSVC 提供 `_setjmp`，glibc 只有 `setjmp`。要加一层平台别名
   （`_WIN32` 用 `std::_setjmp`，其余用 `::setjmp`），`std::longjmp` 同理。
2. **`cpp/runtime/memory.cpp:31`：`std::strcmp` 没包含 `<cstring>`。**
   MSVC 经由别的头间接带进来了，GCC 不带。
3. **`cpp/src/thesis/codegen.cpp:72 / 75 / 83`：LLVM 19 与 23 的 API 不同。**
   `TargetRegistry::lookupTarget` 在 19 上收 `StringRef`，代码里传的是
   `llvm::Triple`。仓库针对的是 LLVM 23 的官方 Windows 预编译包；要支持 Linux
   就得先把这几处改成两版都能用的写法（或者把 Linux 的最低 LLVM 版本也定成 23）。

第 3 条是真正的成本：它不是一处笔误，而是「LLVM 的 C++ API 不稳定」这件事的
第一次付款。定法只有两条：

- 把 Linux 的 LLVM 版本也钉到 23（Ubuntu 24.04 的 `llvm-23` 包或官方 apt 源）；
- 或者在这几处写版本分支（`LLVM_VERSION_MAJOR`），代价是每遇到一个 API 变动就多一处分支。

## 未完成

- 上面三处的修复与 Linux 侧 `ctest` + `thesis test examples` 的通过记录。
- `.github/workflows/linux.yml`（等 Linux 构建能过再加，否则 CI 天生是红的）。
- **标准②**（同一份 example 在三平台上的测试报告逐字节相同）与**标准④**（换一台
  没装过任何东西的机器从零构建）都需要 Linux 侧先绿。

## 实测结果

- Windows：`build.cmd` 发现式路径 → 构建成功，`ctest` **18/18**，
  `thesis test examples` **585 例**。
- Linux：`./build.sh` 找到 `/usr/lib/llvm-19/lib/cmake/llvm`、配置成功，
  编译在 `trap.cpp` / `memory.cpp` / `codegen.cpp` 三处报错（见上）。
