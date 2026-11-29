// thesis 命令行。
//
// ```text
// thesis check  <文件或目录>     只做词法/语法/规则检查
// thesis test   <文件或目录>     跑所有 example
// thesis run    <文件>           执行 main
// thesis emit   <文件>           打印 LLVM IR
// thesis tokens <文件>           打印 token 流（调试用）
// thesis ast    <文件>           打印 AST（调试用）
// ```
//
// 输出格式和旧的 JS / Rust 版逐字节一致；只有颜色不同——只在 TTY 上着色。
#pragma once

#include <ostream>
#include <string>
#include <vector>

namespace thesis {

/// 跑完整个命令行,返回进程退出码。错误在这里变成红字诊断,不会往外抛。
int mainCli(const std::vector<std::string> &argv);

/// 在给定栈大小的线程上跑整个命令行,返回要给操作系统的退出码。
int cliExitCode(int argc, char **argv, unsigned stackBytes);

/// `thesis new <目录>`（2.8）：生成 `thesis.toml` 与一个可运行、可测的
/// `src/main.ths`。单独一个编译单元，只为了让 `cli.cpp` 不再变长。
int cmdNew(const std::vector<std::string> &args, std::ostream &out);

}  // namespace thesis
