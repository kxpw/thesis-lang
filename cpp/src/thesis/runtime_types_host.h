#pragma once

#include "../../runtime/memory.h"

namespace thesis {

// Executor-owned, single closed-module dispatch. The caller validates the ABI,
// drains all module-owned heap before restoration, and keeps its JIT code alive.
const ThesisModuleTypes *getRuntimeTypes() noexcept;
const ThesisModuleTypes *setRuntimeTypes(const ThesisModuleTypes *types) noexcept;

}  // namespace thesis
