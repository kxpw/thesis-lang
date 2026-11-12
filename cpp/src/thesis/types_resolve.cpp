#include "thesis/types_internal.h"
#include "thesis/collections.h"

namespace thesis::types_detail {

bool Impl::iteratorElementSafe(const Ty &t, std::set<std::string> &seen) {
  if (t.isUnit() || t.kind == Ty::Closure) return false;
  if (t.kind == Ty::List || t.kind == Ty::Option)
    return !t.elementUnknown && t.element && iteratorElementSafe(*t.element, seen);
  if (t.kind == Ty::Result)
    return t.ok && t.err && iteratorElementSafe(*t.ok, seen) && iteratorElementSafe(*t.err, seen);
  if (t.kind == Ty::Variant || t.kind == Ty::Payload) {
    if (!seen.insert(t.enumName).second) return true;
    for (const auto &v : variantInfo) if (v.first.first == t.enumName)
      for (const auto &f : v.second.fields) if (!iteratorElementSafe(f, seen)) return false;
  }
  for (const auto &f : t.fields) if (!iteratorElementSafe(f, seen)) return false;
  return true;
}

bool Impl::containsIterator(const Ty &t, std::set<std::string> &seen) {
  if (t.kind == Ty::Collection && t.enumName == "Iterator") return true;
  if ((t.kind == Ty::List || t.kind == Ty::Option) && t.element && containsIterator(*t.element, seen)) return true;
  if (t.kind == Ty::Result && ((t.ok && containsIterator(*t.ok, seen)) || (t.err && containsIterator(*t.err, seen)))) return true;
  if ((t.kind == Ty::Variant || t.kind == Ty::Payload) && seen.insert(t.enumName).second)
    for (const auto &v : variantInfo) if (v.first.first == t.enumName)
      for (const auto &f : v.second.fields) if (containsIterator(f, seen)) return true;
  return false;
}

void Impl::requireIteratorOutput(const Ty &t, size_t line) {
  std::set<std::string> seen;
  if (containsIterator(t, seen))
    throw err(DiagCode::ArgTypeMismatch, "Iterator output is unsupported; use collect/next/match", line);
}

std::string Impl::quotedIntent(size_t errorLine) const {
  if (currentFn == nullptr || !currentFn->hasIntent) return std::string();
  if (currentFn->intent.text.empty()) return std::string();
  if (errorLine != 0 && currentFn->intent.line == errorLine) return std::string();
  return currentFn->intent.text;
}

ThesisError Impl::withIntent(ThesisError e, size_t errorLine) const {
  const std::string text = quotedIntent(errorLine);
  if (text.empty()) return e;
  return e.withIntent(text, currentFn->intent.line)
      .withIntentSourceLine(currentFn->intent.sourceLine);
}

ThesisError Impl::err(DiagCode code, const std::string &msg, size_t line) const {
  return withIntent(
      ThesisError(msg).withCode(code).withFile(program.file).at(line, 1), line);
}

const std::vector<VariantDecl> &Impl::enumVariants(const std::string &enumName) const {
  static const std::vector<VariantDecl> kNone;
  const auto it = enumNames.find(enumName);
  if (it == enumNames.end()) return kNone;
  return program.decls[it->second].en.variants;
}

Ty Impl::resolve(const TypeRef &t) {
  typeKey(t);
  if (removedCollectionType(t.name) && !enumNames.count(t.name) && !genericEnums.count(t.name))
    throw err(DiagCode::UnknownType, "集合类型已删除：" + t.name, t.line).withHint("1.8只留下List、Map、Set");
  if (traits.count(t.name)) throw err(DiagCode::UnknownType, "dynamic trait objects are not supported: " + t.name, t.line);
  if (genericEnums.count(t.name)) {
    const size_t i = instantiate(t.name, t.args, true);
    return enumTypes.at(program.decls[i].en.name);
  }
  if (enumNames.count(t.name)) {
    if (!t.args.empty()) throw err(DiagCode::ArgTypeMismatch, "non-generic enum has type arguments", t.line);
    auto it = enumTypes.find(t.name);
    return it == enumTypes.end() ? Ty::variant(t.name, "") : it->second;
  }
  if (!t.args.empty() && (t.name == "Int" || t.name == "Float" || t.name == "Bool" || t.name == "Text" || t.name == "Unit" || t.name == "Path"))
    throw err(DiagCode::ArgTypeMismatch, "primitive type has type arguments", t.line);
  if (t.name == "Unit") return Ty(Ty::Unit);
  if (t.name == "Int") return Ty(Ty::Int);
  if (t.name == "Float") return Ty(Ty::Float);
  if (t.name == "Bool") return Ty(Ty::Bool);
  if (t.name == "Text") return Ty(Ty::Text);
  if (t.name == "Path") return Ty(Ty::Path);

  if (t.name == "Option") {
    if (t.args.size() != 1) throw err(DiagCode::ArgTypeMismatch, "Option 需要一个类型参数", t.line);
    return Ty::option(resolve(t.args[0]));
  }
  if (t.name == "Result") {
    if (t.args.size() != 2) {
      throw err(DiagCode::ResultArity, "Result 需要两个类型参数", t.line);
    }
    Ty ok = resolve(t.args[0]), error = resolve(t.args[1]);
    // 成功那一支可以是任何类型;失败那一支必须是具名类型(LANGUAGE.md §1.4)。
    // 运行期两支各有自己的位置,所以这里不再有「表示要相同」的限制。
    if (error.kind != Ty::Variant && error.kind != Ty::Payload) {
      throw err(DiagCode::ResultBranchMismatch,
                "Result 的错误类型必须是 enum，这里是 " + error.displayName(), t.line)
          .withHint("声明一个 enum 当错误类型；要带上原因就给变体加字段");
    }
    return Ty::result(std::move(ok), std::move(error));
  }
  if (t.name == "List") {
    if (t.args.size() != 1) {
      throw err(DiagCode::ListArity, "List 需要一个元素类型：List<Int>", t.line);
    }
    Ty value = Ty::list(resolve(t.args[0]));
    collectionInputs.emplace_back(value, t.line);
    validateCollectionType(*this, value, t.line, true);
    return value;
  }
  if (t.name == "Iterator") {
    if (t.args.size() != 1) throw err(DiagCode::ArgTypeMismatch, "Iterator requires one type argument", t.line);
    Ty value = resolve(t.args[0]);
    iteratorInputs.emplace_back(value, t.line);
    std::set<std::string> seen;
    if (!iteratorElementSafe(value, seen))
      throw err(DiagCode::ArgTypeMismatch, "Iterator cannot retain Unit or closure values", t.line);
    return Ty::collection("Iterator", {value});
  }
  if (Ty::isCollectionName(t.name)) {
    const size_t count = t.name == "Map" ? 2 : 1;
    if (t.args.size() != count)
      throw err(DiagCode::ArgTypeMismatch, t.name + " 类型参数数量错误", t.line);
    std::vector<Ty> args;
    for (const auto &a : t.args) {
      Ty value = resolve(a);
      if (t.name != "Map" && t.name != "Set" && value.kind != Ty::Int &&
          value.kind != Ty::Bool && value.kind != Ty::Text && value.kind != Ty::Path)
        throw err(DiagCode::ArgTypeMismatch, "这个集合目前仅支持 Int、Bool、Text", t.line);
      args.push_back(value);
    }
    if (t.name == "Map" || t.name == "Set") {
      collectionInputs.emplace_back(Ty::collection(t.name, args), t.line);
      requireCollectionKey(*this, args[0], t.line, t.name + ".key");
    }
    Ty value = Ty::collection(t.name, std::move(args));
    validateCollectionType(*this, value, t.line, true);
    return value;
  }
  if (t.name == "Fn") {
    // `Fn<A, B> -> R`:至少一个参数、必须有返回类型。零参数在语法上
    // 和「漏写」分不开,所以干脆要求写全。
    if (t.args.empty() || t.ret.empty()) {
      throw err(DiagCode::FnTypeArity, "Fn 类型要写全：Fn<参数类型…> -> 返回类型", t.line)
          .withHint("至少一个参数类型，并且 -> 后面写上返回类型");
    }
    std::vector<Ty> ps;
    for (const TypeRef &a : t.args) ps.push_back(resolve(a));
    return Ty::closure(std::move(ps), resolve(t.ret[0]));
  }
  throw err(DiagCode::UnknownType, "不认识的类型 " + t.name, t.line)
      .withHint("v0.4 的类型是 Unit / Int / Bool / Text / List<T> / Result<,> / Fn<…> -> … / 已声明的枚举名");
}

}  // namespace thesis::types_detail
