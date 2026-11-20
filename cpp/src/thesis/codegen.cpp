#include "thesis/codegen.h"

#include <cstdio>
#include <mutex>
#include <string>

#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/StandardInstrumentations.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

#include "thesis/error.h"

namespace thesis {

void ensureTargetsInitialized() {
  static std::once_flag once;
  std::call_once(once, [] {
    // Keep this list in sync with the target libraries in CMakeLists.txt.
    // InitializeAll* would also reference any other backends built into LLVM.
#define THESIS_INIT_TARGET(Name) \
    LLVMInitialize##Name##TargetInfo(); \
    LLVMInitialize##Name##Target(); \
    LLVMInitialize##Name##TargetMC(); \
    LLVMInitialize##Name##AsmPrinter()
    THESIS_INIT_TARGET(X86);
    THESIS_INIT_TARGET(AArch64);
    THESIS_INIT_TARGET(ARM);
    THESIS_INIT_TARGET(BPF);
    THESIS_INIT_TARGET(RISCV);
    THESIS_INIT_TARGET(WebAssembly);
    THESIS_INIT_TARGET(NVPTX);
#undef THESIS_INIT_TARGET
    LLVMInitializeX86AsmParser();
    LLVMInitializeAArch64AsmParser();
    LLVMInitializeARMAsmParser();
    LLVMInitializeBPFAsmParser();
    LLVMInitializeRISCVAsmParser();
    LLVMInitializeWebAssemblyAsmParser();
  });
}

std::string moduleToIR(llvm::Module &module) {
  std::string text;
  llvm::raw_string_ostream out(text);
  module.print(out, nullptr);
  out.flush();
  return text;
}
namespace {

/// 后端出错时统一带上 IR:以前 llc 会替我们把这段吐出来,现在没有子进程了,
/// 只能自己留。没有它,「后端 bug」这句话就没法排查。
ThesisError backendBug(const std::string &what, const std::string &ir) {
  ThesisError e("后端 bug:" + what + "\n\n--- 生成的 IR ---\n" + ir);
  return e;
}

}  // namespace

void verifyIR(llvm::Module &module) {
  std::string err;
  llvm::raw_string_ostream check(err);
  if (llvm::verifyModule(module, &check)) {
    check.flush();
    std::string ir = moduleToIR(module);
    throw backendBug("生成的 IR 没通过校验:\n" + err, ir);
  }
}

void emitObjectFile(llvm::Module &module, const std::string &objPath) {
  ensureTargetsInitialized();

  // 校验放在优化之前:优化管线假定模块是合法的,非法 IR 在里面是未定义行为
  // (通常直接崩),那样用户看到的就是一句「进程退出码 -1073740940」。
  verifyIR(module);

  llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
  module.setTargetTriple(triple);

  std::string reason;
  const llvm::Target *desc = llvm::TargetRegistry::lookupTarget(triple, reason);
  if (desc == nullptr) {
    throw ThesisError("这台机器的目标平台 LLVM 后端不支持:" + reason +
                      "\n目标三元组:" + triple.str());
  }

  llvm::TargetOptions options;
  std::unique_ptr<llvm::TargetMachine> machine(desc->createTargetMachine(
      triple, llvm::sys::getHostCPUName().str(), std::string(), options, llvm::Reloc::PIC_));
  if (machine == nullptr) {
    throw ThesisError("无法为 " + triple.str() + " 创建代码生成器");
  }
  module.setDataLayout(machine->createDataLayout());

  // NewPM:和 `llc -O2` 等价的模块级默认管线。
  {
    llvm::LoopAnalysisManager lam;
    llvm::FunctionAnalysisManager fam;
    llvm::CGSCCAnalysisManager cgsccam;
    llvm::ModuleAnalysisManager mam;
    llvm::PassBuilder pb;
    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgsccam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgsccam, mam);
    llvm::ModulePassManager mpm = pb.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2);
    mpm.run(module, mam);
  }

  // 成功路径不再序列化 IR：那份文本只在出错时才有用（verify 失败、链接失败），
  // 每次编译都打印一遍纯属浪费。

  // 出码这一层还是 legacy PassManager:TargetMachine 的 addPassesToEmitFile
  // 只认 legacy。这不是历史包袱,是 LLVM 自己的 API 现状。
  std::error_code ec;
  llvm::raw_fd_ostream out(objPath, ec, llvm::sys::fs::OF_None);
  if (ec) {
    throw ThesisError("写不了目标文件 " + objPath + ":" + ec.message());
  }
  llvm::legacy::PassManager codegen;
  if (machine->addPassesToEmitFile(codegen, out, nullptr, llvm::CodeGenFileType::ObjectFile)) {
    throw ThesisError("这个目标不支持直接出目标文件:" + triple.str());
  }
  codegen.run(module);
  out.flush();
}

}  // namespace thesis
