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
//
/// `root` 是入口所在的项目根（包 = `thesis.toml` 所在目录，单文件脚本 = 它
/// 所在的目录）。它**只影响产物里嵌的源路径**：`Program::emitFile` 取
/// `entry` 相对 `root` 的形式，这样同一份源码在不同 checkout 路径下链出的 exe
/// 逐字节相同。缺省（空）时退回文件名 basename。
Compiled loadImports(const std::vector<std::filesystem::path> &entries,
                     const std::filesystem::path &entry,
                     const std::filesystem::path &root = {});

/// 编译器认识的全部内建名字（排序、去重）：导入判定的名单，加上
/// `numeric_builtins.h` 与 `collections.h` 两张子表。
///
/// 只读接口，行为与 `builtin()` 完全一致。加它是因为标准库参考需要从
/// **编译器侧**枚举名字：抄一份到文档脚本里，迟早会漏掉新加的那个。
std::vector<std::string> builtinNames();
}  // namespace thesis
