// JIT 代码的 Win64 unwind 表注册。实现与理由见 `jit_unwind.cpp`。
#pragma once

#include <memory>

#include "llvm/ExecutionEngine/RuntimeDyld.h"

namespace thesis {

/// 造 JIT 用的 MemoryManager。
///
/// Windows：`.pdata` 通过 `registerEHFrames` 交给 `RtlAddFunctionTable`，之后
/// `longjmp` / SEH / C++ 异常都能跨过 JIT 帧。POSIX：普通的 `SectionMemoryManager`。
std::unique_ptr<llvm::RuntimeDyld::MemoryManager> makeUnwindAwareMemoryManager();

}  // namespace thesis
