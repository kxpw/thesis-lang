#include "thesis/jit.h"

#include <string>

#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/ExecutionEngine/Orc/ExecutionUtils.h"
#include "llvm/ExecutionEngine/Orc/LLJIT.h"
#include "llvm/ExecutionEngine/Orc/ThreadSafeModule.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include "thesis/codegen.h"
#include "thesis/error.h"

namespace thesis {
namespace {

std::string takeMessage(llvm::Error err) {
  std::string text;
  llvm::raw_string_ostream out(text);
  llvm::logAllUnhandledErrors(std::move(err), out, "JIT: ");
  out.flush();
  return text;
}

/// 把 `@main` 取出来当 `int()` 调用。
///
/// 名字必须是 C 的 `@main`:emit.cpp 的 emitCFunctions 已经把入口发成它
/// (用户写的 `fn main` 叫 `@thesis_main`,被 `@main` 转调)。
using MainFn = int (*)();

}  // namespace

struct JitSession::Impl {
  std::unique_ptr<llvm::orc::LLJIT> jit;

  Impl() = default;
};

JitSession::JitSession() : impl_(std::make_unique<Impl>()) {}

JitSession::~JitSession() = default;

int JitSession::runModule(std::unique_ptr<llvm::LLVMContext> ctx,
                          std::unique_ptr<llvm::Module> module) {
  ensureTargetsInitialized();

  // 和 emitObjectFile 一样,校验放在优化之前:非法 IR 进优化管线是未定义行为。
  {
    std::string err;
    llvm::raw_string_ostream check(err);
    if (llvm::verifyModule(*module, &check)) {
      check.flush();
      lastError_ = "生成的 IR 没通过校验:\n" + err;
      throw ThesisError("后端 bug:" + lastError_ + "\n\n--- 生成的 IR ---\n" + moduleToIR(*module));
    }
  }

  if (!impl_->jit) {
    auto built = llvm::orc::LLJITBuilder().create();
    if (!built) {
      lastError_ = takeMessage(built.takeError());
      throw ThesisError("无法创建 JIT:\n" + lastError_);
    }
    impl_->jit = std::move(*built);

    // 程序里调用的 printf / thesis_concat / thesis_collection_* 都住在宿主进程里:
    // 让 JIT 从当前进程的符号表里解析它们,而不是指望链接器。
    // 这就是「宿主是 exe 所以它自己带着运行时」的落地方式。
    llvm::orc::JITDylib &jd = impl_->jit->getMainJITDylib();
    jd.addGenerator(llvm::cantFail(llvm::orc::DynamicLibrarySearchGenerator::GetForCurrentProcess(
        impl_->jit->getDataLayout().getGlobalPrefix())));
  }

  llvm::orc::ThreadSafeModule tsm(std::move(module), std::move(ctx));
  if (auto err = impl_->jit->addIRModule(std::move(tsm))) {
    lastError_ = takeMessage(std::move(err));
    throw ThesisError("JIT 编译失败:\n" + lastError_);
  }

  auto sym = impl_->jit->lookup("main");
  if (!sym) {
    lastError_ = takeMessage(sym.takeError());
    throw ThesisError("JIT 里找不到入口 main:\n" + lastError_);
  }

  auto *fn = reinterpret_cast<MainFn>(sym->getValue());
  if (fn == nullptr) {
    lastError_ = "入口 main 的地址是空的";
    throw ThesisError("JIT 入口无效:" + lastError_);
  }
  return fn();
}

std::string moduleToBitcode(llvm::Module &module) {
  std::string bytes;
  llvm::raw_string_ostream out(bytes);
  llvm::WriteBitcodeToFile(module, out);
  out.flush();
  return bytes;
}

std::unique_ptr<llvm::Module> bitcodeToModule(llvm::LLVMContext &ctx, const std::string &bytes,
                                              std::string &err) {
  llvm::MemoryBufferRef ref(llvm::StringRef(bytes.data(), bytes.size()), "<thesis-bitcode>");
  auto mod = llvm::parseBitcodeFile(ref, ctx);
  if (!mod) {
    err = takeMessage(mod.takeError());
    return nullptr;
  }
  return std::move(*mod);
}

}  // namespace thesis
