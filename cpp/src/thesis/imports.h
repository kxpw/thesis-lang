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
/// `sharedRoots` 是**额外的**允许导入范围：依赖包的根（`[dependencies]` 解析出来
/// 的那些目录）。`..` 不再只能走到入口包根为止 —— 走到任何一个 sharedRoot 也算
/// 合法。这是「依赖取到之后怎么 import 它」那条接线：`import` 仍然写相对路径，
/// 但相对路径可以指向依赖包的根。
///
/// 为什么不按包名映射：包名里可以有 `.` 和 `/`，而 import 的语法只认路径；
/// 造一套名字解析要同时改词法、导入解析和诊断三处。在这条语言还没有「工作区」
/// 概念之前，相对路径 + 多个根是最小的形状。
Compiled loadImports(const std::vector<std::filesystem::path> &entries,
                     const std::filesystem::path &entry,
                     const std::filesystem::path &root = {},
                     const std::vector<std::filesystem::path> &sharedRoots = {});

/// 编译器认识的全部内建名字（排序、去重）：导入判定的名单，加上
/// `numeric_builtins.h` 与 `collections.h` 两张子表。
///
/// 只读接口，行为与 `builtin()` 完全一致。加它是因为标准库参考需要从
/// **编译器侧**枚举名字：抄一份到文档脚本里，迟早会漏掉新加的那个。
std::vector<std::string> builtinNames();
}  // namespace thesis
