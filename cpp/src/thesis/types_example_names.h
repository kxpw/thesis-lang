#pragma once

#include <set>
#include <string>

#include "thesis/ast.h"

namespace thesis::example_detail {

// Shared by import binding and example type checking: name resolution must not
// reject a local name before the expectation-specific diagnostic can identify it.
inline void collectRuntimeBindings(const Expr &expression, std::set<std::string> &names) {
  if (expression.kind == ExprKind::For || expression.kind == ExprKind::Bind)
    names.insert(expression.text);
  if (expression.kind == ExprKind::For && !expression.forValueName.empty())
    names.insert(expression.forValueName);
  for (const auto &child : expression.children) collectRuntimeBindings(child, names);
}

inline std::set<std::string> runtimeNames(const FnDecl &owner) {
  std::set<std::string> names;
  for (const auto &parameter : owner.params) names.insert(parameter.name);
  for (const auto &statement : owner.prelude) {
    if (statement.isBinding()) names.insert(statement.name);
    collectRuntimeBindings(statement.expr, names);
  }
  return names;
}

}  // namespace thesis::example_detail
