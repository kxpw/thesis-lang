#include "thesis/types_internal.h"
#include "thesis/iterators.h"
#include "thesis/parser.h"

namespace thesis {

using namespace types_detail;

/* ---------- 变体编号 ---------- */

Variants Variants::fromProgram(const Program &program) {
  Variants v;
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Enum) continue;
    for (const VariantDecl &var : d.en.variants) v.intern(d.en.name, var.name);
  }
  return v;
}

std::optional<long long> Variants::indexOf(const std::string &enumName,
                                          const std::string &variant) const {
  auto it = index_.find(Key{enumName, variant});
  if (it == index_.end()) return std::nullopt;
  return it->second;
}

bool Variants::contains(const std::string &enumName, const std::string &variant) const {
  return index_.count(Key{enumName, variant}) > 0;
}

long long Variants::intern(const std::string &enumName, const std::string &variant) {
  Key key{enumName, variant};
  auto it = index_.find(key);
  if (it != index_.end()) return it->second;
  const long long n = static_cast<long long>(order_.size());
  order_.push_back(key);
  index_.insert({key, n});
  return n;
}

/* ---------- 合并与相容 ---------- */

std::optional<Ty> thesis::mergeResultBranches(const Ty &a, const Ty &b) {
  if (a == b) return a;
  const bool aInt = a.kind == Ty::Int, bInt = b.kind == Ty::Int;
  const bool aVar = a.kind == Ty::Variant, bVar = b.kind == Ty::Variant;
  const bool aBool = a.kind == Ty::Bool, bBool = b.kind == Ty::Bool;
  // 变体和 Bool 都能放进 Int 的表示里;Text 和数字不行(指针和整数混在一起
  // 就是把类型系统骗过去),所以明确报错,而不是悄悄按 ptr 处理。
  if ((aInt && bVar) || (aVar && bInt)) return Ty(Ty::Int);
  if ((aInt && bBool) || (aBool && bInt)) return Ty(Ty::Int);
  if (aVar && bVar) return Ty(Ty::Int);
  return std::nullopt;
}

bool thesis::tyMatches(const Ty &a, const Ty &b) {
  if (a == b) return true;
  if (a.kind == Ty::Variant && b.kind == Ty::Variant) return a.enumName == b.enumName;
  if (a.kind == Ty::Payload && b.kind == Ty::Payload) {
    return a.enumName == b.enumName && a.variantName == b.variantName;
  }
  // 声明 `-> R` 只知道枚举,不知道是哪个变体 —— 带字段的变体也算这个枚举的一支。
  if (a.kind == Ty::Variant && b.kind == Ty::Payload) {
    return !a.enumName.empty() && a.enumName == b.enumName;
  }
  if (a.kind == Ty::Payload && b.kind == Ty::Variant) {
    return !b.enumName.empty() && a.enumName == b.enumName;
  }
  return false;
}

bool thesis::resultTagOf(const Expr &e, bool &isOk) {
  if (e.kind != ExprKind::Call || e.resultTag == 0) return false;
  isOk = e.resultTag > 0;
  return true;
}

