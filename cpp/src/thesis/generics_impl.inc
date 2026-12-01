// Included inside the checker implementation's anonymous namespace.
TypeRef Impl::typeRef(const Ty &t, size_t line) {
  if (t.pendingArgs)
    throw genericErr(DiagCode::UnknownType, "无法推断空集合的类型参数", line,
                     "给这个空集合一个类型标注，或者让上下文告诉它元素是什么类型");
  TypeRef out;
  out.line = line;  // 合成出来的 TypeRef 也要有位置：它出错时报的是调用者那一行。
  out.name = t.displayName();
  if (t.kind == Ty::Variant || t.kind == Ty::Payload) {
    const auto &e = program.decls.at(enumNames.at(t.enumName)).en;
    out.name = e.genericOrigin.empty() ? e.name : e.genericOrigin;
    out.args = e.typeArgs;
  } else if (t.kind == Ty::List || t.kind == Ty::Option) {
    if (t.elementUnknown || !t.element)
      throw genericErr(DiagCode::TypeArgMismatch, "空容器里的元素类型还没定下来", line,
                       "写清楚元素类型（例如 List<Int>），或者把它放进一个有类型的上下文里");
    out.name = t.kind == Ty::List ? "List" : "Option";
    out.args.push_back(typeRef(*t.element, line));
  } else if (t.kind == Ty::Collection) {
    out.name = t.enumName;
    for (const auto &a : t.fields) out.args.push_back(typeRef(a, line));
  } else if (t.kind == Ty::Sized) {
    out.name = t.enumName;
  } else if (t.kind == Ty::Tuple) {
    out.name = "Tuple";
    for (const auto &field : t.fields) out.args.push_back(typeRef(field, line));
  } else if (t.kind == Ty::Result) {
    out.name = "Result"; out.args = {typeRef(*t.ok, line), typeRef(*t.err, line)};
  } else if (t.kind == Ty::Closure) {
    out.name = "Fn";
    for (const auto &p : t.params) out.args.push_back(typeRef(p, line));
    out.ret.push_back(typeRef(*t.ret, line));
  }
  return out;
}
void Impl::bind(const TypeRef &pattern, const Ty &actual, TypeBindings &bindings,
                const std::vector<TypeParameter> &params, size_t line) {
  const size_t where = pattern.line != 0 ? pattern.line : line;
  for (const auto &p : params) if (pattern.name == p.name) {
    if (!pattern.args.empty() || !pattern.ret.empty())
      throw genericErr(DiagCode::TypeArgMismatch,
                       "类型参数不能带类型实参：" + pattern.name, where,
                       "类型参数只能单独写；实参写在调用处的 ::<…> 里");
    if (actual.elementUnknown || actual.pendingArgs) return;
    auto found = bindings.find(p.name);
    if (found == bindings.end()) bindings[p.name] = typeRef(actual, where);
    else if (resolve(found->second) != resolve(typeRef(actual, where)))
      throw genericErr(DiagCode::TypeArgMismatch,
                       "同一个类型参数被推成了两种类型：" + p.name, where,
                       "检查每个实参；对不上时显式写 f::<Int>(…)");
    return;
  }
  if (actual.elementUnknown || actual.pendingArgs) return;
  const auto concrete = typeRef(actual, where);
  if (pattern.name != concrete.name || pattern.args.size() != concrete.args.size() || pattern.ret.size() != concrete.ret.size())
    throw genericErr(DiagCode::TypeArgMismatch,
                     "实参类型 " + concrete.name + " 和形参类型 " + pattern.name + " 对不上", where,
                     "把实参改成形参声明的类型；泛型参数可以用 ::<…> 显式指定");
  for (size_t i = 0; i < pattern.args.size(); ++i) bind(pattern.args[i], resolve(concrete.args[i]), bindings, params, where);
  for (size_t i = 0; i < pattern.ret.size(); ++i) bind(pattern.ret[i], resolve(concrete.ret[i]), bindings, params, where);
}
void Impl::registerFn(size_t index) {
  const auto &f = program.decls[index].fn;
  FnSig sig;
  sig.ret = f.hasRet ? resolve(f.ret) : Ty(Ty::Unit);
  for (const auto &p : f.params) sig.params.push_back(resolve(p.ty));
  fnSig[f.name] = std::move(sig);
}
void Impl::registerEnum(size_t index) {
  registerEnumShape(*this, index);
  analyzeRecursiveEnums(*this);
}
size_t Impl::instantiate(const std::string &name, const std::vector<TypeRef> &args, bool isEnum,
                         size_t line) {
  const auto index = (isEnum ? genericEnums : genericFns).at(name);
  const auto &source = program.decls[index];
  const auto &params = isEnum ? source.en.typeParams : source.fn.typeParams;
  if (params.size() != args.size())
    throw genericErr(DiagCode::TypeArgMismatch, "泛型实参个数不对：" + name, line,
                     "按声明写全类型实参，数量要和 typeParams 一致");
  std::vector<TypeRef> canonical;
  for (const auto &a : args) { typeKey(a); canonical.push_back(typeRef(resolve(a), a.line != 0 ? a.line : line)); }
  // specs/foreign-handle-design.md：句柄不能作为类型实参。泛型实例化会把 T
  // 展开到任意位置（字段、容器、闭包），而句柄只允许裸露出现；在这里拦一次，
  // 比等展开之后逐处解释更准确。嵌套形态（List<ForeignHandle> 之类）已经在
  // resolve 里拒掉了，这里只剩裸露的 ForeignHandle。
  for (const auto &a : canonical) {
    if (a.name == "ForeignHandle" && a.args.empty() && a.ret.empty())
      throw genericErr(DiagCode::ForeignHandleMisplaced,
                       "C 句柄 ForeignHandle 不能作为泛型类型实参", line,
                       "泛型会把类型实参展开到字段、容器或闭包里，而句柄只能裸露出现；"
                       "不要用泛型包装句柄");
  }
  const auto &identity = isEnum ? source.en.canonicalIdentity : source.fn.canonicalIdentity;
  std::vector<TypeRef> identities;
  for (const auto &a : canonical) identities.push_back(typeIdentity(program, a));
  const auto symbol = specializationName(identity.empty() ? name : identity, identities, program.file, line);
  auto cached = instances.find(symbol);
  if (cached != instances.end()) return cached->second;
  checkTypeConstraints(params, canonical, constraints, program.file, line);
  if (instances.size() >= 128 || typeDepth >= 32)
    throw genericErr(DiagCode::ResourceLimit, "泛型实例化超过上限（128 个实例，32 层嵌套）", line,
                     "泛型组合太多；把重复的实例收敛成一个具名类型");
  TypeBindings bindings;
  for (size_t i = 0; i < params.size(); ++i) bindings[params[i].name] = canonical[i];
  Decl concrete = source;
  substituteDecl(concrete, bindings, program.file, line);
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

// ---- 泛型 trait impl（`impl<T> Trait for List<T>`）--------------------------
//
// 注册时只存形态；某个具体接收者第一次来分发时才在这里展开。展开用的是和泛型
// 枚举/函数同一套 `substituteDecl`，所以 `impl<T> Size for List<T>` 对 `List<Int>`
// 生成的方法符号，和手写 `impl Size for List<Int>` 完全一样 —— 分发点不用分两种情况。

bool Impl::tryBind(const TypeRef &pattern, const TypeRef &actual, TypeBindings &bindings,
                   const std::vector<TypeParameter> &params, size_t line) {
  (void)line;
  for (const auto &parameter : params) {
    if (pattern.name != parameter.name) continue;
    if (!pattern.args.empty() || !pattern.ret.empty()) return false;
    const auto found = bindings.find(parameter.name);
    if (found == bindings.end()) { bindings[parameter.name] = actual; return true; }
    return resolve(found->second) == resolve(actual);
  }
  if (pattern.name != actual.name || pattern.args.size() != actual.args.size() ||
      pattern.ret.size() != actual.ret.size())
    return false;
  for (size_t i = 0; i < pattern.args.size(); ++i)
    if (!tryBind(pattern.args[i], actual.args[i], bindings, params, line)) return false;
  for (size_t i = 0; i < pattern.ret.size(); ++i)
    if (!tryBind(pattern.ret[i], actual.ret[i], bindings, params, line)) return false;
  return true;
}

void Impl::instantiateTraitImpl(const GenericTraitImpl &generic, const TypeBindings &bindings,
                                const TypeRef &receiver, size_t line) {
  const auto key = std::make_pair(generic.trait, typeKey(receiver));
  if (traitMethods.count(key)) return;
  for (const auto &parameter : generic.params) {
    const auto bound = bindings.find(parameter.name);
    if (bound == bindings.end())
      throw genericErr(DiagCode::TypeArgMismatch,
                       "泛型 impl 的类型参数推不出来：" + parameter.name, line,
                       "在 impl 的目标类型里用上它，或者去掉这个参数");
    checkConstraint(parameter, bound->second);
  }
  const auto &impl = program.decls[generic.decl].implementation;
  const auto &trait = program.decls[traits.at(generic.trait)].tr;
  const std::string identity = trait.canonicalIdentity.empty() ? generic.trait : trait.canonicalIdentity;
  const TypeRef targetIdentity = typeIdentity(program, receiver);
  auto &methods = traitMethods[key];
  for (const auto &method : impl.methods) {
    const std::string symbol = "$trait$" + specializationName(identity + "." + method.name,
                                                              {targetIdentity}, program.file, line);
    methods[method.name] = symbol;
    bool exists = false;
    for (const auto &f : program.decls)
      if (f.kind == Decl::Fn && f.fn.name == symbol) exists = true;
    if (exists) continue;
    Decl concrete;
    concrete.kind = Decl::Fn;
    concrete.fn = method;
    substituteDecl(concrete, bindings, program.file, line);
    concrete.fn.sourceName = method.name;
    concrete.fn.name = symbol;
    concrete.fn.examples.clear();
    concrete.ownerFile = program.decls[generic.decl].ownerFile;
    program.decls.push_back(std::move(concrete));
    // 立刻登记签名：同一个调用点在这之后马上要按名字查它。函数体的类型检查
    // 和普通函数实例一样，交给主循环后面追加的那几轮（`program.decls` 在增长）。
    registerFn(program.decls.size() - 1);
  }
}

std::map<std::string, std::string> *Impl::findTraitImpl(const std::string &trait,
                                                        const TypeRef &receiver, size_t line) {
  const auto key = std::make_pair(trait, typeKey(receiver));
  auto exact = traitMethods.find(key);
  if (exact != traitMethods.end()) return &exact->second;
  if (genericTraitImpls.empty()) return nullptr;
  const GenericTraitImpl *winner = nullptr;
  for (const auto &generic : genericTraitImpls) {
    if (generic.trait != trait) continue;
    TypeBindings bindings;
    if (!tryBind(generic.target, receiver, bindings, generic.params, line)) continue;
    if (bindings.size() != generic.params.size()) continue;
    if (winner != nullptr) {
      // 4.3 当初拒绝泛型 impl 的理由就在这里：两条泛型 impl 同时匹配一个具体
      // 类型时，选谁都是猜。所以不按声明顺序悄悄取第一条 —— 直接报错，
      // 让作者把它们写成不重叠的形态。
      throw genericErr(DiagCode::DuplicateName,
                       "泛型 impl 重叠：" + trait + " 在 " + formatType(receiver) + " 上有两份实现",
                       line,
                       "把两条 impl 的目标类型改成不重叠（例如一个只写 List<Int>），"
                       "或者把共用的部分抽成一个 trait");
    }
    winner = &generic;
    instantiateTraitImpl(generic, bindings, receiver, line);
  }
  if (winner == nullptr) return nullptr;
  auto made = traitMethods.find(key);
  return made == traitMethods.end() ? nullptr : &made->second;
}
