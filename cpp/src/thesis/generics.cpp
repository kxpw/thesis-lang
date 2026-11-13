#include "thesis/generics.h"
#include "thesis/error.h"

namespace thesis {
namespace {

/// 泛型层的第一条诊断都在这里出生:文件 + 行号 + 提示,三样缺一不可。
///
/// 为什么行号要兜底:`substituteType` 这类函数拿到的 TypeRef 可能没有位置
/// (合成的类型),但标准 ⑤ 不允许 line == 0。兜底是调用方传进来的那一行,
/// 再不行才退回 1 —— 指到文件开头也比不给位置强。
[[noreturn]] void raise(DiagCode code, const std::string &message,
                        const std::string &file, size_t line, const std::string &hint) {
  throw ThesisError(message)
      .withCode(code)
      .withFile(file.empty() ? std::string("<input>") : file)
      .at(line != 0 ? line : 1, 1)
      .withHint(hint);
}

std::string key(const TypeRef &t, size_t depth, const std::string &file, size_t line) {
  const size_t where = t.line != 0 ? t.line : line;
  if (depth > 32)
    raise(DiagCode::ResourceLimit, "泛型类型的嵌套超过 32 层", file, where,
          "把中间类型抽成一个具名的 enum，别让类型写成一座塔");
  std::string out = std::to_string(t.name.size()) + ":" + t.name + "[";
  for (const auto &a : t.args) out += key(a, depth + 1, file, where);
  out += "]";
  for (const auto &r : t.ret) out += "->" + key(r, depth + 1, file, where);
  if (out.size() > 16384)
    raise(DiagCode::ResourceLimit, "泛型类型算出来的键超过 16384 字节", file, where,
          "减少类型参数和它们的嵌套；这个上限是防御性的，正常类型不会碰到");
  return out;
}
void expression(Expr &e, const TypeBindings &b, const std::string &file) {
  e.hasTy = false;
  e.ty = Ty();
  for (auto &t : e.typeArgs) t = substituteType(t, b, file, e.line);
  for (auto &p : e.closureParams) p.ty = substituteType(p.ty, b, file, e.line);
  for (auto &c : e.children) expression(c, b, file);
}
}
std::string typeKey(const TypeRef &t, const std::string &file, size_t line) {
  return key(t, 0, file, line);
}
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
std::string specializationName(const std::string &identity, const std::vector<TypeRef> &args,
                              const std::string &file, size_t line) {
  std::string raw = identity;
  for (const auto &a : args) raw += "|" + typeKey(a, file, line);
  // Full byte encoding is injective and independent of addresses, std::hash and discovery order.
  constexpr char hex[] = "0123456789abcdef";
  std::string out = "__generic_";
  for (unsigned char c : raw) { out += hex[c >> 4]; out += hex[c & 15]; }
  return out;
}
TypeRef substituteType(const TypeRef &t, const TypeBindings &b, const std::string &file,
                       size_t line) {
  const size_t where = t.line != 0 ? t.line : line;
  const auto it = b.find(t.name);
  if (it != b.end()) {
    if (!t.args.empty() || !t.ret.empty())
      raise(DiagCode::TypeArgMismatch, "类型参数不能带类型实参：" + t.name, file, where,
            "类型参数只能单独写 T；实参写在调用处的 ::<…> 里");
    TypeRef out = it->second;
    // 替换出来的类型自己没有行号时跟着模式走:位置属于「写这个类型的那一行」。
    if (out.line == 0) out.line = where;
    return out;
  }
  TypeRef out = t;
  for (auto &a : out.args) a = substituteType(a, b, file, where);
  for (auto &r : out.ret) r = substituteType(r, b, file, where);
  return out;
}
void checkTypeConstraints(const std::vector<TypeParameter> &params, const std::vector<TypeRef> &args,
                          const ConstraintCheck &check, const std::string &file, size_t line) {
  const size_t where = line != 0 ? line : (args.empty() ? 0 : args[0].line);
  if (params.size() != args.size())
    raise(DiagCode::TypeArgMismatch, "泛型实参个数不对：需要 " + std::to_string(params.size()) +
              " 个，给了 " + std::to_string(args.size()) + " 个", file, where,
          "按声明写全类型实参；漏写的可以从实参类型推出来");
  for (size_t i = 0; i < params.size(); ++i) {
    if (check) check(params[i], args[i]);
    else if (!params[i].constraints.empty())
      raise(DiagCode::TypeArgMismatch, "类型 " + formatType(args[i]) + " 的约束没有检查器可查", file, where,
            "这是编译器内部的接缝缺失；请保留这份程序并报告");
  }
}
void substituteDecl(Decl &d, const TypeBindings &b, const std::string &file, size_t line) {
  if (d.kind == Decl::Enum) {
    d.en.typeParams.clear();
    for (auto &v : d.en.variants) for (auto &p : v.params) {
      p.ty = substituteType(p.ty, b, file, p.line != 0 ? p.line : line);
      if (p.hasDefault) expression(p.defaultExpr, b, file);
    }
    return;
  }
  auto &f = d.fn;
  f.typeParams.clear();
  f.ret = substituteType(f.ret, b, file, f.line != 0 ? f.line : line);
  for (auto &p : f.params) { p.ty = substituteType(p.ty, b, file, p.line != 0 ? p.line : line); if (p.hasDefault) expression(p.defaultExpr, b, file); }
  for (auto &s : f.prelude) { if (s.hasAnno) s.anno = substituteType(s.anno, b, file, s.line); expression(s.expr, b, file); }
  for (auto &c : f.clauses) { expression(c.cond, b, file); expression(c.body, b, file); }
  for (auto &e : f.examples) { expression(e.call, b, file); expression(e.expected, b, file); }
}
}  // namespace thesis
