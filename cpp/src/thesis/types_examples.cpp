#include "thesis/types_internal.h"
#include "thesis/types_example_names.h"

namespace thesis::types_detail {
namespace {

bool concreteType(const Ty &type) {
  if (type.pendingArgs) return false;
  if (type.kind == Ty::List || type.kind == Ty::Option)
    return !type.elementUnknown && type.element && concreteType(*type.element);
  if (type.kind == Ty::Result)
    return !type.resultPartial && type.ok && type.err &&
        concreteType(*type.ok) && concreteType(*type.err);
  for (const auto &field : type.fields) if (!concreteType(field)) return false;
  if (type.kind == Ty::Closure) {
    for (const auto &parameter : type.params) if (!concreteType(parameter)) return false;
    return type.ret && concreteType(*type.ret);
  }
  return true;
}

// Parameters and local bindings are runtime names. Example expectations are in
// the global constant scope even when a function has a parameter of that name.
void rejectRuntimeNames(Impl &impl, const std::set<std::string> &names, const Expr &e) {
  if (e.kind == ExprKind::Ident && !impl.globals.count(e.text) && names.count(e.text))
    throw impl.err(DiagCode::ExampleNotConstant,
        "example 的期望值不能引用运行期名字 " + e.text, e.line)
        .withHint("直接写出期望值；形参、局部绑定和循环变量不属于 example 的常量作用域");
  if (e.kind == ExprKind::Field) return;  // Enum name, not a runtime identifier.
  const size_t begin = e.kind == ExprKind::Call ? 1 : 0;
  for (size_t i = begin; i < e.children.size(); ++i) rejectRuntimeNames(impl, names, e.children[i]);
}

bool expectedTypeError(DiagCode code) {
  return code == DiagCode::ArgTypeMismatch || code == DiagCode::ListElementMismatch ||
      code == DiagCode::ResultBranchMismatch || code == DiagCode::ReturnTypeMismatch;
}

ThesisError mismatch(Impl &impl, const Example &example, const Ty &target,
                     const std::string &reason, size_t line) {
  const std::string actual = example.expected.hasTy ?
      "，实际是 " + example.expected.ty.displayName() : "";
  return impl.err(DiagCode::ExampleTypeMismatch,
      "example 的期望值应为 " + target.displayName() + actual +
          (reason.empty() ? "" : "：" + reason), line)
      .withHint("按左边这一次调用的返回类型填写期望值；枚举请使用具名变体而不是编号");
}

}  // namespace

void checkExample(Impl &impl, const FnDecl &owner, Example &example) {
  struct OwnerScope {
    Impl &impl;
    const FnDecl *saved;
    OwnerScope(Impl &i, const FnDecl &f) : impl(i), saved(i.currentFn) { impl.currentFn = &f; }
    ~OwnerScope() { impl.currentFn = saved; }
  } ownerScope(impl, owner);

  // This happens outside the expected-value catch: bad call arguments retain
  // their own diagnostics, and RHS values never choose generic specializations.
  validateCollectionUpdateExpression(impl, example.call);
  validateCollectionUpdateExpression(impl, example.expected);
  const Ty target = implInfer(impl, example.call, impl.globals);
  requireKnown(impl, example.call);
  if (!concreteType(target))
    throw impl.err(DiagCode::UnknownType, "example 调用的返回类型尚未具体化", example.call.line);
  rejectRuntimeNames(impl, example_detail::runtimeNames(owner), example.expected);
  try {
    const Ty actual = implInfer(impl, example.expected, impl.globals, &target);
    if (!resultCompatible(actual, target) || !concreteType(actual))
      throw mismatch(impl, example, target, "两边没有相容的具体类型", example.expected.line);
    contextualize(impl, example.expected, target);
    requireKnown(impl, example.expected);
  } catch (const ThesisError &error) {
    if (!expectedTypeError(error.code)) throw;
    throw mismatch(impl, example, target, error.message,
        error.line == 0 ? example.expected.line : error.line);
  }
  // Unit is a concrete singleton: the driver still executes the call, then its
  // expected () compares true. inferEquality's top-level Unit prohibition is for operators.
  requireComparable(impl, target, example.expected.line, "example result");
  requireExampleConstant(impl, example.expected);
}

}  // namespace thesis::types_detail
