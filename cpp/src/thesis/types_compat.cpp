#include "thesis/types_internal.h"
#include "thesis/collections.h"
#include "thesis/sized_types.h"
#include <algorithm>

namespace thesis::types_detail {

/// `a + b` 之类:两个分支的类型必须能共用一个表示。
std::optional<Ty> binaryResult(const std::string &op, const Ty &lt, const Ty &rt) {
  // 定宽标量：**同类型**才能运算（`U8` + `I32` 不混用），结果还是那个类型。
  // 溢出在宽度内回绕（发射层先扩到 i64 再截回）。
  if (lt.kind == Ty::Sized && rt.kind == Ty::Sized) {
    if (lt.enumName != rt.enumName) return std::nullopt;
    const SizedTypeInfo *info = findSizedType(lt.enumName);
    if (info == nullptr) return std::nullopt;
    if (op == "<" || op == "<=" || op == ">" || op == ">=") return Ty(Ty::Bool);
    if (op == "+" || op == "-" || op == "*") return lt;
    if (op == "/") return lt;
    if (op == "%" && !info->floating) return lt;
    return std::nullopt;
  }
  if (lt.kind == Ty::Float && rt.kind == Ty::Float) {
    if (op == "+" || op == "-" || op == "*" || op == "/") return Ty(Ty::Float);
    if (op == "<" || op == "<=" || op == ">" || op == ">=") return Ty(Ty::Bool);
    return std::nullopt;
  }
  // ROADMAP 7.4：`Decimal` 的四则与比较。和 `Float` 同一张形状表，但**没有 `%`**
  // ——定点余数没有广泛共识的含义（specs/numeric-design.md §2.7）。
  // 和 `Int` / `Float` 混用仍然落空，报 T0411：没有隐式转换（ROADMAP §9 第 7 条）。
  if (lt.kind == Ty::Decimal && rt.kind == Ty::Decimal) {
    if (op == "+" || op == "-" || op == "*" || op == "/") return Ty(Ty::Decimal);
    if (op == "<" || op == "<=" || op == ">" || op == ">=") return Ty(Ty::Bool);
    return std::nullopt;
  }
  // `BigInt` 的四则是函数不是运算符（`bigint_add` 等），所以这里刻意什么都不放。
  if (op == "+") {
    if (lt.kind == Ty::Int && rt.kind == Ty::Int) return Ty(Ty::Int);
    if (lt.kind == Ty::Text && rt.kind == Ty::Text) return Ty(Ty::Text);
    return std::nullopt;
  }
  if (op == "-" || op == "*" || op == "/" || op == "%") {
    if (lt.kind == Ty::Int && rt.kind == Ty::Int) return Ty(Ty::Int);
    return std::nullopt;
  }
  if (op == "<" || op == "<=" || op == ">" || op == ">=") {
    if (lt.kind == Ty::Int && rt.kind == Ty::Int) return Ty(Ty::Bool);
    if (lt.kind == Ty::Text && rt.kind == Ty::Text) return Ty(Ty::Bool);
    return std::nullopt;
  }
  if (op == "and" || op == "or") {
    if (lt.kind == Ty::Bool && rt.kind == Ty::Bool) return Ty(Ty::Bool);
    return std::nullopt;
  }
  return std::nullopt;
}

/// `Ok(3)` 推断出来是 Result<Int, Int>,但它要能喂给 Result<Int, E>。
/// 规矩:两边的「标签 + 值」分别相容就算相容 —— 半成品只在一侧有空位。
///
/// 还要认「错位」的一种形状:`Err(Enum.V)` 的标签写在成功位、值写在失败位
/// (语言里没有 `Ok`/`Err` 关键字,它们只是两个构造器名字),所以两个方向都比一次。
bool resultCompatible(const Ty &a, const Ty &b) {
  if (a == b) return true;
  if ((a.kind == Ty::Variant || a.kind == Ty::Payload) &&
      (b.kind == Ty::Variant || b.kind == Ty::Payload)) return a.enumName == b.enumName;
  if ((a.kind == Ty::Option && b.kind == Ty::Option) || (a.kind == Ty::List && b.kind == Ty::List))
    return a.elementUnknown || b.elementUnknown || resultCompatible(*a.element, *b.element);
  if (a.kind == Ty::Closure && b.kind == Ty::Closure) {
    if (a.params.size() != b.params.size() || !a.ret || !b.ret) return false;
    for (size_t i = 0; i < a.params.size(); ++i)
      if (!resultCompatible(a.params[i], b.params[i])) return false;
    return resultCompatible(*a.ret, *b.ret);
  }
  if (a.kind == Ty::Collection && b.kind == Ty::Collection && a.enumName == b.enumName &&
      (a.enumName == "Map" || a.enumName == "Set")) {
    if (!a.pendingArgs && !b.pendingArgs && a.fields.size() != b.fields.size()) return false;
    for (size_t i = 0; i < a.fields.size() && i < b.fields.size(); ++i)
      if (!resultCompatible(a.fields[i], b.fields[i])) return false;
    return true;
  }
  if (tyMatches(a, b)) return true;
  if (a.kind == Ty::Result && b.kind == Ty::Result) {
    // 两侧都完整:两支分别相容(`Ok([])` 的 `List<?>` 要能喂给 `List<Int>`)。
    if (!a.resultPartial && !b.resultPartial)
      return resultCompatible(*a.ok, *b.ok) && resultCompatible(*a.err, *b.err);
    // 两侧都是半成品:只有手里那一支能比。
    if (a.resultPartial && b.resultPartial) return resultCompatible(*a.ok, *b.ok);
    // 一侧半成品:类型里不记它是 Ok 还是 Err(那在表达式节点的 `resultTag` 上),
    // 所以这里只问「能不能放进其中一支」;放进哪一支由 `contextualize` 按 tag 核对。
    const Ty &partial = a.resultPartial ? a : b;
    const Ty &full = a.resultPartial ? b : a;
    return resultCompatible(*partial.ok, *full.ok) || resultCompatible(*partial.ok, *full.err);
  }
  return false;
}

/// `when` 表达式和 `match` 的分支合流:两边能共用一个表示就算相容。
/// 和返回值那条路用的是同一套规矩(见 `resultCompatible`),另外多照顾
/// 「半成品的 Result」和「空列表」这两种「还不知道具体类型」的形状:
/// 合流之后应该取那一边知道得更多的,而不是停在半成品上。
std::optional<Ty> mergeBranches(const Ty &a, const Ty &b) {
  if (a.kind == Ty::Collection && b.kind == Ty::Collection && a.enumName == b.enumName &&
      (a.enumName == "Map" || a.enumName == "Set")) {
    std::vector<Ty> fields;
    const size_t count = std::max(a.fields.size(), b.fields.size());
    for (size_t i = 0; i < count; ++i) {
      if (i >= a.fields.size()) fields.push_back(b.fields[i]);
      else if (i >= b.fields.size()) fields.push_back(a.fields[i]);
      else { const auto field = mergeBranches(a.fields[i], b.fields[i]); if (!field) return std::nullopt; fields.push_back(*field); }
    }
    Ty result = Ty::collection(a.enumName, fields);
    result.pendingArgs = count < (a.enumName == "Map" ? 2u : 1u);
    return result;
  }
  if (a.kind == Ty::List && b.kind == Ty::List) {
    if (a.elementUnknown) return b;
    if (b.elementUnknown) return a;
    const auto element = mergeBranches(*a.element, *b.element);
    if (element) return Ty::list(*element);
    return std::nullopt;
  }

  if ((a.kind == Ty::Variant || a.kind == Ty::Payload) &&
      (b.kind == Ty::Variant || b.kind == Ty::Payload) && a.enumName == b.enumName && a != b)
    return Ty::variant(a.enumName, "");
  if (a.kind == Ty::Option && b.kind == Ty::Option) {
    if (a.elementUnknown) return b;
    if (b.elementUnknown) return a;
    auto value = mergeBranches(*a.element, *b.element);
    if (value) return Ty::option(*value);
    return std::nullopt;
  }
  if (resultCompatible(a, b)) {
    if (a.isPlaceholderResult() && b.kind == Ty::Result && !b.isPlaceholderResult()) return b;
    if (b.isPlaceholderResult() && a.kind == Ty::Result && !a.isPlaceholderResult()) return a;
    if (a.kind == Ty::List && b.kind == Ty::List) {
      if (a.elementUnknown && !b.elementUnknown) return b;
      if (b.elementUnknown && !a.elementUnknown) return a;
    }
    return a;
  }
  // 枚举的不同变体可以合流(声明 `-> E` 只知道枚举,不知道是哪一支)。
  if (a.kind == Ty::Variant && b.kind == Ty::Variant && a.enumName == b.enumName) return a;
  if (a.kind == Ty::Payload && b.kind == Ty::Variant && a.enumName == b.enumName) return a;
  if (a.kind == Ty::Variant && b.kind == Ty::Payload && a.enumName == b.enumName) return b;
  return std::nullopt;
}

// Mutable containers store the enum type, not the first inserted variant. This
// also prevents Set iteration from promising a variant-specific field projection.
Ty containerType(const Ty &type) {
  if (type.kind == Ty::Variant || type.kind == Ty::Payload)
    return Ty::variant(type.enumName, "");
  Ty out = type;
  if ((type.kind == Ty::List || type.kind == Ty::Option) && type.element && !type.elementUnknown)
    out.element = std::make_shared<Ty>(containerType(*type.element));
  if (type.kind == Ty::Result && type.ok && type.err)
    return type.resultPartial ? Ty::partialResult(containerType(*type.ok)) :
        Ty::result(containerType(*type.ok), containerType(*type.err));
  for (auto &field : out.fields) field = containerType(field);
  if (type.kind == Ty::Closure) {
    for (auto &param : out.params) param = containerType(param);
    if (type.ret) out.ret = std::make_shared<Ty>(containerType(*type.ret));
  }
  return out;
}

void contextualize(Impl &impl, Expr &e, const Ty &target) {
  if (e.ty.kind == Ty::Option && target.kind == Ty::Option && !target.elementUnknown) {
    if (!resultCompatible(e.ty, target))
      throw impl.err(DiagCode::ArgTypeMismatch, "Option payload 类型不相容", e.line);
    e.ty = target;
    if (e.kind == ExprKind::Call && e.resultTag == 2) contextualize(impl, e.argAt(0), *target.element);
  }
  if (e.ty.kind == Ty::Result && target.kind == Ty::Result && e.kind == ExprKind::Call && e.resultTag != 0) {
    const Ty &branch = e.resultTag > 0 ? *target.ok : *target.err;
    if (!resultCompatible(e.argAt(0).ty, branch))
      throw impl.err(DiagCode::ArgTypeMismatch, "Result 分支类型不相容", e.line);
    e.ty = target;
    // 负载自己也可能是半成品(`Ok(None)`、`Ok([])`、`Ok(Ok(1))`):一起补全。
    contextualize(impl, e.argAt(0), branch);
  }
  if (e.ty.kind == Ty::List && target.kind == Ty::List && target.element) {
    if (!resultCompatible(e.ty, target)) throw impl.err(DiagCode::ArgTypeMismatch, "列表元素类型不相容", e.line);
    if (e.kind == ExprKind::List)
      for (Expr &child : e.children) contextualize(impl, child, *target.element);
    e.ty = target;
  }
  if (e.ty.kind == Ty::Collection && target.kind == Ty::Collection &&
      (target.enumName == "Map" || target.enumName == "Set") &&
      e.ty.enumName == target.enumName && resultCompatible(e.ty, target)) {
    e.ty = target;
    if (e.kind == ExprKind::Call && e.callee().kind == ExprKind::Ident) {
      const auto *builtin = collectionBuiltin(e.callee().text);
      if (builtin && (builtin->action == 'n' || builtin->action == 'e'))
        for (size_t i = 0; i < target.fields.size() && i < e.argCount(); ++i)
          contextualize(impl, e.argAt(i), target.fields[i]);
      if (builtin && builtin->action == 'w') {
        contextualize(impl, e.argAt(0), target);
        if (!target.fields.empty()) contextualize(impl, e.argAt(1), target.fields[0]);
        if (e.argCount() == 3 && target.fields.size() == 2) contextualize(impl, e.argAt(2), target.fields[1]);
      }
    }
  }
  // A comparison may supply the first concrete payload type for read/append builtins.
  if (e.kind == ExprKind::Call && e.callee().kind == ExprKind::Ident &&
      resultCompatible(e.ty, target)) {
    const auto &name = e.callee().text;
    if (name == "list_get" && e.argCount() == 2 && target.kind == Ty::Option && target.element) {
      contextualize(impl, e.argAt(0), Ty::list(*target.element));
      e.ty = target;
    } else if ((name == "list_append" || name == "list_set") && target.kind == Ty::List && target.element) {
      contextualize(impl, e.argAt(0), target);
      contextualize(impl, e.argAt(e.argCount() - 1), *target.element);
      e.ty = target;
    } else if (name == "map_get" && e.argCount() == 2 && target.kind == Ty::Option && target.element &&
               e.argAt(0).ty.kind == Ty::Collection) {
      Ty collection = e.argAt(0).ty;
      if (collection.fields.size() == 2) collection.fields[1] = *target.element;
      else if (collection.fields.size() == 1) collection.fields.push_back(*target.element);
      contextualize(impl, e.argAt(0), collection);
      e.ty = target;
    }
  }
  if (e.kind == ExprKind::When)
    for (size_t i = 0; i < e.whenArms.size(); ++i) contextualize(impl, e.childAt(2*i+1), target);
  if (e.kind == ExprKind::Match)
    for (size_t i = 0; i < e.matchArms.size(); ++i) contextualize(impl, e.childAt(i+1), target);
  if ((e.kind == ExprKind::When || e.kind == ExprKind::Match) && resultCompatible(e.ty, target)) e.ty = target;
}

void requireKnown(Impl &impl, const Expr &e) {
  if (e.hasTy && pendingCollectionType(e.ty))
    throw impl.err(DiagCode::UnknownType, "无法推断值的完整类型（空集合需要注解或上下文）", e.line);
  if (e.hasTy) validateCollectionType(impl, e.ty, e.line);
  if (e.hasTy && e.ty.kind == Ty::Option && e.ty.elementUnknown)
    throw impl.err(DiagCode::UnknownType, "无法推导 None 的 Option 元素类型", e.line);
  // 半成品的 Result 没有运行期表示:`let r = Ok(1)` 不知道失败那一支是什么。
  if (e.hasTy && e.ty.isPlaceholderResult())
    throw impl.err(DiagCode::UnknownType, "只写了 Result 的一支，另一支的类型推不出来", e.line)
        .withHint("给它一个类型注解，例如 let r: Result<Int, MyError> = Ok(1)");
  for (const Expr &child : e.children) requireKnown(impl, child);
}

}  // namespace thesis::types_detail
