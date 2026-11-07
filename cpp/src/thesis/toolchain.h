// 剩下的那一步外部工具:链接。
//
// 代码生成已经搬进进程里(LLVM C++ API),只剩「把 .obj 和 CRT 链成可执行文件」
// 这一步还得靠外部链接器。选 `clang` 而不是 `link.exe`:它有 LLVM 发行版就自带,
// 三个平台同一套调用,不用探测 MSVC / Xcode / ld 各自的路径。
//
// 查找顺序:
//   1. 环境变量 `THESIS_LLVM_BIN`(指向 bin 目录,优先级最高,方便测试多版本)
//   2. PATH
//   3. 几个常见的安装位置
#pragma once

#include <string>
#include <vector>

namespace thesis {

struct Toolchain {
  std::string clang;

  /// 找不到时抛 `ThesisError`,错误里点明缺的是什么、去哪装。
  static Toolchain find();

  /// `.obj` → 可执行文件。
  void link(const std::string &objPath, const std::string &exePath) const;
};

/// 子进程的输出。
struct ProcResult {
  std::string stdoutText;
  std::string stderrText;
  int code = -1;
};

/// 跑一个程序并**捕获** stdout/stderr(给 `test` 用:要比对输出)。
ProcResult captureProcess(const std::string &exe, const std::vector<std::string> &args);

/// 跑一个程序,stdout/stderr 直通终端(给 `run` 用:输出就是给用户看的),
/// 返回它的退出码。启动失败返回 1。
int inheritProcess(const std::string &exe, const std::vector<std::string> &args);

/// 当前进程 id。临时目录用它做区分,同一台机器上并行的两次编译不会互相覆盖。
long currentProcessId();

}  // namespace thesis
