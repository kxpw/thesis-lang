#include "thesis/jit.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "llvm/ADT/StringMap.h"
#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/ExecutionEngine/Orc/AbsoluteSymbols.h"
#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/ExecutionUtils.h"
#include "llvm/ExecutionEngine/Orc/LLJIT.h"
#include "llvm/ExecutionEngine/Orc/ThreadSafeModule.h"
#include "llvm/ExecutionEngine/JITSymbol.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include "thesis/codegen.h"
#include "thesis/error.h"

// 运行时函数住在 thesis.exe 自己的静态库里(runtime/collections.cpp)。
// 它们不是 DLL 导出,所以 DynamicLibrarySearchGenerator 看不到——
// 必须把地址显式注册给 JIT。这就是「宿主是 exe,所以它自己带着运行时」的落地。
extern "C" {
const char *thesis_concat(const char *, const char *);
const char *thesis_retain(const char *);
void thesis_release(const char *);
int64_t thesis_text_equal(const char *, const char *);
int64_t thesis_text_compare(const char *, const char *);
int64_t thesis_text_len(const char *);
const char *thesis_text_slice(const char *, int64_t, int64_t);
bool thesis_text_contains(const char *, const char *);
const char *thesis_text_from_int(int64_t);
int64_t thesis_text_int(const char *, int64_t);
void *thesis_list_new(int64_t, int64_t, int64_t);
void *thesis_list_retain(void *);
void *thesis_env_new(int64_t);
void thesis_list_release(void *);
void *thesis_collection_new(int64_t, int64_t, int64_t);
int64_t thesis_collection_size(void *);
void thesis_collection_write(void *, int64_t, int64_t, const char *, int64_t, const char *);
int64_t thesis_collection_read_int(void *, int64_t, int64_t, const char *, int64_t);
const char *thesis_collection_read_text(void *, int64_t, int64_t, const char *, const char *);
int64_t thesis_collection_query(void *, int64_t, int64_t, const char *, int64_t, const char *);
void *thesis_collection_retain(void *);
void thesis_collection_release(void *);
struct ThesisValueType;
int64_t thesis_collection_equal(void *, void *);
void *thesis_value_collection_new(int64_t, const ThesisValueType *, const ThesisValueType *);
void thesis_value_collection_write(void *, int64_t, const void *, const void *);
int64_t thesis_value_collection_read(void *, const void *, void *);
int64_t thesis_value_collection_contains(void *, const void *);
void thesis_value_collection_at(void *, int64_t, void *, void *);
void thesis_format_raw(void *, const char *);
void thesis_format_text(void *, const char *);
void thesis_format_int(void *, int64_t);
void thesis_format_collection(void *, void *);
void *thesis_test_open(const char *, int64_t);
void thesis_test_record(void *, int64_t, int64_t, const ThesisValueType *, const void *, const void *);
void thesis_test_close(void *);
}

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

