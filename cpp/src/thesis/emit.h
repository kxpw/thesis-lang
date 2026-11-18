// AST + 类型 → LLVM IR(用 C++ API 在内存里建,不写 IR 文本)。
//
// 这一层只做一件事:把每个 Expr 翻成几条指令。所有类型信息都来自 Typed,
// 这里不再做判断,判断在 types.cpp 里做完了;到这里还能出错就是后端的 bug。
//
// 控制流的写法:每个函数体是一串基本块。发射 when 链的顺序是
// 「在当前块求条件 → 建 hit / next 两个块 → 把 br 写进求条件那个块」。
// IRBuilder 的插入点自己跟着走,不需要手工回填块下标。
#pragma once

#include <set>
#include <string>
#include <vector>

#include "llvm/IR/Module.h"

#include "thesis/ast.h"
#include "thesis/examples.h"
#include "thesis/types.h"

namespace thesis {

/// 6.8 按包发射：一个包里有哪些函数、运行时堆类型编号从哪儿开始、
/// 以及入口包要生成的多包类型表。`packageMode == false`（默认）时发射器
/// 行为和以前逐字节相同 —— 单模块路径不受影响。
struct EmitScope {
  bool packageMode = false;
  /// 只有入口包生成 `main`、`__thesis_module_types` 和 `thesis_type_info`。
  bool entry = true;
  /// 本包的堆类型编号基数：`256 + 包下标 * heapStride`。
  /// 数字必须大于等于 256（0–255 是内建类型），且各包互不重叠。
  unsigned heapBase = 256;
  /// 相邻包编号区间的步长。一个包用掉超过步长就报错——否则它的编号会落进
  /// 下一个包的区间，入口包的分派表给出的类型描述就是错的。
  unsigned heapStride = 4096;
  /// 本包在依赖拓扑序里的下标。也用于给类型表符号起名。
  unsigned index = 0;
  /// 本包**定义**的函数（`FnDecl::name`，已经是模块前缀过的唯一名）。
  /// 不在集合里的用户函数只发声明，调用点照常直接 call。
  std::set<std::string> ownedFunctions;
  /// 本包要发初值的顶层 `const`（`ConstDecl::name`）。按包发射时只发自己的和
  /// 更早的依赖包的 —— 函数体只会引用这些；后面包的常量在这个模块里是死数据，
  /// 不发就不会让「无关包的常量改动」影响本模块的目标文件。
  std::set<std::string> consts;
  /// 入口包的类型表清单：每个包的编号起点 + 表符号名。非入口包不看它。
  struct Table {
    unsigned base = 256;
    std::string symbol;
  };
  std::vector<Table> tables;
};

/// 把整个程序发进 `module`;examples 非空时额外发一个 typed example 驱动。
/// 实际值与期望值在产物中比较，结构结果写入独立的 testResultPath 文件。
/// 空路径用于只构建/校验测试驱动、不执行的检查路径。
///
/// `scope` 非空时进入 6.8 的按包模式：只发本包的函数体，其余用户函数变成
/// 外部声明。单模块路径传空，行为和以前一样。
void emitProgram(const Program &program, const Typed &typed,
                 const std::vector<ExampleSpec> &examples, llvm::Module &module,
                 const std::string &testResultPath = {}, bool leakCheck = false,
                 const EmitScope *scope = nullptr);

}  // namespace thesis
