#include "thesis/types_internal.h"
#include "thesis/collections.h"

namespace thesis::types_detail {

Ty inferCall(Impl &impl, Expr &e, const Scope &scope, const Ty *expected) {
  Ty result(Ty::Unit);
  Expr &callee = e.callee();
  if (callee.kind == ExprKind::Field && callee.childAt(0).kind == ExprKind::Ident &&
      impl.traits.count(callee.childAt(0).text)) {
    const std::string trait = callee.childAt(0).text;
    if (!callee.typeArgs.empty() || !callee.childAt(0).typeArgs.empty())
      throw impl.err(DiagCode::ArgTypeMismatch, "trait methods do not take type arguments", e.line);
    if (e.argCount() == 0) throw impl.err(DiagCode::WrongArgCount, "trait method requires a receiver", e.line);
    const auto receiver = impl.typeRef(implInfer(impl, e.argAt(0), scope));
    const auto found = impl.traitMethods.find({trait, typeKey(receiver)});
    if (found == impl.traitMethods.end())
      throw impl.err(DiagCode::ArgTypeMismatch, "unsatisfied trait constraint: " + trait + " for " + formatType(receiver), e.line);
    const auto method = found->second.find(callee.text);
    if (method == found->second.end()) throw impl.err(DiagCode::UnknownFunction, "unknown trait method: " + callee.text, e.line);
    const auto symbol = method->second;
    const auto &target = callee.childAt(0);
    const auto spelling = (target.sourceText.empty() ? trait : target.sourceText) + "." + callee.text;
    callee = mkIdent(symbol, callee.line);
    callee.sourceText = spelling;
  }
  if (callee.kind == ExprKind::Field && callee.childAt(0).kind == ExprKind::Ident &&
      impl.genericEnums.count(callee.childAt(0).text)) {
    auto &target = callee.childAt(0);
    std::vector<TypeRef> args = target.typeArgs.empty() ? callee.typeArgs : target.typeArgs;
    if (args.empty() && expected && !expected->enumName.empty()) {
      const auto &en = impl.program.decls.at(impl.enumNames.at(expected->enumName)).en;
      if (en.genericOrigin == target.text) args = en.typeArgs;
    }
    const auto index = impl.instantiate(target.text, args, true);
    if (target.sourceText.empty()) target.sourceText = target.text;
    target.text = impl.program.decls[index].en.name;
    // Keep explicit arguments for source/example rendering.
  }
  const size_t argc = e.argCount();
  const bool optionPath = callee.kind == ExprKind::Field &&
      callee.childAt(0).text == "Option" && !impl.enumNames.count("Option");
  const bool builtinName = callee.kind == ExprKind::Ident &&
      !scope.count(callee.text) && !impl.fnSig.count(callee.text);
  const bool some = (builtinName && callee.text == "Some") || (optionPath && callee.text == "Some");
  const bool none = (builtinName && (callee.text == "None" || callee.text == "none")) || (optionPath && callee.text == "None");
  if (some || none) {
    if (argc != (some ? 1u : 0u)) throw impl.err(DiagCode::WrongArgCount, "Option 构造器参数个数不正确", e.line);
    e.resultTag = some ? 2 : -2;
    result = some ? Ty::option(implInfer(impl, e.argAt(0), scope, expected && expected->kind == Ty::Option ? expected->element.get() : nullptr)) : Ty::none();
    return result;
  }
  // `R.Ok(0)`:被调用者本身是一个变体路径,而不是函数名。
  // 它必须排在「只能直接调用函数名」前面,否则构造函数永远进不来。
  if (callee.kind == ExprKind::Field) {
    const std::string enumName = callee.childAt(0).kind == ExprKind::Ident
                                     ? callee.childAt(0).text
                                     : std::string();
    // 不是枚举的路径:让它继续往下走,由「只能直接调用函数名」报出来。
    // 这里只管枚举里真实存在的变体。
    if (!impl.enumNames.count(enumName)) throw impl.err(DiagCode::UnknownTypeName, "没有定义的类型名 " + enumName, e.line);
    const auto it = impl.variantInfo.find({enumName, callee.text});
    if (it == impl.variantInfo.end()) {
      throw impl.err(DiagCode::UnknownVariant, enumName + " 没有变体 " + callee.text, e.line);
    }
    if (!it->second.hasFields) {
      throw impl.err(DiagCode::VariantTakesNoArgs,
                     enumName + "." + callee.text + " 没有字段，不能加括号", e.line)
          .withHint("不带字段的变体直接写 " + enumName + "." + callee.text);
    }
    if (argc != it->second.fields.size()) {
      throw impl.err(DiagCode::WrongArgCount,
                     enumName + "." + callee.text + " 需要 " +
                         std::to_string(it->second.fields.size()) + " 个字段，给了 " +
                         std::to_string(argc) + " 个",
                     e.line);
    }
    for (size_t i = 0; i < argc; ++i) {
      const Ty at = implInfer(impl, e.argAt(i), scope, &it->second.fields[i]);
      if (!resultCompatible(at, it->second.fields[i])) {
        throw impl.err(DiagCode::ArgTypeMismatch,
                       enumName + "." + callee.text + " 的第 " + std::to_string(i + 1) +
                           " 个字段应该是 " + it->second.fields[i].displayName() +
                           "，给的是 " + at.displayName(),
                       e.line);
      }
    }
    result = Ty::payload(enumName, callee.text, it->second.fields);
    return result;
  }
  if (callee.kind == ExprKind::Ident) {
    auto it = scope.find(callee.text);
    // 作用域里有这个名字、而且它是闭包 —— 那就是「调用一个值」。
    // 它必须排在「函数名」那条路之前,否则 `let f = |…|` 之后 f(3) 会
    // 去全局函数表里找一个不存在的 f。
    if (it != scope.end() && it->second.kind == Ty::Closure) {
      const Ty sig = it->second;
      if (argc != sig.params.size()) {
        throw impl.err(DiagCode::WrongArgCount,
                       callee.text + " 需要 " + std::to_string(sig.params.size()) +
                           " 个参数，给了 " + std::to_string(argc) + " 个",
                       e.line);
      }
      for (size_t i = 0; i < argc; ++i) {
        const Ty &pt = sig.params[i];
        const Ty at = implInfer(impl, e.argAt(i), scope, &pt);
        if (!resultCompatible(at, pt)) {
          throw impl.err(DiagCode::ArgTypeMismatch,
                         callee.text + " 的第 " + std::to_string(i + 1) + " 个参数应该是 " +
                             pt.displayName() + "，给的是 " + at.displayName(),
                         e.line);
        }
      }
      result = sig.ret ? *sig.ret : Ty(Ty::Unit);
      // 发射器要拿被调用者节点上的类型当签名(params / ret),
      // 所以这里得**回到节点上**推断一次,而不是只摆弄局部变量 sig。
      implInfer(impl, e.callee(), scope);
      return result;
    }
  }
  if (callee.kind == ExprKind::Closure) {
    // 立刻调用一个刚写出来的闭包:`(|x: Int| → x + 1)(2)`。
    // 注意用非 const 的 e.callee() —— 推断要把类型写回闭包节点本身。
    const Ty sig = implInfer(impl, e.callee(), scope);
    if (argc != sig.params.size()) {
      throw impl.err(DiagCode::WrongArgCount,
                     "这个闭包需要 " + std::to_string(sig.params.size()) + " 个参数，给了 " +
                         std::to_string(argc) + " 个",
                     e.line);
    }
    for (size_t i = 0; i < argc; ++i) {
      const Ty at = implInfer(impl, e.argAt(i), scope, &sig.params[i]);
      if (!resultCompatible(at, sig.params[i])) {
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "这个闭包的第 " + std::to_string(i + 1) + " 个参数应该是 " +
                           sig.params[i].displayName() + "，给的是 " + at.displayName(),
                       e.line);
      }
    }
    result = sig.ret ? *sig.ret : Ty(Ty::Unit);
    return result;
  }
  if (callee.kind != ExprKind::Ident) {
    throw impl.err(DiagCode::CallMustBeNamed,
                   "只能直接调用函数名，或者作用域里的一个闭包值", e.line);
  }
  const std::string name = callee.text;

