#pragma once
#include <functional>
#include <map>
#include "thesis/ast.h"

namespace thesis {
using TypeBindings = std::map<std::string, TypeRef>;
// Called once per new specialization, before registering its signature.
using ConstraintCheck = std::function<void(const TypeParameter &, const TypeRef &)>;
std::string typeKey(const TypeRef &type);
TypeRef typeIdentity(const Program &program, const TypeRef &type);
std::string formatType(const TypeRef &type);
std::string formatTypeArguments(const std::vector<TypeRef> &args);
std::string specializationName(const std::string &identity, const std::vector<TypeRef> &args);
TypeRef substituteType(const TypeRef &type, const TypeBindings &bindings);
void substituteDecl(Decl &decl, const TypeBindings &bindings);
void checkTypeConstraints(const std::vector<TypeParameter> &params,
                          const std::vector<TypeRef> &args, const ConstraintCheck &check = {});
}  // namespace thesis
