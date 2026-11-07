#pragma once

#include <filesystem>
#include <vector>

#include "thesis/run.h"

namespace thesis {
// Resolve file-local imports; package entries retain their legacy implicit imports.
Compiled loadImports(const std::vector<std::filesystem::path> &entries,
                     const std::filesystem::path &entry);
}  // namespace thesis
