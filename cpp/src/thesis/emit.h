// AST + 类型 → LLVM IR(用 C++ API 在内存里建,不写 IR 文本)。
//
// 这一层只做一件事:把每个 Expr 翻成几条指令。所有类型信息都来自 Typed,
// 这里不再做判断,判断在 types.cpp 里做完了;到这里还能出错就是后端的 bug。
//
// 控制流的写法:每个函数体是一串基本块。发射 when 链的顺序是
// 「在当前块求条件 → 建 hit / next 两个块 → 把 br 写进求条件那个块」。
// IRBuilder 的插入点自己跟着走,不需要手工回填块下标。
#pragma once

#include <vector>

#include "llvm/IR/Module.h"

#include "thesis/ast.h"
#include "thesis/types.h"

namespace thesis {

/// 把整个程序发进 `module`;`calls` 非空时额外发一个 `__thesis_test` 驱动,
/// 依次调用每条 example 并打印「下标 tab 值」。
void emitProgram(const Program &program, const Typed &typed,
                 const std::vector<const Expr *> &calls, llvm::Module &module);

}  // namespace thesis