/// 推断入口。顺序有讲究:枚举编号 → 变体形状 → 函数签名 → 函数体,
/// 因为后面的每一步都会引用前面那一步建好的表。
Typed thesis::inferTypes(Program &program, bool requireExhaustive, const ConstraintCheck &constraints) {
  bool installed = false;
  for (const auto &d : program.decls)
    if (d.kind == Decl::Fn && d.fn.canonicalIdentity == "thesis.iterator.next") installed = true;
  bool needed = false;
  std::function<void(const Expr &)> usesIterator = [&](const Expr &e) {
    if (e.kind == ExprKind::Call && e.callee().kind == ExprKind::Ident) {
      const auto &name = e.callee().text;
      if (name == "next" || name == "collect" || name == "map" || name == "filter" || name == "fold" ||
          name.rfind("$iterator$", 0) == 0) needed = true;
    }
    for (const auto &c : e.children) usesIterator(c);
  };
  const auto usesFunction = [&](const FnDecl &f) {
    for (const auto &p : f.params) if (p.hasDefault) usesIterator(p.defaultExpr);
    for (const auto &ex : f.examples) { usesIterator(ex.call); usesIterator(ex.expected); }
    for (const auto &s : f.prelude) usesIterator(s.expr);
    for (const auto &c : f.clauses) { usesIterator(c.cond); usesIterator(c.body); }
  };
  for (const auto &d : program.decls) {
    if (d.kind == Decl::Const) usesIterator(d.co.value);
    if (d.kind == Decl::Fn) usesFunction(d.fn);
    if (d.kind == Decl::Implementation)
      for (const auto &method : d.implementation.methods) usesFunction(method);
  }
  if (needed && !installed) {
    auto library = parse(iteratorLibrary(), "<iterator>");
    std::map<std::string, std::string> names;
    for (const auto &d : library.decls) {
      names[d.fn.name] = d.fn.name;
      for (const auto &existing : program.decls)
        if (existing.name() == d.fn.name) names[d.fn.name] = "$iterator$" + d.fn.name;
    }
    std::function<void(Expr &)> rename = [&](Expr &e) {
      if (e.kind == ExprKind::Call && e.callee().kind == ExprKind::Ident) {
        auto it = names.find(e.callee().text);
        if (it != names.end()) e.callee().text = it->second;
      }
      for (auto &child : e.children) rename(child);
    };
    std::function<void(Expr &)> bindLibrary = [&](Expr &e) {
      if (e.kind == ExprKind::Ident && e.text.rfind("$iterator$", 0) == 0)
        e.text = names.at(e.text.substr(10));
      for (auto &child : e.children) bindLibrary(child);
    };
    const auto bindFunction = [&](FnDecl &f) {
      for (auto &p : f.params) if (p.hasDefault) bindLibrary(p.defaultExpr);
      for (auto &ex : f.examples) { bindLibrary(ex.call); bindLibrary(ex.expected); }
      for (auto &s : f.prelude) bindLibrary(s.expr);
      for (auto &c : f.clauses) { bindLibrary(c.cond); bindLibrary(c.body); }
    };
    for (auto &d : program.decls) {
      if (d.kind == Decl::Const) bindLibrary(d.co.value);
      if (d.kind == Decl::Fn) bindFunction(d.fn);
      if (d.kind == Decl::Implementation)
        for (auto &f : d.implementation.methods) bindFunction(f);
    }
    for (auto &d : library.decls) {
      d.fn.canonicalIdentity = "thesis.iterator." + d.fn.name;
      d.fn.name = names.at(d.fn.name);
      for (auto &s : d.fn.prelude) rename(s.expr);
      for (auto &c : d.fn.clauses) { rename(c.cond); rename(c.body); }
      program.decls.push_back(std::move(d));
    }
  }
  Impl impl(program, requireExhaustive);
  impl.constraints = [&](const TypeParameter &p, const TypeRef &a) {
    // Existing hook-only constraints remain supported; declared traits are always enforced.
    TypeParameter declared{p.name, {}};
    for (const auto &c : p.constraints)
      if (!constraints || impl.traits.count(c.name)) declared.constraints.push_back(c);
    impl.checkConstraint(declared, a);
    if (constraints) constraints(p, a);
  };
  for (size_t i = 0; i < program.decls.size(); ++i)
    if (program.decls[i].kind == Decl::Trait) impl.traits[program.decls[i].tr.name] = i;
  Typed typed;
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const auto &d = program.decls[i];
    if (d.kind == Decl::Fn && !d.fn.typeParams.empty()) impl.genericFns[d.fn.name] = i;
    if (d.kind == Decl::Enum && !d.en.typeParams.empty()) impl.genericEnums[d.en.name] = i;

  }

  // 1. 先收集枚举变体编号,表达式里可能会引用
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const Decl &d = program.decls[i];
    if (d.kind != Decl::Enum) continue;
    if (!d.en.typeParams.empty()) continue;
    impl.enumNames.insert({d.en.name, i});
    impl.enumTypes[d.en.name] = Ty::variant(d.en.name, "");
    for (const VariantDecl &v : d.en.variants) impl.variants.intern(d.en.name, v.name);
  }

  // Restore the existing engine's cache from concrete declaration metadata.
  // Revalidate constraints in this pass, including instances whose calls have
  // already been rewritten to concrete symbols by an earlier inference.
  impl.preparingTraits = true;
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const auto &d = program.decls[i];
    const bool isEnum = d.kind == Decl::Enum;
    if (!isEnum && d.kind != Decl::Fn) continue;
    const auto &origin = isEnum ? d.en.genericOrigin : d.fn.genericOrigin;
    if (origin.empty()) continue;
    const auto &source = program.decls[(isEnum ? impl.genericEnums : impl.genericFns).at(origin)];
    const auto &identity = isEnum ? source.en.canonicalIdentity : source.fn.canonicalIdentity;
    const auto &args = isEnum ? d.en.typeArgs : d.fn.typeArgs;
    std::vector<TypeRef> identities;
    for (const auto &a : args) identities.push_back(typeIdentity(program, a));
    const auto symbol = specializationName(identity.empty() ? origin : identity, identities);
    if (impl.instances.size() >= 128) throw ThesisError("generic instantiation limit exceeded").withCode(DiagCode::ResourceLimit);
    if (!impl.instances.emplace(symbol, i).second) throw ThesisError("duplicate generic specialization").withCode(DiagCode::TypeArgMismatch);
    checkTypeConstraints(isEnum ? source.en.typeParams : source.fn.typeParams, args, impl.constraints);
  }
  impl.prepareTraits();

  // 2. 枚举变体的形状(带不带字段、字段什么类型)要在检查前就位。
  // Resolving fields can append generic enum declarations. Index iteration keeps
  // those shapes in the same pass without holding invalidated deque iterators.
  for (size_t i = 0; i < program.decls.size(); ++i) {
    if (program.decls[i].kind != Decl::Enum || !program.decls[i].en.typeParams.empty()) continue;
    registerEnumShape(impl, i);
  }
  impl.enumShapesReady = true;
  analyzeRecursiveEnums(impl);

  // 函数签名:按名字索引,顺手记住它在 decls 里的位置。
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const Decl &d = program.decls[i];
    if (d.kind != Decl::Fn) continue;
    const FnDecl &f = d.fn;
    if (!f.typeParams.empty()) continue;
    FnSig sig;
    sig.ret = f.hasRet ? impl.resolve(f.ret) : Ty(Ty::Unit);
    for (const Param &p : f.params) sig.params.push_back(impl.resolve(p.ty));
    impl.fnSig.insert({f.name, sig});
    typed.fnRet.insert({i, sig.ret});
    typed.fnParams.insert({i, sig.params});
  }

  // 3.5 顶层 `const`:按声明顺序推,后面的常量看得见前面的。
  //
  // 为什么不是两轮(先声明后推断):`const a = b` 写在 `const b = 1` 前面就不该看得见 `b`。
  // 「声明顺序就是求值顺序」和 `let` 完全一致,也让「读第 N 行时有哪些名字」这个问题
  // 有一个只看文本的答案。
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Const) continue;
    const ConstDecl &c = d.co;
    validateCollectionUpdateExpression(impl, c.value, true);
    if (impl.globals.count(c.name) || impl.fnSig.count(c.name) || impl.enumNames.count(c.name)) {
      throw impl.err(DiagCode::DuplicateName,
                     "顶层名字 " + c.name + " 和文件里已有的名字重复", c.line)
          .withHint("改一个名字:函数、枚举和顶层常量共用一张顶层名字表");
    }
    // 初值能看见**前面已经声明过的**顶层常量。这就是「声明顺序就是求值顺序」:
    // `const a = b` 写在 `const b = 1` 前面会报「没有定义的名字 b」,
    // 而不是延迟解析到后面那个 —— 和 `let` 完全一致。
    Scope visible = impl.globals;
    const Ty annotation = c.hasAnno ? impl.resolve(c.anno) : Ty();
    const Ty vt = implInfer(impl, const_cast<Expr &>(c.value), visible, c.hasAnno ? &annotation : nullptr);
    requireKnown(impl, c.value);
    if (vt.isUnit()) {
      throw impl.err(DiagCode::LetValueIsUnit,
                     "const " + c.name + " 的初值没有类型（Unit），绑不住", c.line)
          .withHint("绑一个有值的表达式，比如一个数字、一段文本或者一次调用");
    }
    if (c.hasAnno) {
      const Ty at = impl.resolve(c.anno);
      if (!resultCompatible(vt, at)) {
        throw impl.err(DiagCode::AssignTypeMismatch,
                       c.name + " 的注解是 " + at.displayName() + "，初值却是 " +
                           vt.displayName(),
                       c.line)
            .withHint("注解可以不写；写了就要和推断出来的类型一致");
      }
    }
    impl.globals.insert({c.name, vt});
  }

  // 4. 函数体(需要非 const 才能把类型写回节点)
  for (size_t i = 0; i < program.decls.size(); ++i) {
    auto &d = program.decls[i];
    if (d.kind == Decl::Implementation) {
      for (auto &method : d.implementation.methods)
        for (auto &example : method.examples) checkExample(impl, method, example);
      continue;
    }
    if (d.kind != Decl::Fn) continue;
    if (!d.fn.typeParams.empty()) {
      struct GenericBindings {
        Impl &impl;
        std::set<std::string> assignable, consts;
        explicit GenericBindings(Impl &value) : impl(value), assignable(value.assignable), consts(value.consts) {
          impl.assignable.clear(); impl.consts.clear();
        }
        ~GenericBindings() { impl.assignable = std::move(assignable); impl.consts = std::move(consts); }
      } genericBindings(impl);
      validateCollectionUpdates(impl, d.fn);
      impl.validateTraitCalls(d.fn);
      Scope independent = impl.globals;
      std::function<void(Expr &)> validate = [&](Expr &e) {
        if (!dependsOnGeneric(impl, e, independent)) { implInfer(impl, e, independent); return; }
        for (auto &child : e.children) validate(child);
      };
      // Generic examples remain on the template; each call selects its own instance.
      for (auto &ex : d.fn.examples) checkExample(impl, d.fn, ex);
      for (auto &s : d.fn.prelude) {
        validate(s.expr);
        if (s.isBinding() && s.expr.hasTy) independent[s.name] = s.expr.ty;
        if (s.kind == Stmt::Let) impl.assignable.insert(s.name);
        if (s.kind == Stmt::Const) impl.consts.insert(s.name);
      }
      for (auto &c : d.fn.clauses) {
        if (c.kind == Clause::When) {
          validate(c.cond);
          if (c.cond.hasTy && c.cond.ty.kind != Ty::Bool)
            throw impl.err(DiagCode::GuardNotBool, "generic condition must be Bool", c.line);
        }
        validate(c.body);
      }
      continue;
    }
    impl.loopEnv.depth = 0;
    impl.checkFn(d.fn);
    typed.fnRet[i] = impl.fnSig.at(d.fn.name).ret;
    typed.fnParams[i] = impl.fnSig.at(d.fn.name).params;
  }

  // Recheck after forward enum fields and all specializations are registered.
  validateCollectionInputs(impl);
  for (const auto &input : impl.iteratorInputs) {
    std::set<std::string> seen;
    if (!impl.iteratorElementSafe(input.first, seen))
      throw impl.err(DiagCode::ArgTypeMismatch, "Iterator cannot retain Unit or closure values", input.second);
  }
  analyzeRecursiveEnums(impl);
  typed.recursiveEnums = impl.recursiveEnums;
  typed.boxedFields = impl.boxedFields;
  typed.variants = impl.variants;
  return typed;
}

}  // namespace thesis
