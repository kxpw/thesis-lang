#include "thesis/types_internal.h"
#include "thesis/collections.h"

namespace thesis::types_detail {
namespace {

// A hole is distinct from Unit: Result<Unit, E> has a concrete success type.
// Result constructor tags live on expressions, so Ty alone cannot unify Ok/Err.
struct Shape {
  bool hole = true;
  bool valid = true;
  Ty type;
  std::vector<Shape> parts;
};

bool isEnum(const Ty &t) { return t.kind == Ty::Variant || t.kind == Ty::Payload; }

bool mergeShape(Shape &a, const Shape &b) {
  if (!a.valid || !b.valid) return false;
  if (b.hole) return true;
  if (a.hole) { a = b; return true; }
  if (isEnum(a.type) && isEnum(b.type)) return a.type.enumName == b.type.enumName;
  if (a.type.kind != b.type.kind || a.parts.size() != b.parts.size()) return false;
  if (a.type.kind == Ty::Collection && a.type.enumName != b.type.enumName) return false;
  if (a.parts.empty() && a.type != b.type) return false;
  for (size_t i = 0; i < a.parts.size(); ++i)
    if (!mergeShape(a.parts[i], b.parts[i])) return false;
  return true;
}

Shape shapeOf(const Ty &t, const Expr *e = nullptr) {
  Shape out;
  out.hole = false;
  out.type = isEnum(t) ? Ty::variant(t.enumName, "") : t;
  if (t.kind == Ty::List || t.kind == Ty::Option) {
    out.parts.push_back(t.elementUnknown || !t.element ? Shape{} : shapeOf(*t.element));
  } else if (t.kind == Ty::Result) {
    out.parts.resize(2);
    if (!t.resultPartial && t.ok && t.err) {
      out.parts[0] = shapeOf(*t.ok);
      out.parts[1] = shapeOf(*t.err);
    }
  } else if (t.kind == Ty::Collection) {
    for (const auto &field : t.fields) out.parts.push_back(shapeOf(field));
    if (t.pendingArgs) out.parts.resize(t.enumName == "Map" ? 2 : 1);
  }
  if (!e) return out;
  const auto merge = [&](Shape &part, const Expr &child) {
    const Shape next = shapeOf(child.ty, &child);
    // Inference has already checked ordinary branch/element compatibility.
    // Keep conflicting evidence for the equality-specific diagnostic below.
    if (!mergeShape(part, next)) part.valid = false;
  };
  if (e->kind == ExprKind::List && t.kind == Ty::List) {
    for (const auto &child : e->children) merge(out.parts[0], child);
  } else if (e->kind == ExprKind::Call && t.kind == Ty::Option && e->resultTag == 2) {
    merge(out.parts[0], e->argAt(0));
  } else if (e->kind == ExprKind::Call && t.kind == Ty::Result &&
             (e->resultTag == 1 || e->resultTag == -1)) {
    merge(out.parts[e->resultTag > 0 ? 0 : 1], e->argAt(0));
  } else if (e->kind == ExprKind::Call && t.kind == Ty::Collection &&
             e->callee().kind == ExprKind::Ident) {
    const auto *builtin = collectionBuiltin(e->callee().text);
    if (builtin && (builtin->action == 'n' || builtin->action == 'e'))
      for (size_t i = 0; i < out.parts.size() && i < e->argCount(); ++i) merge(out.parts[i], e->argAt(i));
  }
  if (e->kind == ExprKind::When)
    for (size_t i = 0; i < e->whenArms.size(); ++i) merge(out, e->childAt(2 * i + 1));
  if (e->kind == ExprKind::Match)
    for (size_t i = 0; i < e->matchArms.size(); ++i) merge(out, e->childAt(i + 1));
  return out;
}

std::optional<Ty> concrete(const Shape &shape) {
  if (shape.hole || !shape.valid) return std::nullopt;
  std::vector<Ty> parts;
  for (const auto &part : shape.parts) {
    auto type = concrete(part);
    if (!type) return std::nullopt;
    parts.push_back(*type);
  }
  switch (shape.type.kind) {
    case Ty::List: return Ty::list(parts[0]);
    case Ty::Option: return Ty::option(parts[0]);
    case Ty::Result:
      if (!isEnum(parts[1])) return std::nullopt;
      return Ty::result(parts[0], parts[1]);
    case Ty::Collection: return Ty::collection(shape.type.enumName, parts);
    default: return shape.type;
  }
}

bool unresolvedCollection(const Ty &type) {
  if (type.pendingArgs || (type.kind == Ty::List && type.elementUnknown)) return true;
  if ((type.kind == Ty::List || type.kind == Ty::Option) && type.element)
    return unresolvedCollection(*type.element);
  if (type.kind == Ty::Result && type.ok && type.err)
    return unresolvedCollection(*type.ok) || unresolvedCollection(*type.err);
  for (const auto &field : type.fields) if (unresolvedCollection(field)) return true;
  return false;
}

std::string incomparable(Impl &impl, const Ty &t, const std::string &path,
                         std::set<std::string> &seen, bool allowUnknown, bool key = false, bool *floatKey = nullptr) {
  if (key && t.kind == Ty::Float) {
    if (floatKey) *floatKey = true;
    return path + " -> Float (NaN 不适合作为集合键)";
  }
  // ROADMAP 7.4：`FloatArray` 的元素是 `Float`，所以含它的键同样拒绝。
  // 判据不是「它是数组」，而是「它的元素是 NaN 不等于自己的那种数」——
  // 和 Float 那条是同一条理由（specs/numeric-design.md §4.4）。
  if (key && t.kind == Ty::FloatArray) {
    if (floatKey) *floatKey = true;
    return path + " -> FloatArray (元素是 Float，NaN 不适合作为集合键)";
  }
  if (t.kind == Ty::Closure) return path + " -> Fn (闭包)";
  // 6.2：句柄是第二类值，`==` 要问「是不是同一个句柄」，而那会把它暴露成身份。
  // 设计稿 §7 把这条归到既有的结构比较检查（T0415）。
  if (t.kind == Ty::Resource) return path + " -> " + t.displayName() + " (资源句柄)";
  // specs/foreign-handle-design.md 规则四：句柄没有 `==`。两个句柄相等只说明
  // 它们指向同一个 C 对象，那是身份比较；语言不把身份暴露成值。
  if (t.kind == Ty::ForeignHandle) return path + " -> ForeignHandle (C 句柄)";
  if (t.kind == Ty::Tuple) {
    // 逐字段判断：`(Int, Text)` 可比，`(Fn<…>, Int)` 不可比。
    for (size_t i = 0; i < t.fields.size(); ++i) {
      auto bad = incomparable(impl, t.fields[i], path + "." + std::to_string(i), seen,
                              allowUnknown, key, floatKey);
      if (!bad.empty()) return bad;
    }
    return "";
  }
  if (t.kind == Ty::List || t.kind == Ty::Option) {
    if (t.elementUnknown || !t.element)
      return allowUnknown ? "" : path + " -> 未确定的元素类型";
    return incomparable(impl, *t.element, path + ".element", seen, allowUnknown, key, floatKey);
  }
  if (t.kind == Ty::Result) {
    if (t.resultPartial || !t.ok || !t.err) {
      if (t.ok) {
        const auto bad = incomparable(impl, *t.ok, path + ".payload", seen, allowUnknown, key, floatKey);
        if (!bad.empty()) return bad;
      }
      return allowUnknown ? "" : path + " -> 未确定的 Result 分支";
    }
    auto bad = incomparable(impl, *t.ok, path + ".Ok", seen, allowUnknown, key, floatKey);
    return bad.empty() ? incomparable(impl, *t.err, path + ".Err", seen, allowUnknown, key, floatKey) : bad;
  }
  if (t.kind == Ty::Collection) {
    if (t.enumName != "Map" && t.enumName != "Set") return path + " -> " + t.enumName;
    for (size_t i = 0; i < t.fields.size(); ++i) {
      auto bad = incomparable(impl, t.fields[i], path +
          (t.enumName == "Set" ? ".element" : i == 0 ? ".key" : ".value"), seen, allowUnknown, key, floatKey);
      if (!bad.empty()) return bad;
    }
  }
  if (isEnum(t) && seen.insert(t.enumName).second) {
    // The selected variant is irrelevant: the enum's whole static type must be comparable.
    for (const auto &entry : impl.variantInfo) {
      if (entry.first.first != t.enumName) continue;
      for (size_t i = 0; i < entry.second.fields.size(); ++i) {
        const std::string field = i < entry.second.fieldNames.size() ?
            entry.second.fieldNames[i] : std::to_string(i);
        auto bad = incomparable(impl, entry.second.fields[i],
            path + "." + entry.first.second + "." + field, seen, allowUnknown, key, floatKey);
        if (!bad.empty()) return bad;
      }
    }
  }
  return "";
}

}  // namespace

void requireComparable(Impl &impl, const Ty &type, size_t line,
                       const std::string &path, bool allowUnknown) {
  requireFiniteValue(impl, type, line);
  std::set<std::string> seen;
  const auto bad = incomparable(impl, type, path, seen, allowUnknown);
  if (!bad.empty())
    throw impl.err(DiagCode::BinaryNotApplicable, "这个类型不能作结构比较：" + bad, line)
        .withHint("不可比较的成分是 " + bad + "；请改为比较其中可比较的字段");
}

void requireCollectionKey(Impl &impl, const Ty &type, size_t line,
                          const std::string &path, bool allowUnknown) {
  requireFiniteValue(impl, type, line);
  // 元组现在是可比较的，但还没有哈希（`emit_hash` 只有逐字段比较那一半）。
  // 与其在发射期报「后端 bug」，不如在这里说清楚，并给出能用的替代写法。
  std::function<bool(const Ty &)> hasTuple = [&](const Ty &t) {
    if (t.kind == Ty::Tuple) return true;
    // 定宽标量也还没有哈希路径（`emit_hash` 只认 `Int` / `Bool` / `Float` / …）。
    if (t.kind == Ty::Sized) return true;
    for (const Ty &field : t.fields) if (hasTuple(field)) return true;
    if (t.element && hasTuple(*t.element)) return true;
    if (t.ok && hasTuple(*t.ok)) return true;
    if (t.err && hasTuple(*t.err)) return true;
    for (const Ty &parameter : t.params) if (hasTuple(parameter)) return true;
    if (t.ret && hasTuple(*t.ret)) return true;
    return false;
  };
  if (hasTuple(type))
    throw impl.err(DiagCode::BinaryNotApplicable,
                   "元组与定宽标量暂不能作为 Map 的键或 Set 的元素：" + type.displayName(), line)
        .withHint("换成一个单变体枚举（记录）作键，或者转成 Int / Text 再当键");
  std::set<std::string> seen;
  bool floatKey = false;
  const auto bad = incomparable(impl, type, path, seen, allowUnknown, true, &floatKey);
  if (!bad.empty())
    throw impl.err(floatKey ? DiagCode::ArgTypeMismatch : DiagCode::BinaryNotApplicable,
        "这个类型不能作为 Map 的键或 Set 的元素：" + bad, line)
        .withHint("键必须递归地构成等价关系；不可比较的成分是 " + bad);
}

void validateCollectionInputs(Impl &impl) {
  for (const auto &input : impl.collectionInputs) {
    validateCollectionType(impl, input.first, input.second);
  }
}

Ty inferEquality(Impl &impl, Expr &e, const Scope &scope) {
  Expr &left = e.childAt(0);
  Expr &right = e.childAt(1);
  implInfer(impl, left, scope);
  implInfer(impl, right, scope);
  requireComparable(impl, left.ty, e.line, "左值", true);
  requireComparable(impl, right.ty, e.line, "右值", true);
  Shape common = shapeOf(left.ty, &left);
  const Shape other = shapeOf(right.ty, &right);
  const bool compatible = mergeShape(common, other);
  const auto target = compatible ? concrete(common) : std::optional<Ty>{};
  if (!target && compatible && (unresolvedCollection(left.ty) || unresolvedCollection(right.ty)))
    throw impl.err(DiagCode::UnknownType, "无法推断比较中空集合的具体类型", e.line);
  if (!target || target->isUnit())
    throw impl.err(DiagCode::BinaryNotApplicable,
        e.text + " 的两边没有共同的具体可比较类型：" + left.ty.displayName() +
        " 和 " + right.ty.displayName(), e.line)
        .withHint("为 None、空列表或 Result 的缺失分支提供具体类型注解，并让两边类型一致");
  requireComparable(impl, *target, e.line, target->displayName());
  contextualize(impl, left, *target);
  contextualize(impl, right, *target);
  requireKnown(impl, left);
  requireKnown(impl, right);
  return Ty(Ty::Bool);
}

}  // namespace thesis::types_detail
