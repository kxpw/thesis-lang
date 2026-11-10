#include "thesis/generics.h"
#include "thesis/error.h"

namespace thesis {
namespace {
std::string key(const TypeRef &t, size_t depth) {
  if (depth > 32) throw ThesisError("generic type nesting limit (32) exceeded").withCode(DiagCode::ResourceLimit);
  std::string out = std::to_string(t.name.size()) + ":" + t.name + "[";
  for (const auto &a : t.args) out += key(a, depth + 1);
  out += "]";
  for (const auto &r : t.ret) out += "->" + key(r, depth + 1);
  if (out.size() > 16384) throw ThesisError("generic type key limit exceeded").withCode(DiagCode::ResourceLimit);
  return out;
}
void expression(Expr &e, const TypeBindings &b) {
  e.hasTy = false;
  e.ty = Ty();
  for (auto &t : e.typeArgs) t = substituteType(t, b);
  for (auto &p : e.closureParams) p.ty = substituteType(p.ty, b);
  for (auto &c : e.children) expression(c, b);
}
}
std::string typeKey(const TypeRef &t) { return key(t, 0); }
TypeRef typeIdentity(const Program &program, const TypeRef &t) {
  TypeRef out = t;
  for (const auto &d : program.decls) if (d.kind == Decl::Enum && d.en.name == t.name) {
    if (!d.en.canonicalIdentity.empty()) out.name = d.en.canonicalIdentity;
    break;
  }
  for (auto &a : out.args) a = typeIdentity(program, a);
  for (auto &r : out.ret) r = typeIdentity(program, r);
  return out;
}
std::string formatType(const TypeRef &t) {
  std::string out = t.name;
  if (!t.args.empty() || t.name == "Fn") {
    out += "<";
    for (size_t i = 0; i < t.args.size(); ++i) { if (i) out += ", "; out += formatType(t.args[i]); }
    out += ">";
  }
  if (!t.ret.empty()) out += " -> " + formatType(t.ret[0]);
  return out;
}
std::string formatTypeArguments(const std::vector<TypeRef> &args) {
  if (args.empty()) return {};
  std::string out = "::<";
  for (size_t i = 0; i < args.size(); ++i) { if (i) out += ", "; out += formatType(args[i]); }
  return out + ">";
}
std::string specializationName(const std::string &identity, const std::vector<TypeRef> &args) {
  std::string raw = identity;
  for (const auto &a : args) raw += "|" + typeKey(a);
  // Full byte encoding is injective and independent of addresses, std::hash and discovery order.
  constexpr char hex[] = "0123456789abcdef";
  std::string out = "__generic_";
  for (unsigned char c : raw) { out += hex[c >> 4]; out += hex[c & 15]; }
  return out;
}
TypeRef substituteType(const TypeRef &t, const TypeBindings &b) {
  const auto it = b.find(t.name);
  if (it != b.end()) {
    if (!t.args.empty() || !t.ret.empty()) throw ThesisError("type parameter cannot take type arguments: " + t.name).withCode(DiagCode::TypeArgMismatch);
    return it->second;
  }
  TypeRef out = t;
  for (auto &a : out.args) a = substituteType(a, b);
  for (auto &r : out.ret) r = substituteType(r, b);
  return out;
}
void checkTypeConstraints(const std::vector<TypeParameter> &params, const std::vector<TypeRef> &args,
                          const ConstraintCheck &check) {
  if (params.size() != args.size()) throw ThesisError("generic type argument count mismatch").withCode(DiagCode::TypeArgMismatch);
  for (size_t i = 0; i < params.size(); ++i) {
    if (check) check(params[i], args[i]);
    else if (!params[i].constraints.empty()) throw ThesisError("type constraint checker is not installed").withCode(DiagCode::TypeArgMismatch);
  }
}
void substituteDecl(Decl &d, const TypeBindings &b) {
  if (d.kind == Decl::Enum) {
    d.en.typeParams.clear();
    for (auto &v : d.en.variants) for (auto &p : v.params) {
      p.ty = substituteType(p.ty, b);
      if (p.hasDefault) expression(p.defaultExpr, b);
    }
    return;
  }
  auto &f = d.fn;
  f.typeParams.clear();
  f.ret = substituteType(f.ret, b);
  for (auto &p : f.params) { p.ty = substituteType(p.ty, b); if (p.hasDefault) expression(p.defaultExpr, b); }
  for (auto &s : f.prelude) { if (s.hasAnno) s.anno = substituteType(s.anno, b); expression(s.expr, b); }
  for (auto &c : f.clauses) { expression(c.cond, b); expression(c.body, b); }
  for (auto &e : f.examples) { expression(e.call, b); expression(e.expected, b); }
}
}  // namespace thesis
