#include "thesis/types_internal.h"
#include "thesis/service_builtins.h"
#include "thesis/collections.h"

namespace thesis::types_detail {

#include "thesis/generics_impl.inc"

void Impl::checkConstraint(const TypeParameter &parameter, const TypeRef &argument) {
  if (preparingTraits) { traitObligations.emplace_back(parameter, argument); return; }
  for (const auto &constraint : parameter.constraints) {
    if (!traits.count(constraint.name) || !constraint.args.empty() || !constraint.ret.empty())
      throw genericErr(DiagCode::UnknownType, "没有这个 trait 约束：" + constraint.name, constraint.line,
                       "约束只能写本文件声明过的 trait 名字；检查拼写，或者先声明这个 trait");
    if (findTraitImpl(constraint.name, argument, constraint.line) == nullptr)
      throw genericErr(DiagCode::ArgTypeMismatch,
                       "类型 " + formatType(argument) + " 没有实现 " + constraint.name, constraint.line,
                       "给 " + formatType(argument) + " 写一份 impl " + constraint.name + "；约束只约束得住声明过实现的目标");
  }
}

void Impl::prepareDerives() {
  // 产出顺序固定：Eq 先于 Show；请求按枚举声明顺序。这样生成的 trait / impl
  // 顺序只取决于源码，诊断与目标码都稳定。
  struct Request {
    size_t decl = 0;
    std::string kind;
    size_t line = 0;
  };
  std::vector<Request> requests;
  bool sawDerive = false;

  auto shownName = [](const EnumDecl &en) {
    const size_t hash = en.canonicalIdentity.rfind('#');
    return hash == std::string::npos ? en.name : en.canonicalIdentity.substr(hash + 1);
  };
  auto unsupported = [&](const std::string &message, size_t line, const std::string &hint) {
    return genericErr(DiagCode::DeriveUnsupported, message, line, hint);
  };

  // 第一遍：名字、重复、泛型。字段检查留到 Json 被拒之后 —— 一个还没实现的
  // 派生不该先把读者引到别的问题上。
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const Decl &d = program.decls[i];
    if (d.kind != Decl::Enum || d.en.derives.empty()) continue;
    sawDerive = true;
    const EnumDecl &en = d.en;
    if (!en.typeParams.empty())
      throw unsupported("泛型枚举不能派生：" + shownName(en), en.line,
                        "4.3 的范围里没有泛型 impl；给具体类型写一份手写 impl Eq / Show");
    std::set<std::string> seen;
    for (const DeriveSpec &spec : en.derives) {
      if (spec.name != "Eq" && spec.name != "Show" && spec.name != "Json")
        throw unsupported("不认识的派生 " + spec.name, spec.line,
                          "可派生的只有 Eq、Show、Json 三个，且区分大小写");
      if (!seen.insert(spec.name).second)
        throw unsupported("派生 " + spec.name + " 写了两次", spec.line,
                          "同一个派生只写一遍");
      // P0-3：`Json` 也进同一张请求表 —— 它生成的是普通 trait `Json` 与普通
      // impl，和 Eq / Show 走完全相同的静态分发。
      requests.push_back({i, spec.name, spec.line});
    }
  }
  if (!sawDerive) return;