  if (name == "float_from_int" || name == "int_from_float" ||
      name == "text_from_float" || name == "text_to_float") {
    if (argc != 1 || !callee.typeArgs.empty())
      throw impl.err(DiagCode::WrongArgCount, name + " 需要一个参数且不接受类型参数", e.line);
    const Ty input(name == "float_from_int" ? Ty::Int : name == "text_to_float" ? Ty::Text : Ty::Float);
    const Ty actual = implInfer(impl, e.argAt(0), scope, &input);
    if (actual.kind != input.kind)
      throw impl.err(DiagCode::ArgTypeMismatch, name + " 参数需要 " + input.displayName() +
          "，给的是 " + actual.displayName(), e.line);
    if (name == "float_from_int") return Ty(Ty::Float);
    if (name == "int_from_float") return Ty::option(Ty(Ty::Int));
    if (name == "text_from_float") return Ty(Ty::Text);
    return Ty::option(Ty(Ty::Float));
  }
  if (name == "path_join" || name == "path_name" || name == "env_get") {
    const size_t expected = name == "path_join" ? 2 : 1 + (name == "env_get");
    if (argc != expected)
      throw impl.err(DiagCode::WrongArgCount, name + " 参数数量错误", e.line);
    for (size_t i = 0; i < argc; ++i) {
      Ty arg = implInfer(impl, e.argAt(i), scope);
      if (arg.kind != Ty::Text && arg.kind != Ty::Path)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 参数需要 Text 或 Path", e.line);
    }
    result = name == "path_join" ? Ty(Ty::Path) : Ty(Ty::Text);
    return result;
  }
  // Text 操作。长的先判:这几个名字互不为前缀,但把 `text_slice` 写在
  // `text_len` 前面可以避免以后加 `text_` 前缀时自己踩到自己的分支。
  if (name == "text_len" || name == "text_slice" || name == "text_contains" ||
      name == "text_from_int" || name == "text_to_int") {
    const size_t expected = name == "text_slice" ? 3
        : (name == "text_contains" || name == "text_to_int") ? 2 : 1;
    if (argc != expected)
      throw impl.err(DiagCode::WrongArgCount, name + " 参数数量错误", e.line);
    const auto textAt = [&](size_t i, const char *what) {
      const Ty arg = implInfer(impl, e.argAt(i), scope);
      if (arg.kind != Ty::Text && arg.kind != Ty::Path)
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的" + what + "需要 Text，给的是 " + arg.displayName(),
                       e.line);
    };
    const auto intAt = [&](size_t i, const char *what) {
      if (implInfer(impl, e.argAt(i), scope, &Ty(Ty::Int)).kind != Ty::Int)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的" + what + "需要 Int", e.line);
    };
    if (name == "text_len") { textAt(0, "参数"); result = Ty(Ty::Int); }
    else if (name == "text_slice") { textAt(0, "参数"); intAt(1, "起点"); intAt(2, "终点"); result = Ty(Ty::Text); }
    else if (name == "text_contains") { textAt(0, "参数"); textAt(1, "查找值"); result = Ty(Ty::Bool); }
    else if (name == "text_from_int") { intAt(0, "参数"); result = Ty(Ty::Text); }
    else { textAt(0, "参数"); intAt(1, "fallback"); result = Ty(Ty::Int); }
    return result;
  }
  if (name == "iter" || name == "_iterator_next" || name == "_iterator_collect") {
    if (argc != 1 || !callee.typeArgs.empty())
      throw impl.err(DiagCode::WrongArgCount, name + " requires one typed argument", e.line);
    const Ty input = implInfer(impl, e.argAt(0), scope);
    if (name != "iter") {
      if (input.kind != Ty::Collection || input.enumName != "Iterator" || input.fields.size() != 1)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " requires Iterator<T>", e.line);
      result = name == "_iterator_next" ? Ty::option(input.fields[0]) : Ty::list(input.fields[0]);
    } else {
      Ty element;
      if (input.kind == Ty::List && !input.elementUnknown && input.element) element = *input.element;
      else if (input.kind == Ty::Collection && input.enumName != "Iterator" && input.enumName != "Map" && input.enumName != "Graph" && input.fields.size() == 1) element = input.fields[0];
      else throw impl.err(DiagCode::ArgTypeMismatch, "iter requires a typed List/Set/Stack/Queue/Deque/LinkedList/Tree; Map/Graph iteration is unsupported", e.line);
      if (input.kind == Ty::Collection && input.enumName == "Set") {
        requireCollectionKey(impl, element, e.line, "Set.element");
      } else if (input.kind == Ty::Collection && element.kind != Ty::Int &&
                 element.kind != Ty::Bool && element.kind != Ty::Text) {
        throw impl.err(DiagCode::ArgTypeMismatch, "iter collection ABI supports only Int/Bool/Text", e.line);
      }
      TypeRef iterator; iterator.name = "Iterator"; iterator.args.push_back(impl.typeRef(element));
      result = impl.resolve(iterator);
    }
    return result;
  }
  if (name == "len" || name == "list_get" || name == "list_append") {
    const size_t expected = name == "len" ? 1 : name == "list_get" ? 3 : 2;
    if (argc != expected)
      throw impl.err(DiagCode::WrongArgCount, name + " 参数数量错误", e.line);
    Ty list = implInfer(impl, e.argAt(0), scope);
    if (name == "len" && list.kind == Ty::Collection) {
      if (list.enumName == "Iterator")
        throw impl.err(DiagCode::ArgTypeMismatch, "use len(collect(iterator)) for remaining length", e.line);
      result = Ty(Ty::Int);
      return result;
    }
    if (list.kind != Ty::List)
      throw impl.err(DiagCode::ArgTypeMismatch, name + " 需要 List", e.line);
    if (name == "len") { result = Ty(Ty::Int); return result; }
    if (name == "list_get" && implInfer(impl, e.argAt(1), scope).kind != Ty::Int)
      throw impl.err(DiagCode::ArgTypeMismatch, "列表下标需要 Int", e.line);
    const Ty *element = !list.elementUnknown && list.element ? list.element.get() : nullptr;
    Ty value = implInfer(impl, e.argAt(expected - 1), scope, element);
    if (value.isUnit())
      throw impl.err(DiagCode::ArgTypeMismatch, "列表操作需要有值的元素", e.line);
    if (!list.elementUnknown && list.element && !resultCompatible(value, *list.element))
      throw impl.err(DiagCode::ArgTypeMismatch, "列表元素类型不匹配", e.line);
    // Resolve [] from its fallback/appended value for safe element loads.
    if (list.elementUnknown) e.argAt(0).ty = Ty::list(value);
    if (element) value = *element;
    result = name == "list_get" ? value : Ty::list(value);
    return result;
  }
  if (const auto *builtin = collectionBuiltin(name)) {
    if (argc != static_cast<size_t>(builtin->argc))
      throw impl.err(DiagCode::WrongArgCount, name + " 参数数量错误", e.line);
    const bool structural = builtin->kind == 0 || builtin->kind == 1;
    if (builtin->action == 'n' || builtin->action == 'e') {
      std::vector<Ty> args;
      for (size_t i = 0; i < argc; ++i) {
        const Ty *context = expected && expected->kind == Ty::Collection &&
            expected->enumName == builtin->type && i < expected->fields.size() ?
            &expected->fields[i] : nullptr;
        Ty arg = implInfer(impl, e.argAt(i), scope, context);
        if (arg.isUnit() || (!structural && arg.kind != Ty::Int &&
            arg.kind != Ty::Bool && arg.kind != Ty::Text))
          throw impl.err(DiagCode::ArgTypeMismatch, structural ?
              "集合的样本需要一个值" : "这个集合目前仅支持 Int、Bool、Text", e.line);
        if (context && !resultCompatible(arg, *context))
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 样本类型与注解不相容", e.line);
        args.push_back(structural ? containerType(arg) : arg);
      }
      result = Ty::collection(builtin->type, args);
      if (structural) {
        requireFiniteValue(impl, result, e.line);
        requireCollectionKey(impl, args[0], e.line, builtin->type + ".key", true);
      }
      return result;
    }
    const Ty collection = implInfer(impl, e.argAt(0), scope);
    if (collection.kind != Ty::Collection || collection.enumName != builtin->type)
      throw impl.err(DiagCode::ArgTypeMismatch, name + " 需要 " + builtin->type, e.line);
    auto require = [&](size_t i, const Ty &context) {
      const Ty actual = implInfer(impl, e.argAt(i), scope, &context);
      if (!resultCompatible(actual, context))
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 参数类型不匹配", e.line);
      contextualize(impl, e.argAt(i), context);
    };
    const Ty &key = collection.fields[0];
    const Ty &value = collection.fields.back();
    if (structural)
      requireCollectionKey(impl, key, e.line, builtin->type + ".key", true);
    if (builtin->action == 'r') {
      if (builtin->argc == 3) require(1, builtin->kind == 0 ? key : Ty(Ty::Int));
      require(argc - 1, value);
      result = value;
    } else {
      require(1, key);
      if (argc == 3) require(2, builtin->kind == 0 ? value : key);
      result = builtin->action == 'w' ? Ty(Ty::Unit) : Ty(builtin->op == 2 ? Ty::Int : Ty::Bool);
    }
    return result;
  }
  if (name == "println") {
    for (size_t i = 0; i < argc; ++i)
      impl.requireIteratorOutput(implInfer(impl, e.argAt(i), scope), e.line);
    result = Ty(Ty::Unit);
    return result;
  }
  // Ok / Err:Result 的构造。`Ok(3)` 的类型是「成功支是 Int,失败支还不知道」的
  // 半成品 —— 用 Result<Int, Int> 表示,靠 `resultTag` 区分是哪一支,
  // 真正的 B 由上下文(签名)去比。
  if (name == "Ok" || name == "Err") {
    if (argc != 1) {
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 1 个参数，给了 " + std::to_string(argc) + " 个", e.line);
    }
    const bool known = expected && expected->kind == Ty::Result && !expected->resultPartial;
    const Ty *branch = known ? (name == "Ok" ? expected->ok : expected->err) : nullptr;
    const Ty inner = implInfer(impl, e.argAt(0), scope, branch);
    e.resultTag = name == "Ok" ? 1 : -1;
    // 上下文已经说了这是哪个 Result、而且这一支放得进去:直接就是它。
    // 这样 `when c → Ok(1) otherwise → Err(E.A)` 的两支从一开始就是同一个类型。
    // 放不进去时留成半成品,让下游按各自的规矩报错(返回类型不符、实参不符……)。
    if (known && resultCompatible(inner, *branch)) {
      contextualize(impl, e.argAt(0), *branch);
      result = *expected;
    } else {
      result = Ty::partialResult(inner);
    }
    return result;
  }
  if (impl.genericFns.count(name)) {
    const auto &f = impl.program.decls[impl.genericFns.at(name)].fn;
    TypeBindings bindings;
    if (!callee.typeArgs.empty()) {
  if (f.typeParams.size() != callee.typeArgs.size()) throw ThesisError("generic type argument count mismatch").withCode(DiagCode::TypeArgMismatch);
  for (size_t i = 0; i < f.typeParams.size(); ++i) {
    impl.resolve(callee.typeArgs[i]);
    bindings[f.typeParams[i].name] = callee.typeArgs[i];
  }
    }
    if (argc > f.params.size()) throw impl.err(DiagCode::WrongArgCount, "generic function argument count mismatch", e.line);
    if (callee.typeArgs.empty()) for (size_t i = 0; i < argc; ++i) {
  const Ty actual = implInfer(impl, e.argAt(i), scope);
  const auto &pattern = f.params[i].ty;
  if (pattern.name == "Result" && actual.isPlaceholderResult() && e.argAt(i).resultTag != 0) {
    const bool ok = e.argAt(i).resultTag > 0;
    impl.bind(pattern.args.at(ok ? 0 : 1), ok ? *actual.ok : *actual.err, bindings, f.typeParams);
  } else impl.bind(pattern, actual, bindings, f.typeParams);
    }
    std::vector<TypeRef> args;
    for (const auto &p : f.typeParams) {
  if (!bindings.count(p.name)) throw impl.err(DiagCode::UnknownType, "unbound type parameter: " + p.name, e.line);
  args.push_back(bindings.at(p.name));
    }
    const auto index = impl.instantiate(name, args, false);
    callee.text = impl.program.decls[index].fn.name;
    if (callee.sourceText.empty()) callee.sourceText = name;
  } else if (!callee.typeArgs.empty()) {
    bool specialized = false;
    for (const auto &d : impl.program.decls)
  if (d.kind == Decl::Fn && d.fn.name == name && !d.fn.genericOrigin.empty()) specialized = true;
    if (!specialized) throw impl.err(DiagCode::ArgTypeMismatch, "non-generic function has type arguments", e.line);
  }
  auto fn = impl.fnSig.find(callee.text);
  if (fn == impl.fnSig.end()) {
    throw impl.err(DiagCode::UnknownFunction, "没有定义的函数 " + name, e.line);
  }
  const std::vector<Ty> &params = fn->second.params;
  if (argc > params.size()) {
    throw impl.err(DiagCode::WrongArgCount,
                   name + " 需要 " + std::to_string(params.size()) + " 个参数，给了 " +
                       std::to_string(argc) + " 个",
                   e.line);
  }
  const FnDecl *declaration = nullptr;
  for (const Decl &d : impl.program.decls)
    if (d.kind == Decl::Fn && d.fn.name == callee.text) { declaration = &d.fn; break; }
  if (declaration) for (size_t i = argc; i < params.size(); ++i)
    if (!declaration->params[i].hasDefault)
      throw impl.err(DiagCode::WrongArgCount, name + " 缺少必填参数 " + declaration->params[i].name, e.line);
  for (size_t i = 0; i < argc; ++i) {
    const Ty &pt = params[i];
    const Ty at = implInfer(impl, e.argAt(i), scope, &pt);
    // Result 的实参按「标签 + 值」比:Ok(3) 能喂给 Result<Int, E>。
    if (!resultCompatible(at, pt)) {
      throw impl.err(DiagCode::ArgTypeMismatch,
                     name + " 的第 " + std::to_string(i + 1) + " 个参数应该是 " +
                         pt.displayName() + "，给的是 " + at.displayName(),
                     e.line);
    }
  }
  result = fn->second.ret;
  return result;
}

}  // namespace thesis::types_detail
