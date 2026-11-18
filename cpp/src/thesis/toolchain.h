// 外部工具:只有「要可执行文件」时才需要。
//
// 分工(`run` 不在这里):
//   run    → jit.cpp / host.cpp:常驻宿主里的 ORC JIT,不链接、不需要 clang
//   test   → 本文件 + run.cpp:出 exe 再起子进程(要隔离崩溃、要抓 stdout)
//   build  → 本文件:产物是要分发的 exe
//
// 选 `clang` 而不是 `link.exe` / `ld`:它有 LLVM 发行版就自带,三个平台同一套
// 调用,不用探测 MSVC / Xcode / ld 各自的路径。
//
// 查找顺序:
//   1. 环境变量 `THESIS_LLVM_BIN`(指向 bin 目录,优先级最高,方便测试多版本)
//   2. PATH
//   3. 几个常见的安装位置
#pragma once

#include <string>
#include <vector>

namespace thesis {

/// 链接期 CRT 的选择（ROADMAP 6.6）。
///
/// `Dynamic` 是 `run` / `test` 的默认：链接快，产物只在本机临时跑。
/// `Static` 是 `thesis build --static` 的要求：产物离开这台机器也能跑，
/// 不依赖 VC++ 运行库（Windows）或随发行版变化的 libc 版本（Linux）。
enum class LinkMode {
  Dynamic,
  Static,
};

struct Toolchain {
  std::string clang;

  /// 找不到时抛 `ThesisError`,错误里点明缺的是什么、去哪装。
  static Toolchain find();

  /// `.obj` → 可执行文件。
  ///
  /// `libraries` 是 `extern fn` 的 `library` 子句汇总出来的 `-l` 参数
  /// （4.1 调 C 库），已去重。POSIX 的 `-l名字`；Windows 上 lld-link 同样按
  /// `名字.lib` 查找。
  ///
  /// `mode == LinkMode::Static` 时加静态 CRT 参数；macOS 没有静态 libSystem，
  /// 那一支直接抛错而不是悄悄退回动态链接。
  void link(const std::string &objPath, const std::string &exePath,
            const std::vector<std::string> &libraries = {},
            LinkMode mode = LinkMode::Dynamic) const;

  /// 6.8：多个目标文件 → 可执行文件。顺序由调用方决定（依赖优先）。
  /// 单目标那条 `link` 就是它的一元形式，参数和诊断完全一致。
  void linkObjects(const std::vector<std::string> &objPaths, const std::string &exePath,
                   const std::vector<std::string> &libraries = {},
                   LinkMode mode = LinkMode::Dynamic) const;
};

/// 子进程的输出。
struct ProcResult {
  std::string stdoutText;
  std::string stderrText;
  /// 退出码。用 `int64_t` 而不是 `int`:Windows 的退出码是 32 位无符号,
  /// 崩溃码 `0xC0000005` 这类型会溢出 int,显示成「退出码 -1073741819」。
  int64_t code = -1;
};

/// 退出码的可读形式:小于 2^31 就直接打印,否则补一个十六进制
/// (Windows 崩溃码 0xC0000005 这种写法更能直接搜)。
std::string describeExitCode(int64_t code);

/// 跑一个程序并**捕获** stdout/stderr(给 `test` 用:要比对输出)。
ProcResult captureProcess(const std::string &exe, const std::vector<std::string> &args);

/// 跑一个程序,stdout/stderr 直通终端(给 `run` 用:输出就是给用户看的),
/// 返回它的退出码。启动失败返回 1。
///
/// 返回 `int64_t` 而不是 `int`:Windows 的退出码是 32 位无符号,崩溃码
/// 一行就超过 `int` 的正范围了。
int64_t inheritProcess(const std::string &exe, const std::vector<std::string> &args);

/// 当前进程 id。临时目录用它做区分,同一台机器上并行的两次编译不会互相覆盖。
long currentProcessId();

}  // namespace thesis
