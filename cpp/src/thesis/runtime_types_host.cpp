#include "thesis/runtime_types_host.h"

#include <cstdio>
#include <cstdlib>

namespace {
thread_local const ThesisModuleTypes *currentTypes = nullptr;
}

namespace thesis {

const ThesisModuleTypes *getRuntimeTypes() noexcept { return currentTypes; }

const ThesisModuleTypes *setRuntimeTypes(const ThesisModuleTypes *types) noexcept {
  if (types && (types->abi_version != THESIS_MEMORY_ABI_VERSION ||
      types->first_dynamic != THESIS_FIRST_DYNAMIC_HEAP || types->reserved != 0 ||
      (types->count && !types->entries))) {
    std::fprintf(stderr, "thesis memory error: invalid executor type table ABI\n");
    std::abort();
  }
  const auto *previous = currentTypes;
  currentTypes = types;
  return previous;
}

}  // namespace thesis

// Native runtime relocations bind here, not to a similarly named ORC symbol.
// Link this source only into the compiler/host, never the AOT runtime archive.
extern "C" const ThesisHeapTypeInfo *thesis_type_info(uint32_t id) noexcept {
  if (id < THESIS_FIRST_DYNAMIC_HEAP) return thesis_builtin_type_info(id);
  const auto *types = thesis::getRuntimeTypes();
  if (!types || id - THESIS_FIRST_DYNAMIC_HEAP >= types->count) return nullptr;
  return types->entries[id - THESIS_FIRST_DYNAMIC_HEAP];
}