  // 声明处校验字段：不可比较 / 不可显示的字段在 enum 那一行就报出来，
  // 而不是等一百行之外的 `==` 或 example 才炸。递归类型要沿有环的类型图
  // 终止：同一个枚举名第二次出现就是回到了圈上，按「已经检查过」处理。
  std::set<std::string> visiting;
  std::function<std::string(const Ty &)> problemOf = [&](const Ty &type) -> std::string {
    switch (type.kind) {
      case Ty::Unit: case Ty::Int: case Ty::Float: case Ty::Bool: case Ty::Text: case Ty::Path:
      case Ty::Bytes: case Ty::Decimal: case Ty::BigInt:
        return "";
      case Ty::FloatArray:
        return "FloatArray（元素是裸 Float，没有结构相等）";
      case Ty::Closure:
        return "Fn（闭包没有结构相等，也没有稳定文本）";
      case Ty::Capability:
        return "能力（不是数据，不能比较或打印）";
      case Ty::Option: case Ty::List:
        if (!type.element || type.elementUnknown) return "元素类型还没定下来";
        return problemOf(*type.element);
      case Ty::Result:
        if (type.resultPartial || !type.ok || !type.err) return "未定分支的 Result";
        return problemOf(*type.ok) + problemOf(*type.err);
      case Ty::Collection:
        if (type.enumName != "Map" && type.enumName != "Set")
          return type.enumName + "（集合以外的句柄没有结构相等）";
        for (const Ty &field : type.fields) {
          const std::string why = problemOf(field);
          if (!why.empty()) return why;
        }
        return "";
      case Ty::Variant: case Ty::Payload: {
        if (!visiting.insert(type.enumName).second) return "";
        std::string why;
        for (const Decl &decl : program.decls) {
          if (decl.kind != Decl::Enum || decl.en.name != type.enumName) continue;
          for (const VariantDecl &variant : decl.en.variants) {
            for (const Param &field : variant.params) {
              why = problemOf(resolve(field.ty));
              if (!why.empty()) break;
            }
            if (!why.empty()) break;
          }
          break;
        }
        visiting.erase(type.enumName);
        if (!why.empty()) return why;
        for (const Decl &decl : program.decls)
          if (decl.kind == Decl::Enum && decl.en.name == type.enumName) return "";
        return type.displayName() + "（找不到枚举声明）";
      }
    }
    return "";
  };
  // P0-3：`Json` 的字段前提与 Eq/Show 不同 —— 它要的是「能编码成 JSON 的值」。
  // 递归类型同样沿有环图终止。这一版支持 Int / Bool / Text / Float / Option /
  // List / 嵌套的具名枚举；其余类型明确拒绝（不是「以后再说」，是还没有编码规则）。
  std::set<std::string> jsonVisiting;
  std::function<std::string(const Ty &)> jsonProblemOf = [&](const Ty &type) -> std::string {
    switch (type.kind) {
      case Ty::Unit: case Ty::Int: case Ty::Float: case Ty::Bool: case Ty::Text:
        return "";
      case Ty::Path: return "Path（JSON 里没有路径类型；先转成 Text）";
      case Ty::Decimal: return "Decimal（定点数的 JSON 表示还没定）";
      case Ty::BigInt: return "BigInt（超出 JSON 数字范围）";
      case Ty::Bytes: return "Bytes（需要 base64 约定，还没定）";
      case Ty::FloatArray: return "FloatArray（没有逐元素的结构）";
      case Ty::Closure: return "Fn（闭包不是数据）";
      case Ty::Capability: return "能力（不是数据）";
      case Ty::Option: case Ty::List:
        if (!type.element || type.elementUnknown) return "元素类型还没定下来";
        return jsonProblemOf(*type.element);
      case Ty::Result: return "Result（先 match 开，再编码其中一支）";
      case Ty::Collection: return type.enumName + "（这一版只编码 List）";
      case Ty::Variant: case Ty::Payload: {
        if (!jsonVisiting.insert(type.enumName).second) return "";
        std::string why;
        bool found = false;
        for (const Decl &decl : program.decls) {
          if (decl.kind != Decl::Enum || decl.en.name != type.enumName) continue;
          found = true;
          if (std::none_of(decl.en.derives.begin(), decl.en.derives.end(),
                           [](const DeriveSpec &spec) { return spec.name == "Json"; }))
            why = decl.en.name + "（被编码的类型自己也要 derive Json）";
          if (!why.empty()) break;
          for (const VariantDecl &variant : decl.en.variants) {
            for (const Param &field : variant.params) {
              why = jsonProblemOf(resolve(field.ty));
              if (!why.empty()) break;
            }
            if (!why.empty()) break;
          }
          break;
        }
        jsonVisiting.erase(type.enumName);
        if (!why.empty()) return why;
        return found ? "" : type.displayName() + "（找不到枚举声明）";
      }
    }
    return "";
  };
  for (const Request &request : requests) {
    const Decl &d = program.decls[request.decl];
    const bool json = request.kind == "Json";
    for (const VariantDecl &variant : d.en.variants)
      for (const Param &field : variant.params) {
        const std::string why =
            json ? jsonProblemOf(resolve(field.ty)) : problemOf(resolve(field.ty));
        if (!why.empty())
          throw unsupported(shownName(d.en) + " 不能派生 " + request.kind + "：" + variant.name +
                                "." + field.name + " -> " + why,
                            request.line,
                            "把这个字段从枚举里拿掉，或者不派生 " + request.kind +
                                "、改用手写 impl 或普通函数");
      }
  }

