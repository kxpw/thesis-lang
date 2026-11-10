// 常驻 JIT 宿主:把 `run` 的固定成本从「两次进程启动」压成「首次一次」。
//
// 只有 JIT 还不够:如果每个 `thesis run` 都自己建一个 LLJIT,那 `thesis.exe`
// 自己的启动成本还在,省下来的只是 clang。而这个工具的日常用法是**反复 run**,
// 所以真正该省的是「进程」本身。
//
// 形状:
//
//   thesis.exe run foo.ths
//     ├─ 没有活着的宿主 → CreateProcess(自己, --jit-host) / fork+exec
//     │                   然后把 bitcode 递过去
//     └─ 有宿主 → 直接把 bitcode 写进管道,读回 stdout 和退出码
//
// 宿主是同一个可执行文件的另一个模式,所以发布的仍然只有一个 thesis.exe。
//
// 协议(字节流,整数一律小端 32 位):
//
//   请求:  'T','H','S','1' | u32 len | len 字节 bitcode
//   应答:  'T','H','S','1' | status | u32 outLen | out | u32 errLen | err
//          status = 0xFFFFFFFF 表示宿主自己出错(此时 out 为空、err 是原因)
//          status 的其余值 = 程序退出码
//
// **这个头不包含任何 LLVM 头**:调用方是 cli.cpp,它先吃到 windows.h 的宏,
// 再吃 LLVM 头就是一堆语法错误。所以模块用前向声明 + 引用传进去,
// 「怎么序列化」留在 host.cpp 里。
#pragma once

#include <string>
#include <vector>

namespace llvm {
class Module;
}  // namespace llvm

namespace thesis {

/// 宿主模式的命令名。`runCli` 见到它就把进程交给 `runJitHost`。
constexpr const char *kJitHostCommand = "--jit-host";

/// 一次 `run` 的结果。
struct JitRunResult {
  int64_t code = 0;
  std::string stdoutText;
  std::string stderrText;
  /// 客户端这边的诊断(连不上宿主、协议坏了)。空表示宿主正常应答了。
  std::string error;
};

/// 客户端:把模块交给常驻宿主执行,**必要时先起一个**。
///
/// `exePath` 是 thesis.exe 自己的绝对路径(用 argv[0] 解析):宿主是同一个二进制。
/// 宿主按需启动、之后复用;它自己会在空闲一段时间后退出。
JitRunResult runInHost(const std::string &exePath, llvm::Module &module);

/// 宿主模式:在进程内跑 JIT 服务循环,返回进程退出码。
int runJitHost(const std::vector<std::string> &args);

/// 宿主模式的前置:把 fd 1 / 2 指到 NUL。
///
/// **必须在 `stdoutText().attach()` 之前调用**。attach 会看「fd 1 是不是控制台」
/// 决定装哪个缓冲;装成 ConsoleStdoutBuf 之后,StdioCapture 换 fd 也没用,
/// 因为那个缓冲缓存的是控制台句柄。宿主继承了客户端的控制台时,就会两边
/// 争同一个控制台,单次 run 变成两分钟。
void prepareJitHostStdio();

}  // namespace thesis
