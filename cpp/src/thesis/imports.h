#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "thesis/run.h"

namespace thesis {
/// 内建具名类型的只读清单（含 `Map` / `Set` 与能力名）。
///
/// 这是 specs/reserved-words.md §5 的机器镜像：`tests/reserved_words.cpp` 拿它和
/// 文档逐词核对。它**不是**关键字表——这些名字在词法层是普通标识符。
const std::vector<std::string> &builtinTypeNames();

// Resolve file-local imports; package entries retain their legacy implicit imports.
Compiled loadImports(const std::vector<std::filesystem::path> &entries,
                     const std::filesystem::path &entry);
}  // namespace thesis
