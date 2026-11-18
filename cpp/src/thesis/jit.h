// `run` 的执行器:进程内的 ORC JIT。
//
// 为什么 `run` 不走链接器:
//   一次 `run` 的固定成本原本是「clang 驱动 + 真正的链接器」两次进程启动。
//   但 `run` 真正要的不是 exe,是「把这段代码跑起来」。而用户函数全是
//   `InternalLinkage`(见 emit.cpp 的 collectFunctions),模块里唯一的外部符号是
//   `@main`、`printf` 和 `thesis_*` —— 链接器在这一步几乎没有符号要解析,
//   它只是在把一个 .obj 包进 PE 外壳、贴上 CRT 启动代码。这份工作对 `run`
//   没有任何语义价值。
//
// 所以 `run` 把 IR 直接交给 JIT:`ExecutionSession` + `LLJIT` 出机器码并执行。
// 不写 `.obj`,不起链接器,不需要 CRT,也不需要探测 VC / WinSDK。
//
// 三条命令的分工(这条边界是整个设计的关键):
//   run    → 本文件:常驻宿主里的 JIT,零链接
//   test   → 仍然是 exe 子进程(run.cpp 的 runExamples):要抓 stdout、要隔离崩溃和死循环
//   build  → 仍然是 clang 链接(toolchain.cpp):要的是能分发的真产物
//
// 常驻宿主那部分(协议、进程)在 host.cpp;这里只有 JIT 本身。
#pragma once

#include <memory>
#include <string>

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

namespace llvm {
namespace orc {
class LLJIT;
class ThreadSafeModule;
}  // namespace orc
}  // namespace llvm

namespace thesis {

/// 一个 JIT 会话。
///
/// 生命周期 = 一次 `run`:构造时建 ExecutionSession 和 LLJIT,析构时把机器码
/// 内存整块还回去(ResourceTracker)。宿主常驻,会话不常驻——这样两次 `run`
/// 之间没有任何残留状态,和「每次起一个新进程跑程序」的语义一致。
class JitSession {
 public:
  JitSession();
  ~JitSession();
  JitSession(const JitSession &) = delete;
  JitSession &operator=(const JitSession &) = delete;

  /// 把模块交给 JIT 并调用 `main`,返回它的返回值。
  ///
  /// 模块的上下文由 JIT 接管(ThreadSafeModule),调用方之后不能再碰它。
  ///
  /// `argc` / `argv` 原样递给程序入口（`i32 @main(i32, ptr)`）。注意 `argv[0]` 是
  /// 程序名：运行期 `thesis_args_list` 会跳过它（specs/entry-design.md §3）。
  ///
  /// `strictMemory` 为真时，执行结束要求活对象和字节回到基线，否则中止——测试
  /// 路径要这个契约。`thesis run` 传假：用户程序允许有界泄漏（ROADMAP §1.1）。
  int runModule(std::unique_ptr<llvm::LLVMContext> ctx,
                std::unique_ptr<llvm::Module> module,
                int32_t argc = 0, const char *const *argv = nullptr,
                bool strictMemory = true);

  /// 上一次失败的原因;`runModule` 抛 `ThesisError` 之前先写这里,
  /// 给宿主把诊断原样带回客户端用。
  const std::string &lastError() const { return lastError_; }

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::string lastError_;
};

/// 把模块序列化成 bitcode(给 `run` 进程和 JIT 宿主之间的那根管道用)。
std::string moduleToBitcode(llvm::Module &module);

/// 反序列化。模块里有段错误的 bitcode 时返回空指针,错误写进 `err`。
std::unique_ptr<llvm::Module> bitcodeToModule(llvm::LLVMContext &ctx, const std::string &bytes,
                                              std::string &err);

}  // namespace thesis
