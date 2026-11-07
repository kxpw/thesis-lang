#pragma once

#include <filesystem>
#include <vector>

namespace thesis {

struct PackageGraph {
  std::filesystem::path root;
  std::filesystem::path entry;
  std::vector<std::filesystem::path> entries;
};

// Resolve a .ths file unchanged, or a package directory/manifest to a stable
// dependency-first list of package entry points.
PackageGraph resolvePackage(const std::filesystem::path &target);

}  // namespace thesis