/// 把宿主进程里的运行时函数按名字注册进 JIT。
///
/// 为什么必须这一步:程序里的 `printf` / `thesis_concat` / `thesis_collection_*`
/// 在 IR 里是外部声明,JIT 要在宿主的符号空间里找。而 thesis.exe 是 /MT 静态
/// 链接的可执行文件,这些符号只在它自己的符号表里,**不在 DLL 导出表里**,
/// 所以 DynamicLibrarySearchGenerator 一个也找不到(实测 thesis.exe 只导出
/// `__jit_debug_descriptor` 和 `__jit_debug_register_code` 两个 JIT 自己的符号)。
///
/// 以前这一步是链接器干的;现在链接器不在了,这份名单就是链接器当年做的事。
llvm::orc::SymbolMap runtimeSymbols(llvm::orc::ExecutionSession &es,
                                    const llvm::DataLayout &dl) {
  llvm::orc::MangleAndInterner mangle(es, dl);
  llvm::orc::SymbolMap symbols;

  auto add = [&](const char *name, void *addr) {
    symbols[mangle(name)] = llvm::orc::ExecutorSymbolDef(
        llvm::orc::ExecutorAddr::fromPtr(addr),
        llvm::JITSymbolFlags(llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable));
  };

  // C 标准库:程序用它打印。宿主自己也是静态 CRT,所以这就是那份实现。
  add("printf", reinterpret_cast<void *>(&std::printf));

  // thesis 运行时(runtime/collections.cpp)。
  add("thesis_concat", reinterpret_cast<void *>(&thesis_concat));
  add("thesis_retain", reinterpret_cast<void *>(&thesis_retain));
  add("thesis_release", reinterpret_cast<void *>(&thesis_release));
  add("thesis_text_equal", reinterpret_cast<void *>(&thesis_text_equal));
  add("thesis_text_compare", reinterpret_cast<void *>(&thesis_text_compare));
  add("thesis_text_len", reinterpret_cast<void *>(&thesis_text_len));
  add("thesis_text_slice", reinterpret_cast<void *>(&thesis_text_slice));
  add("thesis_text_contains", reinterpret_cast<void *>(&thesis_text_contains));
  add("thesis_text_from_int", reinterpret_cast<void *>(&thesis_text_from_int));
  add("thesis_text_int", reinterpret_cast<void *>(&thesis_text_int));
  add("thesis_list_new", reinterpret_cast<void *>(&thesis_list_new));
  add("thesis_list_retain", reinterpret_cast<void *>(&thesis_list_retain));
  add("thesis_env_new", reinterpret_cast<void *>(&thesis_env_new));
  add("thesis_list_release", reinterpret_cast<void *>(&thesis_list_release));
  add("thesis_collection_new", reinterpret_cast<void *>(&thesis_collection_new));
  add("thesis_collection_size", reinterpret_cast<void *>(&thesis_collection_size));
  add("thesis_collection_write", reinterpret_cast<void *>(&thesis_collection_write));
  add("thesis_collection_read_int", reinterpret_cast<void *>(&thesis_collection_read_int));
  add("thesis_collection_read_text", reinterpret_cast<void *>(&thesis_collection_read_text));
  add("thesis_collection_query", reinterpret_cast<void *>(&thesis_collection_query));
  add("thesis_collection_retain", reinterpret_cast<void *>(&thesis_collection_retain));
  add("thesis_collection_release", reinterpret_cast<void *>(&thesis_collection_release));
  add("thesis_collection_equal", reinterpret_cast<void *>(&thesis_collection_equal));
  add("thesis_value_collection_new", reinterpret_cast<void *>(&thesis_value_collection_new));
  add("thesis_value_collection_write", reinterpret_cast<void *>(&thesis_value_collection_write));
  add("thesis_value_collection_read", reinterpret_cast<void *>(&thesis_value_collection_read));
  add("thesis_value_collection_contains", reinterpret_cast<void *>(&thesis_value_collection_contains));
  add("thesis_value_collection_at", reinterpret_cast<void *>(&thesis_value_collection_at));
  add("thesis_format_raw", reinterpret_cast<void *>(&thesis_format_raw));
  add("thesis_format_text", reinterpret_cast<void *>(&thesis_format_text));
  add("thesis_format_int", reinterpret_cast<void *>(&thesis_format_int));
  add("thesis_format_collection", reinterpret_cast<void *>(&thesis_format_collection));
  add("thesis_test_open", reinterpret_cast<void *>(&thesis_test_open));
  add("thesis_test_record", reinterpret_cast<void *>(&thesis_test_record));
  add("thesis_test_close", reinterpret_cast<void *>(&thesis_test_close));

  return symbols;
}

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

    // 程序里调用的 printf / thesis_concat / thesis_collection_* 都住在宿主进程里。
    // 先试 DLL 导出(宿主将来可能变成 DLL 时有用),再把静态链接进来的运行时
    // 显式注册一遍——后者才是现在这条路真正起作用的那一步。
    llvm::orc::JITDylib &jd = impl_->jit->getMainJITDylib();
    jd.addGenerator(llvm::cantFail(llvm::orc::DynamicLibrarySearchGenerator::GetForCurrentProcess(
        impl_->jit->getDataLayout().getGlobalPrefix())));

    if (auto err = jd.define(llvm::orc::absoluteSymbols(
            runtimeSymbols(impl_->jit->getExecutionSession(), impl_->jit->getDataLayout())))) {
      lastError_ = takeMessage(std::move(err));
      throw ThesisError("注册运行时符号失败:\n" + lastError_);
    }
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
