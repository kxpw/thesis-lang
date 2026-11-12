#pragma once
#include <functional>
#include <map>
#include "thesis/ast.h"
#include "thesis/error.h"

namespace thesis {
using TypeBindings = std::map<std::string, TypeRef>;
// Called once per new specialization, before registering its signature.
using ConstraintCheck = std::function<void(const TypeParameter &, const TypeRef &)>;
/// `file` / `line` 只是给诊断定位用的:泛型层是纯函数,没有 program 可问。
std::string typeKey(const TypeRef &type, const std::string &file = std::string(),
                    size_t line = 0);
TypeRef typeIdentity(const Program &program, const TypeRef &type);
std::string formatType(const TypeRef &type);
std::string formatTypeArguments(const std::vector<TypeRef> &args);
std::string specializationName(const std::string &identity, const std::vector<TypeRef> &args,
                              const std::string &file = std::string(), size_t line = 0);
TypeRef substituteType(const TypeRef &type, const TypeBindings &bindings,
                       const std::string &file = std::string(), size_t line = 0);
void substituteDecl(Decl &decl, const TypeBindings &bindings,
                    const std::string &file = std::string(), size_t line = 0);
void checkTypeConstraints(const std::vector<TypeParameter> &params,
                          const std::vector<TypeRef> &args, const ConstraintCheck &check = {},
                          const std::string &file = std::string(), size_t line = 0);
}  // namespace thesis
