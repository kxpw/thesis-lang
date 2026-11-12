// 把前面几段串起来:源码 → 编译 → IR → 目标文件 → 可执行文件。
//
// 和 Rust 版最大的结构差别:IR 不再是字符串,而是内存里的 `llvm::Module`。
// 所以「编译一次」的产物是一个用完即弃的模块,`compileIR` 只在真要打印时
// 才把模块序列化成文本。
#pragma once

#include <string>
#include <vector>

#include "thesis/ast.h"
#include "thesis/lexer.h"
#include "thesis/examples.h"

namespace thesis {

struct Compiled {
  std::string file;
  std::vector<std::string> lines;
  std::vector<Token> tokens;
  Program program;
  // 警告也是结构化的一条：位置、提示、以及（可选）一个能直接应用的修复。
  // 形状统一之后，JSON 输出不需要另开一路。
  std::vector<Warning> warnings;
};

/// 词法 + 语法 + 规则检查。任何一步失败都抛带位置的 `ThesisError`。
/// 到这里为止不碰类型,也不碰 LLVM。
Compiled compileFrontend(const std::string &source, const std::string &file);

/// 类型推断 + IR 生成 + 序列化成文本。不碰磁盘。
///
/// 会原地把推断出来的类型写进 AST 节点(`Expr::ty`),所以参数不是 const。
std::string compileIR(Compiled &compiled);

/// `thesis check` 的后半段:推断 + 发射 + 校验,不出码、不链接,所以不需要 clang。
///
/// `check` 和 `test` 必须拒绝同一批程序(ROADMAP.md 阶段 0)。以前 `check` 只跑推断,
/// 发射器才会发现的问题(递归枚举的布局、顶层 const 的初值、没有输出格式的 example)
/// 要等到 `test` 才报 —— 而「check 通过」本来应该意味着「能编译」。
/// `examples` 包含同一批原始调用、期望值与所属函数,和 `runExamples` 使用同一顺序。
void checkBackend(Compiled &compiled, const std::vector<ExampleSpec> &examples);

/// 类型推断 + IR 生成 + 优化 + 出 `.obj`,再交给 clang 链成可执行文件。
/// 返回可执行文件的路径。`build` 和默认的 `run` 都走这条原生路径。
std::string buildExecutable(Compiled &compiled);

/// 实验性 JIT 实现；CLI 已禁用宿主入口，完成 IPC 身份校验和输出契约后再启用。
/// 类型推断 + IR 生成,然后把模块交给常驻 JIT 宿主执行。
/// 返回程序的退出码;宿主回的 stdout 已经原样写回终端了。
///
/// `arg0` 是 thesis.exe 自己的路径:宿主是同一个二进制的 `--jit-host` 模式。
int runInJit(Compiled &compiled, const std::string &arg0);

/// 跑完之后的清理:成功就把临时目录删掉,非 0 退出留着当现场。
void discardBuild(const std::string &exePath, int64_t exitCode);

/// 运行带类型的测试驱动。比较结果从独立二进制文件读取,stdout/stderr 保留为输出。
/// `examples` 必须引用原始 AST,发射器使用推断后的具体类型；不得按输出文本判等。
ExampleRun runExamples(Compiled &compiled, const std::vector<ExampleSpec> &examples,
                       bool leakCheck = false);

/// 先探一次工具链:没装 clang 是**环境问题**,不是这份程序的例子错了。
/// 命令入口在动手之前调这个,失败就直接整体退出。
void requireToolchain();

}  // namespace thesis
