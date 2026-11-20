#include "thesis/types_internal.h"
#include "thesis/collections.h"

#include <functional>

namespace thesis::types_detail {
namespace {
void position(Impl &impl, const Expr &e, bool valueRoot, bool statement = false) {
  if (e.kind == ExprKind::Assign) {
    if (!statement)
      throw impl.err(DiagCode::StatementNotValue, "赋值只能单独写成语句，不能放进表达式", e.line)
          .withHint("将赋值写在分支之前或循环体内，例如 x = map_put(x, k, v)");
    position(impl, e.childAt(0), true);
    return;
  }
  if (e.kind == ExprKind::Call && e.callee().kind == ExprKind::Ident && isCollectionUpdate(e.callee().text)) {
    if (!valueRoot)
      throw impl.err(DiagCode::CollectionUpdatePosition, "集合更新只能作为赋值右侧、绑定初值或分支值", e.line)
          .withHint("单独写成 x = " + e.callee().text + "(x, …)，再读取更新后的集合");
    impl.collectionUpdateRoots.insert(&e);
  }
  if (e.kind == ExprKind::When) {
    for (size_t i = 0; i < e.whenArms.size(); ++i) {
      position(impl, e.childAt(i * 2), false);
      position(impl, e.childAt(i * 2 + 1), valueRoot);
    }
    return;
  }
  if (e.kind == ExprKind::Match) {
    position(impl, e.childAt(0), false);
    for (size_t i = 0; i < e.matchArms.size(); ++i) position(impl, e.childAt(i + 1), valueRoot);
    return;
  }
  if (e.kind == ExprKind::Closure) { position(impl, e.childAt(0), true); return; }
  if (e.kind == ExprKind::Block) {
    for (const auto &child : e.children) {
      if (child.kind == ExprKind::Bind) position(impl, child.childAt(0), true);
      else position(impl, child, false, true);
    }
    return;
  }
  for (const auto &child : e.children) position(impl, child, false);
}
Ty join(Impl &impl, const Ty &a, const Ty &b, const Expr &at) {
  const auto merged = mergeBranches(a, b);
  if (!merged)
    throw impl.err(DiagCode::ArgTypeMismatch, "集合参数类型不匹配：" + a.displayName() + " 和 " + b.displayName(), at.line);
  return containerType(*merged);
}
}

void validateCollectionUpdateExpression(Impl &impl, const Expr &e, bool valueRoot) { position(impl, e, valueRoot); }
void validateCollectionUpdates(Impl &impl, const FnDecl &function) {
  for (const auto &parameter : function.params) if (parameter.hasDefault) position(impl, parameter.defaultExpr, false);
  for (const auto &example : function.examples) {
    position(impl, example.call, false); position(impl, example.expected, false);
  }
  for (const auto &statement : function.prelude)
    position(impl, statement.expr, statement.isBinding(), !statement.isBinding());
  for (const auto &clause : function.clauses) {
    position(impl, clause.cond, false); position(impl, clause.body, true);
  }
}

bool pendingCollectionType(const Ty &type) {
  if (type.pendingArgs || ((type.kind == Ty::List || type.kind == Ty::Option) && type.elementUnknown) ||
      (type.kind == Ty::Result && type.resultPartial)) return true;
  if ((type.kind == Ty::List || type.kind == Ty::Option) && type.element)
    return pendingCollectionType(*type.element);
  if (type.kind == Ty::Result && type.ok && type.err)
    return pendingCollectionType(*type.ok) || pendingCollectionType(*type.err);
  for (const auto &field : type.fields) if (pendingCollectionType(field)) return true;
  if (type.kind == Ty::Closure) {
    for (const auto &parameter : type.params) if (pendingCollectionType(parameter)) return true;
    if (type.ret && pendingCollectionType(*type.ret)) return true;
  }
  return false;
}

void validateCollectionType(Impl &impl, const Ty &type, size_t line, bool allowUnknown) {
  // 规则二（逃逸）：能力不能**装在容器里**。
  //
  // 要递归找：入口拿到的是**外层**类型（`List<Console>`），
  // 只查顶层 `isCapability()` 会放过元素位置上的能力。
  // 枚举字段和 Result 两支也走这一份表。Fn 的显式能力形参只是调用契约，
  // 不持有能力值；能力返回值及捕获仍然是逃逸。
  //
  // 但**顶层是能力本身**不算逃逸：`fake_console()` 的返回类型就是 `Console`，
  // 这是合法的表达式类型（它会作为实参传给要它的函数）。只有能力出现在
  // 某个容器**内部**才是把授权装进了会活得更久的值里。
  if (!type.isCapability()) {
    std::function<const Ty *(const Ty &)> findCapability = [&](const Ty &t) -> const Ty * {
      if (t.isCapability()) return &t;
      if (t.element) if (const Ty *hit = findCapability(*t.element)) return hit;
      if (t.ok) if (const Ty *hit = findCapability(*t.ok)) return hit;
      if (t.err) if (const Ty *hit = findCapability(*t.err)) return hit;
      for (const Ty &field : t.fields) if (const Ty *hit = findCapability(field)) return hit;
      for (const Ty &parameter : t.params)
        if (!parameter.isCapability())
          if (const Ty *hit = findCapability(parameter)) return hit;
      if (t.ret) if (const Ty *hit = findCapability(*t.ret)) return hit;
      return nullptr;
    };
    if (const Ty *escaped = findCapability(type))
      throw impl.err(DiagCode::CapabilityEscapes,
                     "能力 " + escaped->displayName() + " 不能放进容器", line)
          .withHint("能力只能作为形参往下传：不要把 " + escaped->displayName() +
                    " 放进 List / Map / Set 或枚举字段");
  }
  if (type.kind == Ty::List) {
    if (type.elementUnknown || !type.element) {
      if (!allowUnknown) throw impl.err(DiagCode::UnknownType, "无法推断空列表的元素类型", line);
      return;
    }
    // List elements remain unrestricted; only full type inference is required.
  } else if (type.kind == Ty::Collection && (type.enumName == "Map" || type.enumName == "Set")) {
    if (type.pendingArgs) {
      if (!type.fields.empty()) requireCollectionKey(impl, type.fields[0], line, type.enumName + ".key", true);
      if (!allowUnknown) throw impl.err(DiagCode::UnknownType, "无法推断 " + type.enumName + " 的类型参数", line);
      return;
    }
    requireFiniteValue(impl, type, line);
    requireCollectionKey(impl, type.fields.at(0), line, type.enumName + ".key", allowUnknown);
    // Map values may contain closures; structural comparison checks them when used.
  }
}

Ty inferCollectionCall(Impl &impl, Expr &e, const Scope &scope, const Ty *expected) {
  const auto *builtin = collectionBuiltin(e.callee().text);
  if (!builtin) throw impl.err(DiagCode::UnknownFunction, "没有这个集合内建", e.line);
  if (builtin->action == 'w' && !impl.collectionUpdateRoots.count(&e))
    throw impl.err(DiagCode::CollectionUpdatePosition, "集合更新只能作为赋值右侧、绑定初值或分支值", e.line)
        .withHint("写成 x = " + builtin->name + "(x, …)");
  const size_t arity = builtin->kind == 0 ? 2 : 1;
  const Ty *context = expected && expected->kind == Ty::Collection && expected->enumName == builtin->type ? expected : nullptr;
  if (builtin->action == 'n') {
    if (e.argCount() != 0 && e.argCount() != arity)
      throw impl.err(DiagCode::WrongArgCount, builtin->name + " 接受零个参数或完整的兼容样本", e.line)
          .withHint("例如 let x: " + builtin->type + "<…> = " + builtin->name + "()");
    if (e.argCount() == 0) return context ? *context : Ty::collection(builtin->type, {});
    std::vector<Ty> fields;
    for (size_t i = 0; i < arity; ++i) {
      const Ty *hint = context && i < context->fields.size() ? &context->fields[i] : nullptr;
      const Ty actual = implInfer(impl, e.argAt(i), scope, hint);
      if (actual.isUnit() || (hint && !resultCompatible(actual, *hint)))
        throw impl.err(DiagCode::ArgTypeMismatch, "集合样本类型与上下文不匹配", e.line);
      fields.push_back(containerType(actual));
    }
    const Ty result = Ty::collection(builtin->type, fields);
    validateCollectionType(impl, result, e.line, true);
    return result;
  }
  if (e.argCount() != static_cast<size_t>(builtin->argc)) {
    ThesisError error = impl.err(DiagCode::WrongArgCount, builtin->name + " 参数数量错误", e.line);
    if (builtin->name == "map_get" && e.argCount() == 3)
      error.withHint("新写法：map_get(m, k) 返回 Option<V>，键不存在是 None，用 match 处理");
    throw error;
  }
  Ty collection = implInfer(impl, e.argAt(0), scope, context);
  if (collection.kind != Ty::Collection || collection.enumName != builtin->type)
    throw impl.err(DiagCode::ArgTypeMismatch, builtin->name + " 需要 " + builtin->type, e.line);
  std::vector<Ty> fields = collection.fields;
  const Ty *keyHint = !fields.empty() ? &fields[0] : nullptr;
  Ty key = implInfer(impl, e.argAt(1), scope, keyHint);
  if (keyHint) key = join(impl, *keyHint, key, e);
  if (fields.empty()) fields.push_back(containerType(key)); else fields[0] = containerType(key);
  if (builtin->action == 'r') {
    // 去掉哨兵参数之后,值类型只能来自 Map 本身或上下文的 Option<V>。
    if (fields.size() < 2) {
      if (expected && expected->kind == Ty::Option && expected->element && !expected->elementUnknown)
        fields.push_back(containerType(*expected->element));
      else
        throw impl.err(DiagCode::UnknownType, "无法推断 Map 的值类型", e.line)
            .withHint("给 Map 一个完整的类型注解，例如 let m: Map<Int, Text> = map_new()");
    }
  } else if (builtin->kind == 0 && builtin->action == 'w' && builtin->op == 0) {
    const Ty *valueHint = fields.size() == 2 ? &fields[1] : nullptr;
    Ty value = implInfer(impl, e.argAt(2), scope, valueHint);
    if (valueHint) value = join(impl, *valueHint, value, e);
    if (fields.size() == 1) fields.push_back(containerType(value)); else fields[1] = containerType(value);
  }
  collection = Ty::collection(builtin->type, fields);
  collection.pendingArgs = fields.size() < arity;
  if (context) {
    const auto merged = mergeBranches(collection, *context);
    if (!merged) throw impl.err(DiagCode::ArgTypeMismatch, "集合更新与目标类型不相容", e.line);
    collection = *merged;
  }
  contextualize(impl, e.argAt(0), collection);
  contextualize(impl, e.argAt(1), collection.fields[0]);
  if (e.argCount() == 3) contextualize(impl, e.argAt(2), collection.fields[1]);
  validateCollectionType(impl, collection, e.line, true);
  if (builtin->action == 'r') return Ty::option(collection.fields[1]);
  if (builtin->action == 'q') return Ty(Ty::Bool);
  return collection;
}

Ty inferCollectionFor(Impl &impl, Expr &e, const Scope &scope) {
  const Ty source = implInfer(impl, e.childAt(0), scope);
  if (pendingCollectionType(source))
    throw impl.err(DiagCode::UnknownType, "无法推断遍历集合的类型参数", e.line);
  std::vector<std::pair<std::string, Ty>> binders;
  if (!e.boolValue) {
    if (!e.forValueName.empty()) throw impl.err(DiagCode::ArgTypeMismatch, "范围遍历只能绑定一个名字", e.line);
    const Ty end = implInfer(impl, e.childAt(1), scope);
    if (source.kind != Ty::Int)
      throw impl.err(DiagCode::LoopRangeNotInt, "for 的起点是 " + source.displayName() + "，不是 Int", e.line)
          .withHint("两端都写成 Int，例如 for i in 0..n");
    if (end.kind != Ty::Int)
      throw impl.err(DiagCode::LoopRangeNotInt, "for 的终点是 " + end.displayName() + "，不是 Int", e.line)
          .withHint("两端都写成 Int，例如 for i in 0..n");
    binders.push_back({e.text, Ty(Ty::Int)});
  } else if (source.kind == Ty::Collection && source.enumName == "Map") {
    if (e.forValueName.empty())
      throw impl.err(DiagCode::ArgTypeMismatch, "Map 遍历必须绑定键和值两个名字", e.line)
          .withHint("写成 for key, value in mapping");
    binders = {{e.text, source.fields[0]}, {e.forValueName, source.fields[1]}};
  } else if (source.kind == Ty::List || (source.kind == Ty::Collection && source.enumName == "Set")) {
    if (!e.forValueName.empty()) throw impl.err(DiagCode::ArgTypeMismatch, "List/Set 遍历只能绑定一个名字", e.line);
    binders.push_back({e.text, source.kind == Ty::List ? *source.element : source.fields[0]});
  } else throw impl.err(DiagCode::ArgTypeMismatch, "for 遍历只支持 List、Map、Set 或 Int 范围", e.line);
  Scope inner = scope;
  const auto saved = impl.loopEnv.vars;
  for (const auto &binder : binders) {
    if (binder.first == "_") continue;
    if (inner.count(binder.first))
      throw impl.err(DiagCode::DuplicateName, "循环变量 " + binder.first + " 和已有名字重复", e.line);
    inner[binder.first] = binder.second;
    impl.loopEnv.vars.insert(binder.first);
  }
  checkLoopBody(impl, e.loopBody(), inner, impl.loopEnv);
  impl.loopEnv.vars = saved;
  return Ty(Ty::Unit);
}

}  // namespace thesis::types_detail
