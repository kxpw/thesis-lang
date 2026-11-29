#include "thesis/codegen.h"

#include <cstdio>
#include <cstdlib>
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
    // 只初始化本机目标：项目没有 --target / 交叉编译，AOT 与 JIT 都只产出
    // 宿主代码。这样非 Windows 平台不必把 LLVM 的全部后端链进来。
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmParser();
    llvm::InitializeNativeTargetAsmPrinter();
  });
}

namespace {
bool g_debugInfoFlag = false;
}  // namespace

void setDebugInfoEnabled(bool enabled) noexcept { g_debugInfoFlag = enabled; }

bool debugInfoEnabled() {
  if (g_debugInfoFlag) return true;
  // 每次现读：同一个进程里 `thesis test` 可能跑多份文件，测试要能临时开关。
  const char *value = std::getenv("THESIS_DEBUG_INFO");
  return value != nullptr && *value != '\0' && std::string(value) != "0";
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
  std::string cpu = llvm::sys::getHostCPUName().str();
  if (const char *override = std::getenv("THESIS_CPU"); override != nullptr && *override != '\0')
    cpu = override;
  std::unique_ptr<llvm::TargetMachine> machine(desc->createTargetMachine(
      triple, cpu, std::string(), options, llvm::Reloc::PIC_));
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
    // P0-4：调试构建不走优化。O2 会把用户函数全部内联进编译器生成的
    // `@main`，而 `@main` 自己没有 `DISubprogram` —— 于是 CodeView 里一个
    // 行号段都没有，断点落不下去。`THESIS_DEBUG_INFO` 的语义就是 `-g -O0`。
    const llvm::OptimizationLevel level =
        debugInfoEnabled() ? llvm::OptimizationLevel::O0 : llvm::OptimizationLevel::O2;
    llvm::ModulePassManager mpm = pb.buildPerModuleDefaultPipeline(level);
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
