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
      for (size_t i = 0; i < out.parts.size(); ++i) merge(out.parts[i], e->argAt(i));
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

std::string incomparable(Impl &impl, const Ty &t, const std::string &path,
                         std::set<std::string> &seen, bool allowUnknown) {
  if (t.kind == Ty::Closure) return path + " -> Fn (闭包)";
  if (t.kind == Ty::List || t.kind == Ty::Option) {
    if (t.elementUnknown || !t.element)
      return allowUnknown ? "" : path + " -> 未确定的元素类型";
    return incomparable(impl, *t.element, path + ".element", seen, allowUnknown);
  }
  if (t.kind == Ty::Result) {
    if (t.resultPartial || !t.ok || !t.err) {
      if (t.ok) {
        const auto bad = incomparable(impl, *t.ok, path + ".payload", seen, allowUnknown);
        if (!bad.empty()) return bad;
      }
      return allowUnknown ? "" : path + " -> 未确定的 Result 分支";
    }
    auto bad = incomparable(impl, *t.ok, path + ".Ok", seen, allowUnknown);
    return bad.empty() ? incomparable(impl, *t.err, path + ".Err", seen, allowUnknown) : bad;
  }
  if (t.kind == Ty::Collection) {
    if (t.enumName != "Map" && t.enumName != "Set") return path + " -> " + t.enumName;
    for (size_t i = 0; i < t.fields.size(); ++i) {
      auto bad = incomparable(impl, t.fields[i], path +
          (t.enumName == "Set" ? ".element" : i == 0 ? ".key" : ".value"), seen, allowUnknown);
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
            path + "." + entry.first.second + "." + field, seen, allowUnknown);
        if (!bad.empty()) return bad;
      }
    }
  }
  return "";
}

}  // namespace

void requireFiniteValue(Impl &impl, const Ty &type, size_t line) {
  std::set<std::string> active, done;
  std::function<void(const Ty &)> visit = [&](const Ty &t) {
    if (isEnum(t)) {
      if (done.count(t.enumName)) return;
      if (!active.insert(t.enumName).second)
        throw impl.err(DiagCode::RecursiveType,
            "递归类型 " + t.enumName + " 尚不支持结构比较或 Map/Set 存储", line)
            .withHint("枚举通过容器间接包含自己也属于递归类型；此功能需要递归类型支持");
      for (const auto &entry : impl.variantInfo)
        if (entry.first.first == t.enumName)
          for (const auto &field : entry.second.fields) visit(field);
      active.erase(t.enumName);
      done.insert(t.enumName);
    } else if ((t.kind == Ty::List || t.kind == Ty::Option) && t.element) {
      visit(*t.element);
    } else if (t.kind == Ty::Result) {
      if (t.ok) visit(*t.ok);
      if (t.err) visit(*t.err);
    } else if (t.kind == Ty::Collection) {
      for (const auto &field : t.fields) visit(field);
    }
    // Closure signatures are not owned value fields; closure equality is rejected separately.
  };
  visit(type);
}

void requireComparable(Impl &impl, const Ty &type, size_t line,
                       const std::string &path, bool allowUnknown) {
  requireFiniteValue(impl, type, line);
  std::set<std::string> seen;
  const auto bad = incomparable(impl, type, path, seen, allowUnknown);
  if (!bad.empty())
    throw impl.err(DiagCode::BinaryNotApplicable, "这个类型不能作结构比较：" + bad, line)
        .withHint("不可比较的成分是 " + bad + "；请改为比较其中可比较的字段");
}

void validateCollectionInputs(Impl &impl) {
  for (const auto &input : impl.collectionInputs) {
    requireFiniteValue(impl, input.first, input.second);
    requireComparable(impl, input.first.fields[0], input.second,
        input.first.enumName + ".key");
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
