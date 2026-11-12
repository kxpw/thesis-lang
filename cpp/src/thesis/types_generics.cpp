#include "thesis/types_internal.h"
#include "thesis/collections.h"

namespace thesis::types_detail {

#include "thesis/generics_impl.inc"

void Impl::checkConstraint(const TypeParameter &parameter, const TypeRef &argument) {
  if (preparingTraits) { traitObligations.emplace_back(parameter, argument); return; }
  for (const auto &constraint : parameter.constraints) {
    if (!traits.count(constraint.name) || !constraint.args.empty() || !constraint.ret.empty())
      throw err(DiagCode::UnknownType, "unknown trait constraint: " + constraint.name, constraint.line);
    if (!traitMethods.count({constraint.name, typeKey(argument)}))
      throw err(DiagCode::ArgTypeMismatch, "unsatisfied trait constraint: " + constraint.name + " for " + formatType(argument), constraint.line);
  }
}

void Impl::prepareTraits() {
  preparingTraits = true;
  for (const auto &entry : traits) {
    const auto &trait = program.decls[entry.second].tr;
    std::set<std::string> names;
    for (const auto &method : trait.methods) {
      if (!names.insert(method.name).second) throw err(DiagCode::DuplicateName, "duplicate trait method: " + method.name, method.line);
      if (method.params.empty() || typeKey(method.params[0].ty) != typeKey(TypeRef{"Self"}))
        throw err(DiagCode::ArgTypeMismatch, "trait method requires first parameter self: Self", method.line);
      for (const auto &p : method.params) if (p.hasDefault)
        throw err(DiagCode::ArgTypeMismatch, "trait method defaults are not supported", p.line);
      std::function<void(const TypeRef &)> validate = [&](const TypeRef &t) {
        typeKey(t);
        if (t.name == "Self") {
          if (!t.args.empty() || !t.ret.empty()) throw err(DiagCode::ArgTypeMismatch, "Self cannot take type arguments", t.line);
          return;
        }
        std::function<bool(const TypeRef &)> containsSelf = [&](const TypeRef &v) {
          if (v.name == "Self") return true;
          for (const auto &a : v.args) if (containsSelf(a)) return true;
          for (const auto &r : v.ret) if (containsSelf(r)) return true;
          return false;
        };
        if (!containsSelf(t)) { resolve(t); return; }
        if (t.name == "List" || t.name == "Option") {
          if (t.args.size() != 1 || !t.ret.empty()) throw err(DiagCode::ArgTypeMismatch, "trait signature type arity mismatch", t.line);
        } else if (t.name == "Result") {
          if (t.args.size() != 2 || !t.ret.empty()) throw err(DiagCode::ArgTypeMismatch, "trait signature type arity mismatch", t.line);
        } else if (t.name == "Fn") {
          if (t.ret.size() != 1) throw err(DiagCode::ArgTypeMismatch, "trait signature type arity mismatch", t.line);
        } else if (genericEnums.count(t.name)) {
          if (program.decls[genericEnums.at(t.name)].en.typeParams.size() != t.args.size())
            throw err(DiagCode::ArgTypeMismatch, "trait signature type arity mismatch", t.line);
        } else throw err(DiagCode::UnknownType, "unknown trait signature type: " + t.name, t.line);
        for (const auto &a : t.args) validate(a);
        for (const auto &r : t.ret) validate(r);
      };
      for (const auto &p : method.params) validate(p.ty);
      validate(method.ret);
    }
  }
  const size_t count = program.decls.size();
  for (size_t i = 0; i < count; ++i) {
    const auto &d = program.decls[i];
    if (d.kind != Decl::Implementation) continue;
    auto &im = program.decls[i].implementation;
    if (!traits.count(im.trait.name) || !im.trait.args.empty() || !im.trait.ret.empty())
      throw err(DiagCode::UnknownType, "impl requires a non-generic trait: " + im.trait.name, im.line);
    const TypeRef target = typeRef(resolve(im.target));
    if (target.name == "Unit") throw err(DiagCode::ArgTypeMismatch, "Unit cannot implement a receiver trait", im.line);
    const auto key = std::make_pair(im.trait.name, typeKey(target));
    if (traitMethods.count(key)) throw err(DiagCode::DuplicateName, "duplicate or overlapping trait impl: " + im.trait.name, im.line);
    auto &methods = traitMethods[key];
    const auto &trait = program.decls[traits.at(im.trait.name)].tr;
    const TypeBindings binding{{"Self", target}};
    std::set<std::string> provided;
    for (auto &method : im.methods) {
      if (!provided.insert(method.name).second) throw err(DiagCode::DuplicateName, "duplicate impl method: " + method.name, method.line);
      const FnDecl *signature = nullptr;
      for (const auto &candidate : trait.methods) if (candidate.name == method.name) signature = &candidate;
      if (!signature) throw err(DiagCode::UnknownFunction, "unknown impl method: " + method.name, method.line);
      if (!method.typeParams.empty() || !method.hasRet || method.params.size() != signature->params.size())
        throw err(DiagCode::ArgTypeMismatch, "trait method signature mismatch: " + method.name, method.line);
      if (resolve(method.ret) != resolve(substituteType(signature->ret, binding)))
        throw err(DiagCode::ArgTypeMismatch, "trait method return type mismatch: " + method.name, method.line);
      for (size_t p = 0; p < method.params.size(); ++p)
        if (method.params[p].hasDefault || resolve(method.params[p].ty) != resolve(substituteType(signature->params[p].ty, binding)))
          throw err(DiagCode::ArgTypeMismatch, "trait method parameter type mismatch: " + method.name, method.line);
      const auto &identity = trait.canonicalIdentity.empty() ? im.trait.name : trait.canonicalIdentity;
      const std::string symbol = "$trait$" + specializationName(identity + "." + method.name, {typeIdentity(program, target)});
      methods[method.name] = symbol;
      bool exists = false;
      for (const auto &f : program.decls) if (f.kind == Decl::Fn && f.fn.name == symbol) exists = true;
      if (!exists) {
        Decl f; f.fn = method; f.fn.sourceName = method.name; f.fn.name = symbol;
        f.fn.examples.clear();
        program.decls.push_back(std::move(f));
      }
      for (auto &example : method.examples) {
        example.call.callee().text = symbol;
        example.call.callee().sourceText = method.name;
      }
    }
    for (const auto &method : trait.methods) if (!methods.count(method.name))
      throw err(DiagCode::UnknownFunction, "missing trait method: " + method.name, im.line);
  }
  preparingTraits = false;
  for (const auto &obligation : traitObligations) checkConstraint(obligation.first, obligation.second);
  traitObligations.clear();
}

void Impl::validateTraitCalls(FnDecl &function) {
  // Symbolic declaration obligations only; concrete inference/ABI checks stay on
  // the existing specialization path. Never resolve a dependent TypeRef here.
  using SymbolicScope = std::map<std::string, TypeRef>;
  using MaybeType = std::optional<TypeRef>;
  // Internal alternatives retain obligations until concrete specialization checks compatibility.
  std::function<TypeRef(const TypeRef &, const TypeRef &)> mergeTypes;
  mergeTypes = [&](const TypeRef &a, const TypeRef &b) -> TypeRef {
    if (typeKey(a) == typeKey(b)) return a;
    if (a.name == b.name && a.name != "$alternatives" &&
        a.args.size() == b.args.size() && a.ret.size() == b.ret.size()) {
      TypeRef result = a;
      for (size_t i = 0; i < a.args.size(); ++i) result.args[i] = mergeTypes(a.args[i], b.args[i]);
      for (size_t i = 0; i < a.ret.size(); ++i) result.ret[i] = mergeTypes(a.ret[i], b.ret[i]);
      return result;
    }
    TypeRef result{"$alternatives"};
    for (const auto *type : {&a, &b}) {
      const auto alternatives = type->name == "$alternatives" ? type->args : std::vector<TypeRef>{*type};
      for (const auto &alternative : alternatives) {
        bool found = false;
        for (const auto &existing : result.args) if (typeKey(existing) == typeKey(alternative)) found = true;
        if (!found) result.args.push_back(alternative);
      }
    }
    return result;
  };
  const auto mergeResult = [&](MaybeType &result, const MaybeType &next) {
    if (next) result = result ? mergeTypes(*result, *next) : *next;
  };
  std::function<void(const TypeRef &, const std::string &, size_t)> requireBound;
  requireBound = [&](const TypeRef &receiver, const std::string &trait, size_t line) {
    if (receiver.name == "$alternatives") {
      for (const auto &alternative : receiver.args) requireBound(alternative, trait, line);
      return;
    }
    for (const auto &p : function.typeParams) if (receiver.name == p.name) {
      for (const auto &c : p.constraints) if (c.name == trait) return;
      throw err(DiagCode::ArgTypeMismatch, "dependent method requires trait bound: " + p.name + ": " + trait, line);
    }
  };
  std::function<void(const TypeRef &, size_t)> validateType;
  validateType = [&](const TypeRef &type, size_t line) {
    const auto found = genericEnums.find(type.name);
    if (found != genericEnums.end()) {
      const auto &params = program.decls[found->second].en.typeParams;
      for (size_t i = 0; i < params.size() && i < type.args.size(); ++i)
        for (const auto &constraint : params[i].constraints)
          requireBound(type.args[i], constraint.name, line);
    }
    for (const auto &argument : type.args) validateType(argument, line);
    for (const auto &result : type.ret) validateType(result, line);
  };
  std::function<void(const TypeRef &, const TypeRef &, TypeBindings &, const std::vector<TypeParameter> &)> bindSymbolic;
  bindSymbolic = [&](const TypeRef &pattern, const TypeRef &actual, TypeBindings &bindings,
                     const std::vector<TypeParameter> &params) {
    for (const auto &p : params) if (pattern.name == p.name) {
      const auto found = bindings.find(p.name);
      if (found == bindings.end()) bindings.emplace(p.name, actual);
      else found->second = mergeTypes(found->second, actual);
      return;
    }
    if (actual.name == "$alternatives") {
      for (const auto &alternative : actual.args) bindSymbolic(pattern, alternative, bindings, params);
      return;
    }
    if (pattern.name != actual.name || pattern.args.size() != actual.args.size() || pattern.ret.size() != actual.ret.size()) return;
    for (size_t i = 0; i < pattern.args.size(); ++i) bindSymbolic(pattern.args[i], actual.args[i], bindings, params);
    for (size_t i = 0; i < pattern.ret.size(); ++i) bindSymbolic(pattern.ret[i], actual.ret[i], bindings, params);
  };
  std::function<MaybeType(Expr &, SymbolicScope &)> visit;
  visit = [&](Expr &e, SymbolicScope &scope) -> MaybeType {
    for (const auto &argument : e.typeArgs) validateType(argument, e.line);
    if (e.kind == ExprKind::Ident) {
      const auto it = scope.find(e.text);
      return it == scope.end() ? MaybeType{} : MaybeType{it->second};
    }
    if (e.kind == ExprKind::Closure) {
      auto inner = scope;
      TypeRef signature{"Fn"};
      for (const auto &p : e.closureParams) {
        validateType(p.ty, e.line);
        inner[p.name] = p.ty;
        signature.args.push_back(p.ty);
      }
      const auto result = visit(e.childAt(0), inner);
      if (!result) return std::nullopt;
      signature.ret.push_back(*result);
      return signature;
    }
    if (e.kind == ExprKind::Block) {
      auto inner = scope;
      MaybeType result;
      for (auto &child : e.children) result = visit(child, inner);
      return result;
    }
    if (e.kind == ExprKind::For) {
      const auto source = visit(e.childAt(0), scope);
      visit(e.childAt(1), scope);
      auto inner = scope;
      inner.erase(e.text);
      if (source && !source->args.empty()) inner[e.text] = source->args[0];
      else inner[e.text] = TypeRef{"Int"};
      if (!e.forValueName.empty()) {
        inner.erase(e.forValueName);
        if (source && source->name == "Map" && source->args.size() == 2)
          inner[e.forValueName] = source->args[1];
      }
      visit(e.loopBody(), inner);
      return TypeRef{"Unit"};
    }
    if (e.kind == ExprKind::Match) {
      const auto source = visit(e.childAt(0), scope);
      MaybeType result;
      for (size_t i = 0; i < e.matchArms.size(); ++i) {
        const auto &arm = e.matchArms[i];
        auto inner = scope;
        for (const auto &name : arm.binders) inner.erase(name);
        if (source && !arm.isOtherwise) {
          if (source->name == "Option" && arm.binders.size() == 1 && source->args.size() == 1)
            inner[arm.binders[0]] = source->args[0];
          if (source->name == "Result" && arm.binders.size() == 1 && source->args.size() == 2)
            inner[arm.binders[0]] = source->args[arm.variant == "Ok" ? 0 : 1];
          const auto en = genericEnums.count(source->name) ? genericEnums.find(source->name)->second :
              (enumNames.count(source->name) ? enumNames.find(source->name)->second : program.decls.size());
          if (en < program.decls.size()) {
            const auto &declaration = program.decls[en].en;
            TypeBindings bindings;
            for (size_t j = 0; j < declaration.typeParams.size() && j < source->args.size(); ++j)
              bindings[declaration.typeParams[j].name] = source->args[j];
            for (const auto &v : declaration.variants) if (v.name == arm.variant)
              for (size_t j = 0; j < arm.binders.size() && j < v.params.size(); ++j)
                inner[arm.binders[j]] = substituteType(v.params[j].ty, bindings);
          }
        }
        mergeResult(result, visit(e.children[i + 1], inner));
      }
      return result;
    }
    std::vector<MaybeType> children;
    for (auto &child : e.children) children.push_back(visit(child, scope));
    if (e.kind == ExprKind::Bind) {
      scope.erase(e.text);
      if (!children.empty() && children[0]) scope[e.text] = *children[0];
    }
    if (e.kind == ExprKind::Int) return TypeRef{"Int"};
    if (e.kind == ExprKind::Float) return TypeRef{"Float"};
    if (e.kind == ExprKind::Bool) return TypeRef{"Bool"};
    if (e.kind == ExprKind::Text || e.kind == ExprKind::Template) return TypeRef{"Text"};
    if (e.kind == ExprKind::List) {
      MaybeType element;
      for (const auto &child : children) mergeResult(element, child);
      if (element) return TypeRef{"List", {*element}};
    }
    if (e.kind == ExprKind::Unary && !children.empty() && children[0]) return children[0];
    if (e.kind == ExprKind::When) {
      MaybeType result;
      for (size_t i = 1; i < children.size(); i += 2) mergeResult(result, children[i]);
      return result;
    }
    if (e.kind == ExprKind::Field && e.childAt(0).kind == ExprKind::Ident) {
      const auto &base = e.childAt(0);
      if (!scope.count(base.text) && (genericEnums.count(base.text) || enumNames.count(base.text))) {
        TypeRef result{base.text, base.typeArgs.empty() ? e.typeArgs : base.typeArgs};
        validateType(result, e.line);
        return result;
      }
    }
    const bool projection = e.kind == ExprKind::Proj ||
        (e.kind == ExprKind::Field && e.childAt(0).kind == ExprKind::Ident && scope.count(e.childAt(0).text));
    if (projection && !children.empty() && children[0]) {
      const auto &source = *children[0];
      const auto en = genericEnums.count(source.name) ? genericEnums.at(source.name) :
          (enumNames.count(source.name) ? enumNames.at(source.name) : program.decls.size());
      if (en < program.decls.size()) {
        const auto &declaration = program.decls[en].en;
        if (declaration.variants.size() != 1)
          throw err(DiagCode::ProjNotStruct, "不能直接读取 " + source.name + "." + e.text +
              "：这个枚举有 " + std::to_string(declaration.variants.size()) + " 个变体", e.line)
              .withHint("多变体枚举必须先用 match 解构");
        TypeBindings bindings;
        for (size_t i = 0; i < declaration.typeParams.size() && i < source.args.size(); ++i)
          bindings[declaration.typeParams[i].name] = source.args[i];
        for (const auto &p : declaration.variants.front().params)
          if (p.name == e.text) return substituteType(p.ty, bindings);
        throw err(DiagCode::ProjNotStruct, source.name + " 没有字段 " + e.text, e.line)
            .withHint("检查字段名的拼写；字段名就是唯一变体声明里的参数名");
      }
      bool dependent = source.name == "$alternatives";
      for (const auto &parameter : function.typeParams) dependent = dependent || parameter.name == source.name;
      if (!dependent)
        throw err(DiagCode::ProjNotStruct, source.name + " 没有字段 " + e.text + " 可以取", e.line)
            .withHint("字段投影只对恰好有一个变体的枚举有效");
    }
    if (e.kind != ExprKind::Call) return std::nullopt;
    const auto &callee = e.callee();
    if (callee.kind == ExprKind::Field && callee.childAt(0).kind == ExprKind::Ident) {
      const auto &base = callee.childAt(0);
      const auto found = traits.find(base.text);
      if (found != traits.end() && !scope.count(base.text)) {
        const FnDecl *signature = nullptr;
        for (const auto &m : program.decls[found->second].tr.methods) if (m.name == callee.text) signature = &m;
        if (!signature) throw err(DiagCode::UnknownFunction, "unknown trait method: " + callee.text, e.line);
        if (e.argCount() != signature->params.size())
          throw err(DiagCode::WrongArgCount, "trait method argument count mismatch: " + callee.text, e.line);
        if (!children[1]) return std::nullopt;
        requireBound(*children[1], found->first, e.line);
        return substituteType(signature->ret, TypeBindings{{"Self", *children[1]}});
      }
      if (base.text == "Option" && !enumNames.count(base.text) && callee.text == "Some" &&
          e.argCount() == 1 && children[1]) return TypeRef{"Option", {*children[1]}};
      if (!scope.count(base.text) && (genericEnums.count(base.text) || enumNames.count(base.text)))
        return children[0];
    }
    if (callee.kind == ExprKind::Closure && children[0] && children[0]->ret.size() == 1)
      return children[0]->ret[0];
    if (callee.kind != ExprKind::Ident) return std::nullopt;
    const auto local = scope.find(callee.text);
    if (local != scope.end())
      return local->second.name == "Fn" && local->second.ret.size() == 1 ? MaybeType{local->second.ret[0]} : MaybeType{};
    const FnDecl *signature = nullptr;
    for (const auto &d : program.decls) if (d.kind == Decl::Fn && d.fn.name == callee.text) { signature = &d.fn; break; }
    if (signature) {
      TypeBindings bindings;
      for (size_t i = 0; i < callee.typeArgs.size() && i < signature->typeParams.size(); ++i)
        bindings[signature->typeParams[i].name] = callee.typeArgs[i];
      for (size_t i = 0; i < e.argCount() && i < signature->params.size(); ++i)
        if (children[i + 1]) bindSymbolic(signature->params[i].ty, *children[i + 1], bindings, signature->typeParams);
      for (const auto &p : signature->typeParams) if (bindings.count(p.name))
        for (const auto &c : p.constraints) requireBound(bindings.at(p.name), c.name, e.line);
      if (!signature->hasRet) return TypeRef{"Unit"};
      const auto result = substituteType(signature->ret, bindings);
      validateType(result, e.line);
      return result;
    }
    if (e.argCount() && children[1]) {
      if (callee.text == "Some") return TypeRef{"Option", {*children[1]}};
    }
    if (callee.text == "list_get" && e.argCount() == 2) {
      if (children[1] && children[1]->name == "List" && children[1]->args.size() == 1)
        return TypeRef{"Option", {children[1]->args[0]}};
      return std::nullopt;
    }
    if ((callee.text == "list_set" && e.argCount() == 3) ||
        (callee.text == "list_append" && e.argCount() == 2)) {
      MaybeType element;
      if (children[1] && children[1]->name == "List" && children[1]->args.size() == 1)
        element = children[1]->args[0];
      mergeResult(element, children.back());
      if (element) return TypeRef{"List", {*element}};
    }
    if (e.argCount() == 1) {
      if (callee.text == "float_from_int") return TypeRef{"Float"};
      if (callee.text == "int_from_float") return TypeRef{"Option", {TypeRef{"Int"}}};
      if (callee.text == "text_from_float") return TypeRef{"Text"};
      if (callee.text == "text_to_float") return TypeRef{"Option", {TypeRef{"Float"}}};
    }
    // Text 操作:返回值与实参无关,所以只固定形状,不看 children。
    if (callee.text == "text_len" && e.argCount() == 1) return TypeRef{"Int"};
    if (callee.text == "text_slice" && e.argCount() == 3) return TypeRef{"Text"};
    if (callee.text == "text_contains" && e.argCount() == 2) return TypeRef{"Bool"};
    if (callee.text == "text_from_int" && e.argCount() == 1) return TypeRef{"Text"};
    if (callee.text == "text_to_int" && e.argCount() == 1) return TypeRef{"Option", {TypeRef{"Int"}}};
    if (callee.text == "env_get" && e.argCount() == 1) return TypeRef{"Option", {TypeRef{"Text"}}};
    if (const auto *builtin = collectionBuiltin(callee.text)) {
      if (builtin->action == 'n') {
        const size_t samples = builtin->kind == 0 ? 2 : 1;
        if (e.argCount() != 0 && e.argCount() != samples) return std::nullopt;
      } else if (e.argCount() != static_cast<size_t>(builtin->argc)) return std::nullopt;
      if (builtin->action == 'n' || builtin->action == 'e') {
        TypeRef collection{builtin->type};
        for (size_t i = 1; i < children.size(); ++i) {
          if (!children[i]) return std::nullopt;
          collection.args.push_back(*children[i]);
        }
        return collection;
      }
      if (builtin->action == 'r') {
        if (children[1] && children[1]->name == builtin->type && children[1]->args.size() == 2)
          return TypeRef{"Option", {children[1]->args[1]}};
        return std::nullopt;
      }
      if (builtin->action == 'w') return children.size() > 1 ? children[1] : MaybeType{};
      return TypeRef{"Bool"};
    }
    return std::nullopt;
  };
  SymbolicScope locals;
  if (function.hasRet) validateType(function.ret, function.line);
  for (auto &p : function.params) {
    validateType(p.ty, p.line);
    if (p.hasDefault) visit(p.defaultExpr, locals);
    locals[p.name] = p.ty;
  }
  for (auto &s : function.prelude) {
    const auto type = visit(s.expr, locals);
    if (s.isBinding()) {
      locals.erase(s.name);
      if (s.hasAnno) {
        validateType(s.anno, s.line);
        locals[s.name] = s.anno;
      } else if (type) locals[s.name] = *type;
    }
  }
  for (auto &c : function.clauses) { visit(c.cond, locals); visit(c.body, locals); }
}

bool dependsOnGeneric(Impl &impl, Expr &e, const Scope &known) {
  bool dependent = !e.typeArgs.empty() || e.kind == ExprKind::Closure || e.kind == ExprKind::Match ||
                   e.kind == ExprKind::Block || e.kind == ExprKind::While || e.kind == ExprKind::For ||
                   e.kind == ExprKind::Break || e.kind == ExprKind::Continue;
  if (e.kind == ExprKind::Ident) {
    dependent = !known.count(e.text);
  }
  for (auto &c : e.children) dependent = dependsOnGeneric(impl, c, known) || dependent;
  return dependent;
}

}  // namespace thesis::types_detail
