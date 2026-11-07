#include "thesis/jit.h"

#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <string>

#include "llvm/ADT/ScopeExit.h"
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

extern "C" {
const char *thesis_concat(const char *, const char *) noexcept;
int64_t thesis_text_equal(const char *, const char *) noexcept;
int64_t thesis_text_compare(const char *, const char *) noexcept;
void *thesis_list_allocate(int64_t, int64_t) noexcept;
void *thesis_collection_new(int64_t, int64_t, int64_t) noexcept;
int64_t thesis_collection_size(void *) noexcept;
void thesis_collection_write(void *, int64_t, int64_t, const char *, int64_t, const char *) noexcept;
int64_t thesis_collection_read_int(void *, int64_t, int64_t, const char *, int64_t) noexcept;
const char *thesis_collection_read_text(void *, int64_t, int64_t, const char *, const char *) noexcept;
int64_t thesis_collection_query(void *, int64_t, int64_t, const char *, int64_t, const char *) noexcept;
}

namespace thesis {
namespace {

// Bind to the same CRT that owns the host's redirected FILE streams.
int hostPrintf(const char *format, ...) {
  va_list args;
  va_start(args, format);
  int result = std::vprintf(format, args);
  va_end(args);
  return result;
}

void defineHostSymbols(llvm::orc::LLJIT &jit) {
  llvm::orc::SymbolMap symbols;
  auto add = [&](const char *name, void *address) {
    symbols[jit.mangleAndIntern(name)] =
        llvm::orc::ExecutorSymbolDef(llvm::orc::ExecutorAddr::fromPtr(address),
                                     llvm::JITSymbolFlags::Exported);
  };
  add("printf", reinterpret_cast<void *>(&hostPrintf));
  add("thesis_text_equal", reinterpret_cast<void *>(&thesis_text_equal));
  add("thesis_text_compare", reinterpret_cast<void *>(&thesis_text_compare));
  add("thesis_concat", reinterpret_cast<void *>(&thesis_concat));
  add("thesis_list_allocate", reinterpret_cast<void *>(&thesis_list_allocate));
  add("thesis_collection_new", reinterpret_cast<void *>(&thesis_collection_new));
  add("thesis_collection_size", reinterpret_cast<void *>(&thesis_collection_size));
  add("thesis_collection_write", reinterpret_cast<void *>(&thesis_collection_write));
  add("thesis_collection_read_int", reinterpret_cast<void *>(&thesis_collection_read_int));
  add("thesis_collection_read_text", reinterpret_cast<void *>(&thesis_collection_read_text));
  add("thesis_collection_query", reinterpret_cast<void *>(&thesis_collection_query));
  llvm::cantFail(jit.getMainJITDylib().define(llvm::orc::absoluteSymbols(std::move(symbols))));
}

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
  lastError_.clear();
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
    defineHostSymbols(*impl_->jit);

    // 其它平台/CRT 符号仍从当前进程解析。
    auto generator = llvm::orc::DynamicLibrarySearchGenerator::GetForCurrentProcess(
        impl_->jit->getDataLayout().getGlobalPrefix());
    if (!generator) {
      lastError_ = takeMessage(generator.takeError());
      impl_->jit.reset();
      throw ThesisError("无法解析宿主符号:\n" + lastError_);
    }
    impl_->jit->getMainJITDylib().addGenerator(std::move(*generator));
  }

  module->setDataLayout(impl_->jit->getDataLayout());
  module->setTargetTriple(impl_->jit->getTargetTriple());
  auto resources = impl_->jit->getMainJITDylib().createResourceTracker();
  auto cleanup = llvm::make_scope_exit([&] {
    llvm::consumeError(resources->remove());
  });
  llvm::orc::ThreadSafeModule tsm(std::move(module), std::move(ctx));
  if (auto err = impl_->jit->addIRModule(resources, std::move(tsm))) {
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
