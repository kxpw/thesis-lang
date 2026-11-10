// Included inside the checker implementation's anonymous namespace.
TypeRef Impl::typeRef(const Ty &t) {
  TypeRef out;
  out.name = t.displayName();
  if (t.kind == Ty::Variant || t.kind == Ty::Payload) {
    const auto &e = program.decls.at(enumNames.at(t.enumName)).en;
    out.name = e.genericOrigin.empty() ? e.name : e.genericOrigin;
    out.args = e.typeArgs;
  } else if (t.kind == Ty::List || t.kind == Ty::Option) {
    if (t.elementUnknown || !t.element) throw ThesisError("unbound type parameter from empty container").withCode(DiagCode::TypeArgMismatch);
    out.name = t.kind == Ty::List ? "List" : "Option";
    out.args.push_back(typeRef(*t.element));
  } else if (t.kind == Ty::Collection) {
    out.name = t.enumName;
    for (const auto &a : t.fields) out.args.push_back(typeRef(a));
  } else if (t.kind == Ty::Result) {
    out.name = "Result"; out.args = {typeRef(*t.ok), typeRef(*t.err)};
  } else if (t.kind == Ty::Closure) {
    out.name = "Fn";
    for (const auto &p : t.params) out.args.push_back(typeRef(p));
    out.ret.push_back(typeRef(*t.ret));
  }
  return out;
}
void Impl::bind(const TypeRef &pattern, const Ty &actual, TypeBindings &bindings,
                const std::vector<TypeParameter> &params) {
  for (const auto &p : params) if (pattern.name == p.name) {
    if (!pattern.args.empty() || !pattern.ret.empty()) throw ThesisError("type parameter cannot take type arguments").withCode(DiagCode::TypeArgMismatch);
    if (actual.elementUnknown) return;
    auto found = bindings.find(p.name);
    if (found == bindings.end()) bindings[p.name] = typeRef(actual);
    else if (resolve(found->second) != resolve(typeRef(actual))) throw ThesisError("inconsistent type argument: " + p.name).withCode(DiagCode::TypeArgMismatch);
    return;
  }
  if (actual.elementUnknown) return;
  const auto concrete = typeRef(actual);
  if (pattern.name != concrete.name || pattern.args.size() != concrete.args.size() || pattern.ret.size() != concrete.ret.size())
    throw ThesisError("generic argument type mismatch").withCode(DiagCode::TypeArgMismatch);
  for (size_t i = 0; i < pattern.args.size(); ++i) bind(pattern.args[i], resolve(concrete.args[i]), bindings, params);
  for (size_t i = 0; i < pattern.ret.size(); ++i) bind(pattern.ret[i], resolve(concrete.ret[i]), bindings, params);
}
void Impl::registerFn(size_t index) {
  const auto &f = program.decls[index].fn;
  FnSig sig;
  sig.ret = f.hasRet ? resolve(f.ret) : Ty(Ty::Unit);
  for (const auto &p : f.params) sig.params.push_back(resolve(p.ty));
  fnSig[f.name] = std::move(sig);
}
void Impl::registerEnum(size_t index) {
  const auto &e = program.decls[index].en;
  enumNames[e.name] = index;
  enumTypes[e.name] = Ty::variant(e.name, "");
  for (const auto &v : e.variants) {
    variants.intern(e.name, v.name);
    VariantInfo info; info.hasFields = !v.params.empty();
    for (const auto &p : v.params) { info.fields.push_back(resolve(p.ty)); info.fieldNames.push_back(p.name); }
    variantInfo[{e.name, v.name}] = std::move(info);
  }
}
size_t Impl::instantiate(const std::string &name, const std::vector<TypeRef> &args, bool isEnum) {
  const auto index = (isEnum ? genericEnums : genericFns).at(name);
  const auto &source = program.decls[index];
  const auto &params = isEnum ? source.en.typeParams : source.fn.typeParams;
  if (params.size() != args.size()) throw ThesisError("generic type argument count mismatch").withCode(DiagCode::TypeArgMismatch);
  std::vector<TypeRef> canonical;
  for (const auto &a : args) { typeKey(a); canonical.push_back(typeRef(resolve(a))); }
  const auto &identity = isEnum ? source.en.canonicalIdentity : source.fn.canonicalIdentity;
  std::vector<TypeRef> identities;
  for (const auto &a : canonical) identities.push_back(typeIdentity(program, a));
  const auto symbol = specializationName(identity.empty() ? name : identity, identities);
  auto cached = instances.find(symbol);
  if (cached != instances.end()) return cached->second;
  checkTypeConstraints(params, canonical, constraints);
  if (instances.size() >= 128 || typeDepth >= 32) throw ThesisError("generic instantiation limit exceeded").withCode(DiagCode::ResourceLimit);
  TypeBindings bindings;
  for (size_t i = 0; i < params.size(); ++i) bindings[params[i].name] = canonical[i];
  Decl concrete = source;
  substituteDecl(concrete, bindings);
  if (!isEnum) concrete.fn.examples.clear();
  if (isEnum) { concrete.en.name = symbol; concrete.en.genericOrigin = name; concrete.en.typeArgs = canonical; }
  else { concrete.fn.name = symbol; concrete.fn.genericOrigin = name; concrete.fn.typeArgs = canonical; }
  const size_t result = program.decls.size();
  program.decls.push_back(std::move(concrete));
  instances[symbol] = result;
  ++typeDepth;
  if (isEnum) registerEnum(result); else registerFn(result);
  --typeDepth;
  return result;
}
