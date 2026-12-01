#include "thesis/types_internal.h"

#include <algorithm>
#include <limits>

namespace thesis::types_detail {
namespace {

bool enumType(const Ty &type) { return type.kind == Ty::Variant || type.kind == Ty::Payload; }

// Nominal enum references form the graph. Function signatures describe code,
// not values embedded in the closure's environment, so they add no owned edge.
void enumReferences(const Ty &type, std::set<std::string> &out) {
  if (enumType(type)) { out.insert(type.enumName); return; }
  if (type.kind == Ty::Closure) return;
  if ((type.kind == Ty::List || type.kind == Ty::Option) && type.element)
    enumReferences(*type.element, out);
  if (type.kind == Ty::Result) {
    if (type.ok) enumReferences(*type.ok, out);
    if (type.err) enumReferences(*type.err, out);
  }
  if (type.kind == Ty::Collection)
    for (const auto &field : type.fields) enumReferences(field, out);
}

bool finite(const Ty &type, const std::set<std::string> &productive) {
  if (enumType(type)) return productive.count(type.enumName) != 0;
  switch (type.kind) {
    case Ty::Result:
      return !type.resultPartial && type.ok && type.err &&
          (finite(*type.ok, productive) || finite(*type.err, productive));
    // Empty/None are finite values even when their element type is recursive.
    case Ty::List: case Ty::Option: case Ty::Collection: return true;
    // A closure's code can have a recursive signature without evaluating it.
    case Ty::Closure: case Ty::Unit: case Ty::Int: case Ty::Float: case Ty::Bool: case Ty::Text: case Ty::Path: case Ty::Bytes:
      return true;
    // 定宽标量是没有字段的标量；元组当且仅当每个字段都有限。
    case Ty::Sized: return true;
    case Ty::Tuple:
      for (const Ty &field : type.fields)
        if (!finite(field, productive)) return false;
      return true;
    default: return false;
  }
}

bool pointerRoot(const Ty &type) {
  return type.kind == Ty::List || type.kind == Ty::Collection ||
      type.kind == Ty::Text || type.kind == Ty::Path || type.kind == Ty::Bytes || type.kind == Ty::Closure;
}

struct Graph {
  std::vector<std::string> names;
  std::map<std::string, size_t> ids;
  std::vector<std::vector<size_t>> edges, reverse;
  std::vector<size_t> component, sizes;

  explicit Graph(const Impl &impl) {
    for (const auto &entry : impl.enumNames) {
      ids[entry.first] = names.size();
      names.push_back(entry.first);
    }
    edges.resize(names.size()); reverse.resize(names.size());
    for (size_t i = 0; i < names.size(); ++i) {
      std::set<std::string> targets;
      for (const auto &variant : impl.enumVariants(names[i])) {
        const auto &info = impl.variantInfo.at({names[i], variant.name});
        for (const auto &field : info.fields) enumReferences(field, targets);
      }
      for (const auto &target : targets) {
        const auto found = ids.find(target);
        if (found == ids.end()) continue;
        edges[i].push_back(found->second);
        reverse[found->second].push_back(i);
      }
    }
    // Iterative Kosaraju: source declaration depth must not become C++ stack depth.
    std::vector<bool> seen(names.size(), false);
    std::vector<size_t> order;
    for (size_t root = 0; root < names.size(); ++root) {
      if (seen[root]) continue;
      seen[root] = true;
      std::vector<std::pair<size_t, size_t>> work{{root, 0}};
      while (!work.empty()) {
        const size_t node = work.back().first;
        size_t &next = work.back().second;
        if (next == edges[node].size()) { order.push_back(node); work.pop_back(); continue; }
        const size_t child = edges[node][next++];
        if (!seen[child]) { seen[child] = true; work.emplace_back(child, 0); }
      }
    }
    component.assign(names.size(), std::numeric_limits<size_t>::max());
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
      if (component[*it] != std::numeric_limits<size_t>::max()) continue;
      const size_t id = sizes.size();
      sizes.push_back(0);
      std::vector<size_t> work{*it}; component[*it] = id;
      while (!work.empty()) {
        const size_t node = work.back(); work.pop_back(); ++sizes[id];
        for (size_t child : reverse[node])
          if (component[child] == std::numeric_limits<size_t>::max()) {
            component[child] = id; work.push_back(child);
          }
      }
    }
  }

  bool recursive(size_t id) const {
    return sizes[component[id]] > 1 ||
        std::find(edges[id].begin(), edges[id].end(), id) != edges[id].end();
  }
};

}  // namespace

