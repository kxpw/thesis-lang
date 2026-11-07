// 静态检查:语法之外,语言承诺的规则在这里执行。
//
//   - intent 必填且非空
//   - 函数体至少一个分支,且最后一个是 otherwise
//   - example 必须调用它所在的函数,参数个数要对得上
//   - enum 的变体不能重名
//   - 名字不能重复定义
//
// 违反任何一条都是编译错误,不是警告(LANGUAGE.md 第 6 节那张表)。
// 只有一条是警告:函数没有 example。`main` 这类有副作用的函数没法写可比较的例子。
//
// v0 只查规则,不查类型:`Int + Text` 是推断阶段的错,不是这里的错。
#pragma once

#include <string>
#include <vector>

#include "thesis/ast.h"
#include "thesis/error.h"

namespace thesis {

struct Checked {
  /// 声明在 `program.decls` 里的下标,保持源码顺序。
  std::vector<size_t> fns;
  std::vector<size_t> enums;
  std::vector<std::string> warnings;
};

Checked check(const Program &program, const Source &src);

}  // namespace thesis
