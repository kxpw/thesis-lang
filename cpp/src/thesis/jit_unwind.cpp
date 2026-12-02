// JIT 代码的 Win64 unwind 表注册（ROADMAP 6.3 / 4.6）。
//
// 解决的是哪一件事：MSVC 的 `longjmp` 在 x64 上走 SEH 展开，展开时要查函数表。
// JIT 出来的帧在系统里没有条目（`RtlLookupFunctionEntry` 返回 null），走到那里
// 就是 `STATUS_UNWIND_CONSOLIDATE` —— 进程直接没了。把 `.pdata` 交给
// `RtlAddFunctionTable` 之后，`longjmp` / SEH / C++ 异常都能跨过 JIT 帧。
//
// 三个实现约束，每一条都是实测踩出来的：
//
//   1. **不换层**。自己造 `RTDyldObjectLinkingLayer` 会丢掉 LLJIT 给默认层的
//      配置，`.rdata` 里的向量常量（`__ymm@…`）随即认领不了，JIT 报
//      `Failed to materialize symbols`。只在默认层上挂观察者与开关。
//   2. **要 `setProcessAllSections(true)`**。`.pdata` 没有任何符号指向它，默认
//      不会分配，`registerEHFrames` 也就不被调用；`notifyLoaded` 里
//      `SectionRef::getContents()` 返回空（实测 size=0），拿不到内容。
//      开着它不会打坏符号解析 —— 打坏符号解析的是换层。
//   3. **基址不能取段地址**。`.pdata` 的条目是相对**映像基址**的 32 位 RVA，而
//      JIT 里代码与 `.pdata` 在不同块。代码块起点由 `allocateCodeSection` 给出，
//      基址 = 代码块起点 − 首条 RVA。
#include "jit_unwind.h"

#include "llvm/ExecutionEngine/SectionMemoryManager.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace thesis {

#ifdef _WIN32
namespace {

/// 一层 MemoryManager，只为记住代码块起点并接住 `.pdata`。
class UnwindMemoryManager final : public llvm::SectionMemoryManager {
 public:
  ~UnwindMemoryManager() override { deregisterEHFrames(); }

  uint8_t *allocateCodeSection(uintptr_t size, unsigned alignment, unsigned sectionId,
                               llvm::StringRef sectionName) override {
    uint8_t *address =
        llvm::SectionMemoryManager::allocateCodeSection(size, alignment, sectionId, sectionName);
    if (address != nullptr) {
      const auto value = reinterpret_cast<uintptr_t>(address);
      if (textBase_ == 0 || value < textBase_) textBase_ = value;
    }
    return address;
  }

  void registerEHFrames(uint8_t *address, uint64_t loadAddress, size_t size) override {
    // `.pdata` 的长度是 12 的倍数（每条 RUNTIME_FUNCTION 三项）。
    if (address == nullptr || size == 0 || size % sizeof(RUNTIME_FUNCTION) != 0) return;
    auto *functions = reinterpret_cast<PRUNTIME_FUNCTION>(address);
    const size_t count = size / sizeof(RUNTIME_FUNCTION);
    const DWORD64 base =
        textBase_ != 0 ? static_cast<DWORD64>(textBase_ - functions[0].BeginAddress) : loadAddress;
    if (table_.added) RtlDeleteFunctionTable(reinterpret_cast<PRUNTIME_FUNCTION>(table_.begin));
    table_.begin = reinterpret_cast<ULONG_PTR>(address);
    table_.added = RtlAddFunctionTable(functions, static_cast<DWORD>(count), base) != FALSE;
  }

  void deregisterEHFrames() override {
    if (table_.added) RtlDeleteFunctionTable(reinterpret_cast<PRUNTIME_FUNCTION>(table_.begin));
    table_.added = false;
  }

 private:
  struct Table {
    ULONG_PTR begin = 0;
    bool added = false;
  } table_;
  uintptr_t textBase_ = 0;
};

}  // namespace
#endif

std::unique_ptr<llvm::RuntimeDyld::MemoryManager> makeUnwindAwareMemoryManager() {
#ifdef _WIN32
  return std::unique_ptr<llvm::RuntimeDyld::MemoryManager>(new UnwindMemoryManager());
#else
  // POSIX 的 EH frame 由 LLVM 自己通过 `__register_frame` 注册。
  return std::make_unique<llvm::SectionMemoryManager>();
#endif
}

}  // namespace thesis