void registerEnumShape(Impl &impl, size_t index) {
  const auto &declaration = impl.program.decls[index].en;
  if (!declaration.typeParams.empty() || impl.registeredEnumShapes.count(declaration.name)) return;
  // Publish identity before resolving fields: the same generic specialization
  // can refer back to itself while its finite declaration shape is being built.
  impl.enumNames[declaration.name] = index;
  impl.enumTypes[declaration.name] = Ty::variant(declaration.name, "");
  struct Depth {
    Impl &impl;
    explicit Depth(Impl &value) : impl(value) { ++impl.enumShapeDepth; }
    ~Depth() { --impl.enumShapeDepth; }
  } depth(impl);
  for (const auto &variant : declaration.variants) {
    impl.variants.intern(declaration.name, variant.name);
    VariantInfo info;
    info.hasFields = !variant.params.empty();
    for (const auto &parameter : variant.params) {
      Ty field = impl.resolve(parameter.ty);
      // 资源句柄不能当枚举字段（specs/net-design.md §1）：枚举值可以活过
      // 句柄的作用域，而那正是 T0475 要拦的「谁在什么时候关它」说不清。
      if (field.isResource())
        throw impl.err(DiagCode::ResourceEscapes,
                       "资源句柄 " + field.displayName() + " 不能作为枚举 " +
                           declaration.name + " 的字段",
                       parameter.ty.line)
            .withHint("句柄只能出现在 let、形参、实参和 match 绑定位置；"
                      "需要留下「连接过」这件事时，记一个端口号或服务结果");
      // 6.1：任务句柄不能当枚举 / 记录的字段（资源是二等值，T0475）。
      requireNoTaskNesting(impl, field, declaration.line, "枚举字段");
      // specs/foreign-handle-design.md：C 句柄也不能当字段。枚举值可以活过
      // 函数的返回，而释放句柄的唯一办法是把它传回 extern fn —— 字段里的
      // 句柄没有「哪一行负责释放」的答案。
      if (field.isForeignHandle())
        throw impl.err(DiagCode::ForeignHandleMisplaced,
                       "C 句柄 ForeignHandle 不能作为枚举 " + declaration.name + " 的字段",
                       parameter.ty.line)
            .withHint("句柄只能裸露地出现在 let、形参、返回类型和 extern 实参里；"
                      "需要记录「操作过哪个对象」时，存 C 侧给的编号或名字");
      info.fields.push_back(std::move(field));
      info.fieldNames.push_back(parameter.name);
    }
    impl.variantInfo[{declaration.name, variant.name}] = std::move(info);
  }
  impl.registeredEnumShapes.insert(declaration.name);
  ++impl.enumShapeRevision;
}

void analyzeRecursiveEnums(Impl &impl) {
  if (!impl.enumShapesReady || impl.enumShapeDepth || impl.recursionRevision == impl.enumShapeRevision) return;
  // During registration a forward declaration may exist without its fields. No
  // speculative negative result may be cached before all concrete shapes exist.
  for (const auto &entry : impl.enumNames)
    if (!impl.registeredEnumShapes.count(entry.first)) return;
  const Graph graph(impl);
  std::set<std::string> productive;
  bool changed = true;
  while (changed) {
    changed = false;
    for (const auto &name : graph.names) {
      if (productive.count(name)) continue;
      for (const auto &variant : impl.enumVariants(name)) {
        const auto &fields = impl.variantInfo.at({name, variant.name}).fields;
        bool possible = true;
        for (const auto &field : fields) possible = possible && finite(field, productive);
        if (possible) { productive.insert(name); changed = true; break; }
      }
    }
  }
  // Use declaration order for stable, source-oriented diagnostics.
  for (const auto &declaration : impl.program.decls) {
    if (declaration.kind != Decl::Enum || !declaration.en.typeParams.empty()) continue;
    if (!productive.count(declaration.en.name)) {
      const auto &en = declaration.en;
      const std::string name = en.genericOrigin.empty() ? en.name :
          en.genericOrigin + formatTypeArguments(en.typeArgs);
      throw impl.err(DiagCode::TypeHasNoBase, "枚举 " + name + " 没有有限构造基底", en.line)
          .withHint("增加可以终止递归的变体，或使用 None、空列表、空集合等有限分支；互相递归的枚举也必须能终止");
    }
  }
  std::set<std::string> recursive;
  std::map<std::pair<std::string, std::string>, std::set<size_t>> boxed;
  for (size_t i = 0; i < graph.names.size(); ++i) {
    if (!graph.recursive(i)) continue;
    const auto &name = graph.names[i];
    recursive.insert(name);
    for (const auto &variant : impl.enumVariants(name)) {
      const auto &fields = impl.variantInfo.at({name, variant.name}).fields;
      for (size_t field = 0; field < fields.size(); ++field) {
        if (pointerRoot(fields[field])) continue;  // Already indirect in the canonical ABI.
        std::set<std::string> targets;
        enumReferences(fields[field], targets);
        for (const auto &target : targets) {
          const auto found = graph.ids.find(target);
          if (found != graph.ids.end() && graph.component[found->second] == graph.component[i]) {
            boxed[{name, variant.name}].insert(field);
            break;
          }
        }
      }
    }
  }
  impl.productiveEnums = std::move(productive);
  impl.recursiveEnums = std::move(recursive);
  impl.boxedFields = std::move(boxed);
  impl.recursionRevision = impl.enumShapeRevision;
}

void requireFiniteValue(Impl &impl, const Ty &, size_t) {
  // Recursion alone is legal. Validate finite inhabitants only when forward and
  // specialization shapes are complete; inferTypes also calls this analysis at exit.
  analyzeRecursiveEnums(impl);
}

}  // namespace thesis::types_detail
