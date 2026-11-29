// P0-4：调试信息开关。
//
// 单独一个头文件，只装一句声明：`codegen.h` 会带进 LLVM 头，而 `windows.h`
// 的 `min` / `max` 宏和 LLVM 的 `std::min` 不共存（`cli.cpp` 两个都要用）。
// 需要这个开关的文件引这一个就够了。
#pragma once

namespace thesis {

/// 要不要发 DWARF / CodeView 调试信息。判据是环境变量 `THESIS_DEBUG_INFO`
/// （非空且不是 `0` 就开）**或**命令行 `-g` / `--debug`。不开的时候发射器一条 `!dbg` 都不生成，产物与以前
/// 逐字节相同；开了之后每个用户函数有 `DISubprogram`、每条指令带源码行号，
/// `lldb` 能按行断点，Windows 上链接器还会写出 PDB。
bool debugInfoEnabled();

/// `-g` / `--debug` 的命令行开关。和环境变量是「或」的关系：任一打开就发。
/// 只应该由 CLI 在解析参数时调用一次。
void setDebugInfoEnabled(bool enabled) noexcept;

}  // namespace thesis