  // 派生用的 trait 名由编译器提供。用户在同一文件里声明同名的 trait 会打架，
  // 打开门见山地说，而不是静默覆盖。
  for (const Request &request : requests) {
    for (const Decl &d : program.decls)
      if (d.name() == request.kind)
        throw unsupported("trait 名 " + request.kind + " 是派生保留名", d.line(),
                          "改一个名字；derive " + request.kind + " 用的 trait 由编译器提供");
  }

  std::set<std::string> addedTraits;
  for (const Request &request : requests) {
    const bool eq = request.kind == "Eq";
    const bool json = request.kind == "Json";
    // 三个派生各生成一个 trait 方法：`equal(self, other)`、`encode(self)`、`show(self)`。
    // Json 只做**编码**（`T -> Text`）；解码是内建 `json_decode::<T>(text)`，
    // 因为「从文本造一个 T」没有接收者，trait 方法在这里表达不了。
    const char *methodName = eq ? "equal" : json ? "encode" : "show";
    if (addedTraits.insert(request.kind).second) {
      Decl traitDecl;
      traitDecl.kind = Decl::Trait;
      traitDecl.tr.name = request.kind;
      traitDecl.tr.line = request.line;
      FnDecl method;
      method.line = request.line;
      method.name = methodName;
      Param selfParam;
      selfParam.name = "self";
      selfParam.ty = TypeRef{"Self", {}, {}, request.line};
      selfParam.line = request.line;
      method.params.push_back(std::move(selfParam));
      if (eq) {
        Param otherParam;
        otherParam.name = "other";
        otherParam.ty = TypeRef{"Self", {}, {}, request.line};
        otherParam.line = request.line;
        method.params.push_back(std::move(otherParam));
      }
      method.hasRet = true;
      method.ret = TypeRef{eq ? "Bool" : "Text", {}, {}, request.line};
      traitDecl.tr.methods.push_back(std::move(method));
      traits[request.kind] = program.decls.size();
      program.decls.push_back(std::move(traitDecl));
    }
    const Decl &source = program.decls[request.decl];
    Decl impl;
    impl.kind = Decl::Implementation;
    impl.implementation.line = request.line;
    impl.implementation.name = "$impl$derive$" + request.kind + "$" + source.en.name;
    impl.implementation.trait = TypeRef{request.kind, {}, {}, request.line};
    impl.implementation.target = TypeRef{source.en.name, {}, {}, request.line};
    FnDecl method;
    method.line = request.line;
    method.name = methodName;
    Param selfParam;
    selfParam.name = "self";
    selfParam.ty = TypeRef{source.en.name, {}, {}, request.line};
    selfParam.line = request.line;
    method.params.push_back(std::move(selfParam));
    if (eq) {
      Param otherParam;
      otherParam.name = "other";
      otherParam.ty = TypeRef{source.en.name, {}, {}, request.line};
      otherParam.line = request.line;
      method.params.push_back(std::move(otherParam));
    }
    method.hasRet = true;
    method.ret = TypeRef{eq ? "Bool" : "Text", {}, {}, request.line};
    method.derived = eq ? DerivedKind::Eq : json ? DerivedKind::Json : DerivedKind::Show;
    impl.implementation.methods.push_back(std::move(method));
    program.decls.push_back(std::move(impl));
  }
}

