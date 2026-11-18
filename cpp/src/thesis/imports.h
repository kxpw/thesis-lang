#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "thesis/run.h"

namespace thesis {
// Resolve file-local imports; package entries retain their legacy implicit imports.
Compiled loadImports(const std::vector<std::filesystem::path> &entries,
                     const std::filesystem::path &entry);

/// 编译器认识的全部内建名字（排序、去重）：导入判定的名单，加上
/// `numeric_builtins.h` 与 `collections.h` 两张子表。
///
/// 只读接口，行为与 `builtin()` 完全一致。加它是因为标准库参考需要从
/// **编译器侧**枚举名字：抄一份到文档脚本里，迟早会漏掉新加的那个。
std::vector<std::string> builtinNames();
}  // namespace thesis