void Impl::prepareTraits() {
  preparingTraits = true;
  for (const auto &entry : traits) {
    const auto &trait = program.decls[entry.second].tr;
    std::set<std::string> names;
    for (const auto &method : trait.methods) {
      if (!names.insert(method.name).second) throw genericErr(DiagCode::DuplicateName, "trait 里有两个同名方法：" + method.name, method.line,
                                                             "一个 trait 里方法名不能重复；改一个名字，或者合并成一个");
      if (method.params.empty() || typeKey(method.params[0].ty) != typeKey(TypeRef{"Self"}))
        throw genericErr(DiagCode::ArgTypeMismatch, "trait 方法的第一个参数必须写 self: Self", method.line,
                         "trait 方法靠接收者静态分发；把第一个参数改成 self: Self");
      for (const auto &p : method.params) if (p.hasDefault)
        throw genericErr(DiagCode::ArgTypeMismatch, "trait 方法不支持默认参数", p.line,
                         "默认值写在实现里；trait 只约定签名");
      std::function<void(const TypeRef &)> validate = [&](const TypeRef &t) {
        typeKey(t);
        if (t.name == "Self") {
          if (!t.args.empty() || !t.ret.empty()) throw genericErr(DiagCode::ArgTypeMismatch, "Self 不能带类型实参", t.line,
                                                                  "Self 就是实现的那个类型，本身不是泛型的");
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
          if (t.args.size() != 1 || !t.ret.empty()) throw genericErr(DiagCode::ArgTypeMismatch, "trait 签名里的 " + t.name + " 参数个数不对", t.line,
                                                                    "List / Option 要一个类型参数：List<Int>、Option<Text>");
        } else if (t.name == "Result") {
          if (t.args.size() != 2 || !t.ret.empty()) throw genericErr(DiagCode::ArgTypeMismatch, "trait 签名里的 Result 参数个数不对", t.line,
                                                                     "Result 要两个类型参数：Result<值, 错误枚举>");
        } else if (t.name == "Fn") {
          if (t.ret.size() != 1) throw genericErr(DiagCode::ArgTypeMismatch, "trait 签名里的 Fn 缺返回类型", t.line,
                                                  "Fn 要写全：Fn<参数类型…> -> 返回类型");
        } else if (genericEnums.count(t.name)) {
          if (program.decls[genericEnums.at(t.name)].en.typeParams.size() != t.args.size())
            throw genericErr(DiagCode::ArgTypeMismatch, "trait 签名里 " + t.name + " 的类型实参个数不对", t.line,
                             "按枚举声明写全类型实参");
        } else throw genericErr(DiagCode::UnknownType, "trait 签名里有不认识的类型：" + t.name, t.line,
                                "签名里的类型必须是内建类型或本文件声明过的名字");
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
      throw genericErr(DiagCode::UnknownType, "impl 的 trait 必须是本文件声明的非泛型 trait：" + im.trait.name, im.line,
                       "检查 trait 名字；泛型 trait 不支持");
    if (!im.typeParams.empty()) {
      // 兜底 impl（`impl<T> Trait for T`）仍然拒绝：它让「这个类型实现了什么」
      // 取决于文件里所有 impl 的集合，报错没法局部读。
      for (const auto &parameter : im.typeParams)
        if (im.target.name == parameter.name && im.target.args.empty() &&
            im.target.ret.empty())
          throw genericErr(DiagCode::ArgTypeMismatch,
                           "impl 不支持兜底写法：目标类型不能就是类型参数 " + parameter.name,
                           im.line,
                           "给一个类型构造器写具体目标（例如 List<" + parameter.name +
                               ">）；兜底 impl 会让分发依赖全文件");
      // 泛型 impl 只在**用到时**实例化。这里只做形状检查：目标类型里必须真的
      // 用到了每个类型参数，否则它推不出来。
      std::set<std::string> used;
      std::function<void(const TypeRef &)> walk = [&](const TypeRef &ref) {
        for (const auto &parameter : im.typeParams)
          if (ref.name == parameter.name) used.insert(parameter.name);
        for (const auto &a : ref.args) walk(a);
        for (const auto &r : ref.ret) walk(r);
      };
      walk(im.target);
      for (const auto &parameter : im.typeParams)
        if (!used.count(parameter.name))
          throw genericErr(DiagCode::ArgTypeMismatch,
                           "泛型 impl 的类型参数没有出现在目标类型里：" + parameter.name,
                           im.line, "把它写进目标类型（例如 List<" + parameter.name +
                                        ">），否则实例化时推不出它是哪个类型");
      for (const auto &method : im.methods)
        if (!method.examples.empty())
          throw genericErr(DiagCode::GenericImplExample,
                           "泛型 impl 的方法不能写 example：" + method.name, method.line,
                           "把例子写到具体类型的 impl 上，或者用 fn 把它包起来再写 example");
      for (const auto &method : im.methods) {
        const FnDecl *signature = nullptr;
        for (const auto &candidate : program.decls[traits.at(im.trait.name)].tr.methods)
          if (candidate.name == method.name) signature = &candidate;
        if (!signature)
          throw genericErr(DiagCode::UnknownFunction, "trait 里没有这个方法：" + method.name, method.line,
                           "方法名要和 trait 声明逐字一致；多余的方法删掉");
        if (!method.typeParams.empty() || !method.hasRet ||
            method.params.size() != signature->params.size())
          throw genericErr(DiagCode::ArgTypeMismatch, "方法签名和 trait 对不上：" + method.name, method.line,
                           "参数个数和返回类型要和 trait 声明一模一样");
      }
      genericTraitImpls.push_back({im.trait.name, im.target, im.typeParams, i});
      continue;
    }
    const TypeRef target = typeRef(resolve(im.target), im.line);
    if (target.name == "Unit") throw genericErr(DiagCode::ArgTypeMismatch, "Unit 不能作为 trait 的实现目标", im.line,
                                                "换成一个有具体值的类型；Unit 没有接收者");
    const auto key = std::make_pair(im.trait.name, typeKey(target));
    if (traitMethods.count(key)) throw genericErr(DiagCode::DuplicateName, "同一个 trait 对同一个类型实现了两次：" + im.trait.name, im.line,
                                                  "合并成一份 impl；重叠的实现会让分发结果不确定");
    auto &methods = traitMethods[key];
    const auto &trait = program.decls[traits.at(im.trait.name)].tr;
    const TypeBindings binding{{"Self", target}};
    std::set<std::string> provided;
    for (auto &method : im.methods) {
      if (!provided.insert(method.name).second) throw genericErr(DiagCode::DuplicateName, "实现里有两个同名方法：" + method.name, method.line,
                                                                 "合成一个；同一个方法只写一遍");
      const FnDecl *signature = nullptr;
      for (const auto &candidate : trait.methods) if (candidate.name == method.name) signature = &candidate;
      if (!signature) throw genericErr(DiagCode::UnknownFunction, "trait 里没有这个方法：" + method.name, method.line,
                                       "方法名要和 trait 声明逐字一致；多余的方法删掉");
      if (!method.typeParams.empty() || !method.hasRet || method.params.size() != signature->params.size())
        throw genericErr(DiagCode::ArgTypeMismatch, "方法签名和 trait 对不上：" + method.name, method.line,
                         "参数个数和返回类型要和 trait 声明一模一样");
      if (resolve(method.ret) != resolve(substituteType(signature->ret, binding, program.file, method.line)))
        throw genericErr(DiagCode::ArgTypeMismatch, "方法的返回类型和 trait 对不上：" + method.name, method.line,
                         "把返回类型改成 trait 里声明的那个（Self 换成实现的具体类型）");
      for (size_t p = 0; p < method.params.size(); ++p)
        if (method.params[p].hasDefault || resolve(method.params[p].ty) != resolve(substituteType(signature->params[p].ty, binding, program.file, method.line)))
          throw genericErr(DiagCode::ArgTypeMismatch, "方法的参数类型和 trait 对不上：" + method.name, method.line,
                           "参数类型要和 trait 声明一致；trait 方法不能写默认值");
      const auto &identity = trait.canonicalIdentity.empty() ? im.trait.name : trait.canonicalIdentity;
      const std::string symbol = "$trait$" + specializationName(identity + "." + method.name, {typeIdentity(program, target)}, program.file, method.line);
      methods[method.name] = symbol;
      bool exists = false;
      for (const auto &f : program.decls) if (f.kind == Decl::Fn && f.fn.name == symbol) exists = true;
      if (!exists) {
        Decl f; f.fn = method; f.fn.sourceName = method.name; f.fn.name = symbol;
        f.fn.examples.clear();
        // 6.8：trait 方法降级出来的函数属于**写 impl 的那个包**——按包发射时
        // 只有它会把这个函数体发出来；别的包只留一个外部声明去调它。
        f.ownerFile = d.ownerFile;
        program.decls.push_back(std::move(f));
      }
      for (auto &example : method.examples) {
        example.call.callee().text = symbol;
        example.call.callee().sourceText = method.name;
      }
    }
    for (const auto &method : trait.methods) if (!methods.count(method.name))
      throw genericErr(DiagCode::UnknownFunction, "实现里缺了 trait 方法：" + method.name, im.line,
                       "trait 里的每个方法都要在 impl 里实现一遍");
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
  std::set<std::string> authorized;
  for (const auto &parameter : function.params)
    if (Ty::isCapabilityName(parameter.ty.name)) authorized.insert(parameter.ty.name);
  std::function<void(const TypeRef &, size_t)> requireAuthority;
  requireAuthority = [&](const TypeRef &parameter, size_t line) {
    if (parameter.name == "$alternatives") {
      for (const auto &alternative : parameter.args) requireAuthority(alternative, line);
      return;
    }
    if (Ty::isCapabilityName(parameter.name) && !authorized.count(parameter.name))
      throw err(DiagCode::ImpureCall,
          "调用需要 " + parameter.name + " 能力；当前函数或闭包签名没有该能力", line)
          .withHint("把 " + parameter.name + " 作为显式能力形参往下传；假能力构造器不是授权来源");
  };
  std::function<void(const TypeRef &, size_t)> requireCallableAuthority;
  requireCallableAuthority = [&](const TypeRef &callable, size_t line) {
    if (callable.name == "$alternatives") {
      for (const auto &alternative : callable.args) requireCallableAuthority(alternative, line);
    } else if (callable.name == "Fn") {
      for (const auto &parameter : callable.args) requireAuthority(parameter, line);
    }
  };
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
      throw genericErr(DiagCode::ArgTypeMismatch, "依赖类型的方法要先声明 trait 约束：" + p.name + ": " + trait, line,
                       "给类型参数加上约束：<" + p.name + ": " + trait + ">");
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
      const auto previous = authorized;
      authorized.clear();
      for (const auto &p : e.closureParams)
        if (Ty::isCapabilityName(p.ty.name)) authorized.insert(p.ty.name);
      const auto result = visit(e.childAt(0), inner);
      authorized = previous;
      // Even an opaque builtin return must not erase the callable's effects.
      if (result) signature.ret.push_back(*result);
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
                inner[arm.binders[j]] = substituteType(v.params[j].ty, bindings, program.file, e.line);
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
          if (p.name == e.text) return substituteType(p.ty, bindings, program.file, e.line);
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
    if (callee.kind == ExprKind::Ident && isServiceBuiltinName(callee.text) &&
        !scope.count(callee.text) && !fnSig.count(callee.text)) {
      validateServiceErrorShape(*this, callee.text, function.modulePrefix, e.line);
      if (serviceNeedsForeign(callee.text) && !fnHasCapability(function, "Foreign"))
        throw err(DiagCode::ImpureCall, callee.text + " 需要显式 Foreign 能力", e.line)
            .withHint("给泛型函数增加 ffi: Foreign 形参，不能把随机操作隐藏在纯函数里");
    }
    if (callee.kind == ExprKind::Field && callee.childAt(0).kind == ExprKind::Ident) {
      const auto &base = callee.childAt(0);
      const auto found = traits.find(base.text);
      if (found != traits.end() && !scope.count(base.text)) {
        const FnDecl *signature = nullptr;
        for (const auto &m : program.decls[found->second].tr.methods) if (m.name == callee.text) signature = &m;
        if (!signature) throw genericErr(DiagCode::UnknownFunction, "trait 里没有这个方法：" + callee.text, e.line,
                                         "检查方法名；可用方法就是 trait 声明里的那些");
        if (e.argCount() != signature->params.size())
          throw genericErr(DiagCode::WrongArgCount, "trait 方法 " + callee.text + " 的参数个数不对", e.line,
                           "按 trait 声明传参：接收者在前，其余参数按声明顺序");
        if (!children[1]) return std::nullopt;
        requireAuthority(*children[1], e.line);
        for (const auto &parameter : signature->params) requireAuthority(parameter.ty, e.line);
        requireBound(*children[1], found->first, e.line);
        return substituteType(signature->ret, TypeBindings{{"Self", *children[1]}}, program.file, e.line);
      }
      if (base.text == "Option" && !enumNames.count(base.text) && callee.text == "Some" &&
          e.argCount() == 1 && children[1]) return TypeRef{"Option", {*children[1]}};
      if (!scope.count(base.text) && (genericEnums.count(base.text) || enumNames.count(base.text)))
        return children[0];
    }
    if (callee.kind == ExprKind::Closure && children[0]) {
      requireCallableAuthority(*children[0], e.line);
      return children[0]->ret.size() == 1 ? MaybeType{children[0]->ret[0]} : MaybeType{};
    }
    if (callee.kind != ExprKind::Ident) return std::nullopt;
    const auto local = scope.find(callee.text);
    if (local != scope.end()) {
      requireCallableAuthority(local->second, e.line);
      return local->second.name == "Fn" && local->second.ret.size() == 1 ? MaybeType{local->second.ret[0]} : MaybeType{};
    }
    const FnDecl *signature = nullptr;
    for (const auto &d : program.decls) {
      if (d.kind == Decl::Fn && d.fn.name == callee.text) { signature = &d.fn; break; }
      if (d.kind == Decl::External && d.ext.fn.name == callee.text) { signature = &d.ext.fn; break; }
    }
    if (signature) {
      TypeBindings bindings;
      for (size_t i = 0; i < callee.typeArgs.size() && i < signature->typeParams.size(); ++i)
        bindings[signature->typeParams[i].name] = callee.typeArgs[i];
      for (size_t i = 0; i < e.argCount() && i < signature->params.size(); ++i)
        if (children[i + 1]) bindSymbolic(signature->params[i].ty, *children[i + 1], bindings, signature->typeParams);
      for (const auto &parameter : signature->params)
        requireAuthority(substituteType(parameter.ty, bindings, program.file, e.line), e.line);
      for (const auto &p : signature->typeParams) if (bindings.count(p.name))
        for (const auto &c : p.constraints) requireBound(bindings.at(p.name), c.name, e.line);
      if (!signature->hasRet) return TypeRef{"Unit"};
      const auto result = substituteType(signature->ret, bindings, program.file, e.line);
      validateType(result, e.line);
      return result;
    }
    if (isIoBuiltinName(callee.text)) {
      requireAuthority(TypeRef{capabilityOfIoBuiltin(callee.text)}, e.line);
      if (callee.text == "http_serve_with_fs" || callee.text == "http_serve_tls_with_fs")
        requireAuthority(TypeRef{"Fs"}, e.line);
    }
    const std::map<std::string, std::string> fakeCapabilities = {
        {"fake_foreign", "Foreign"}, {"fake_fs", "Fs"}, {"fake_console", "Console"},
        {"fake_net", "Net"}, {"fake_env", "Env"}, {"fake_clock", "Clock"}, {"fake_process", "Process"}};
    const auto fake = fakeCapabilities.find(callee.text);
    if (fake != fakeCapabilities.end()) return TypeRef{fake->second};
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
    // 7.6：`env_get(env, name) -> Option<Text>`（第一个参数是 `Env` 能力，
    // 1.9 的一参数写法已经不合法）；`path_match(pattern, path) -> Bool`。
    if (callee.text == "env_get" && e.argCount() == 2) return TypeRef{"Option", {TypeRef{"Text"}}};
    if (callee.text == "path_match" && e.argCount() == 2) return TypeRef{"Bool"};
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
