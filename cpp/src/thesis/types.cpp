#include "thesis/types.h"
#include "thesis/generics.h"
#include "thesis/iterators.h"
#include "thesis/parser.h"
#include <filesystem>
#include "thesis/collections.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "thesis/error.h"

namespace thesis {

namespace {

/// 同一个枚举的不同变体是相容的(声明 `-> S` 只知道枚举,不知道是哪个变体)。
bool sameEnum(const Ty &a, const Ty &b) {
  return a.kind == Ty::Variant && b.kind == Ty::Variant && a.enumName == b.enumName;
}

/// `a + b` 之类:两个分支的类型必须能共用一个表示。
std::optional<Ty> binaryResult(const std::string &op, const Ty &lt, const Ty &rt) {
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
  if (op == "==" || op == "!=") {
    if (lt.kind == Ty::Option || rt.kind == Ty::Option) return std::nullopt;
    // 这几种值的运行期表示是结构体或句柄,没有「按内容比」的实现:放过去只会
    // 在发射层变成一条非法的 icmp。结构相等是 ROADMAP.md 阶段 1 的事,在那之前明确拒绝。
    for (const Ty *t : {&lt, &rt}) {
      if (t->kind == Ty::List || t->kind == Ty::Closure || t->kind == Ty::Collection ||
          t->kind == Ty::Result) return std::nullopt;
    }
    if (lt == rt || sameEnum(lt, rt)) return Ty(Ty::Bool);
    return std::nullopt;
  }
  if (op == "and" || op == "or") {
    if (lt.kind == Ty::Bool && rt.kind == Ty::Bool) return Ty(Ty::Bool);
    return std::nullopt;
  }
  return std::nullopt;
}

using Scope = std::map<std::string, Ty>;

/// 循环的作用域环境:`break` / `continue` 要先知道「我在不在循环里」。
///
/// 为什么不是一个 int:报错时要说清**是哪一个** —— 只数层数的话,
/// 「不在循环里」和「在循环里但你没写对」在诊断上是一样的,而它们完全不是一件事。
struct LoopEnv {
  /// 当前所在的循环层数。0 表示不在任何循环里(T0447 的判据)。
  size_t depth = 0;
  /// 外层循环的**循环变量名**(`for i in …` 的 `i`)。
  ///
  /// 单独记一份是为了报错时说得准:循环变量不可赋值,但它既不是形参也不是
  /// 捕获值 —— `for` 每轮会把它重新绑定,写它是「想改这一轮的下标」,
  /// 那句话该给的提示和「形参不能改」完全不同。
  std::set<std::string> vars;
};

struct FnSig {
  std::vector<Ty> params;
  Ty ret;
};

/// 一个变体在声明里的形状:有没有字段、字段是什么类型。
/// 字段类型要在检查阶段就 resolve,因为 `when` 的穷尽性判断不跑发射。
struct VariantInfo {
  std::vector<Ty> fields;
  bool hasFields = false;
  /// 字段名,顺序和 `fields` 一样。字段投影 `x.name` 要靠它找下标 ——
  /// `Ty::fields` 只记类型,不记名字(类型相等就够了的地方不该背着名字)。
  std::vector<std::string> fieldNames;
};

/// `intent` 里有没有写到 `Enum.Variant` 这种分支全名。
///
/// 认得三种写法:
///   `Shape.Rect`、`shape.rect`(大小写不敏感)、以及模块别名 `m.Shape.Rect`。
/// 不认散文 ——「圆的」「方的」这种自然语言描述不在这一层的射程内。
///
/// 边界按标识符对齐:`Shape.Rectangle` 不算写了 `Rect`,`MyShape.Rect` 也不算
/// 写了 `Shape.Rect`。这两个边界是这条检查能不能被信任的全部 —— 宽一点就会
/// 误报(把别人的分支当成你的),窄一点就会漏报。
bool intentNamesVariant(const std::string &intent, const std::string &variant) {
  if (intent.empty() || variant.empty()) return false;
  const auto lower = [](std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  const std::string hay = lower(intent);
  const std::string needle = "." + lower(variant);
  // `.` 前面必须是「点后面的名字」:标识符字符。`1.rect` 或 `.rect` 也是点分支,
  // 但 `x.rect` 里 x 是一个变量名 —— 那不是枚举全名,不算提到分支。
  // 这条限制会让 `obj.rect` 不触发检查(宁可漏报,不要误报)。
  for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) {
    // 结尾:不能再接标识符字符,否则是 `RectX`。
    const size_t after = at + needle.size();
    if (after < hay.size() && (std::isalnum(static_cast<unsigned char>(hay[after])) || hay[after] == '_'))
      continue;
    // 前面:`Shape` 这一段必须是完整标识符。
    size_t begin = at;
    while (begin > 0 && (std::isalnum(static_cast<unsigned char>(hay[begin - 1])) || hay[begin - 1] == '_'))
      --begin;
    // 连枚举名一起看:`.rect` 前必须有名字,而且那个名字首字母大写才算「枚举名」。
    // thesis 的枚举名和变体名约定大写开头,而变量和字段小写 —— 靠这一条
    // 把 `shape.rect`(变量) 和 `Shape.Rect`(分支) 分开。
    if (begin == at) return false;
    // 大小写要看原始串:`hay` 已经全部小写,再在它上面判 `isupper` 永远是假,
    // 这条检查就永远不触发。`tolower` 对 ASCII 逐字符保长,下标与 `intent` 对齐。
    return std::isupper(static_cast<unsigned char>(intent[begin]));
  }
  return false;
}

struct Impl {
  Program &program;
  std::map<std::string, FnSig> fnSig;
  std::map<std::string, size_t> genericFns, genericEnums;
  std::map<std::string, size_t> instances;
  ConstraintCheck constraints;
  std::map<std::string, size_t> traits;
  std::map<std::pair<std::string, std::string>, std::map<std::string, std::string>> traitMethods;
  bool preparingTraits = false;
  std::vector<std::pair<TypeParameter, TypeRef>> traitObligations;
  void prepareTraits();
  void validateTraitCalls(FnDecl &function);
  void checkConstraint(const TypeParameter &parameter, const TypeRef &argument);
  std::map<std::string, Ty> enumTypes;
  size_t typeDepth = 0;
  std::vector<std::pair<Ty, size_t>> iteratorInputs;

  bool iteratorElementSafe(const Ty &t, std::set<std::string> &seen) {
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
  bool containsIterator(const Ty &t, std::set<std::string> &seen) {
    if (t.kind == Ty::Collection && t.enumName == "Iterator") return true;
    if ((t.kind == Ty::List || t.kind == Ty::Option) && t.element && containsIterator(*t.element, seen)) return true;
    if (t.kind == Ty::Result && ((t.ok && containsIterator(*t.ok, seen)) || (t.err && containsIterator(*t.err, seen)))) return true;
    if ((t.kind == Ty::Variant || t.kind == Ty::Payload) && seen.insert(t.enumName).second)
      for (const auto &v : variantInfo) if (v.first.first == t.enumName)
        for (const auto &f : v.second.fields) if (containsIterator(f, seen)) return true;
    return false;
  }
  void requireIteratorOutput(const Ty &t, size_t line) {
    std::set<std::string> seen;
    if (containsIterator(t, seen))
      throw err(DiagCode::ArgTypeMismatch, "Iterator output is unsupported; use collect/next/match", line);
  }
  TypeRef typeRef(const Ty &t);
  size_t instantiate(const std::string &name, const std::vector<TypeRef> &args, bool isEnum);
  void bind(const TypeRef &pattern, const Ty &actual, TypeBindings &bindings,
            const std::vector<TypeParameter> &params);
  void registerFn(size_t index);
  void registerEnum(size_t index);
  Variants variants;
  std::map<std::string, size_t> enumNames;
  std::map<std::pair<std::string, std::string>, VariantInfo> variantInfo;
  bool requireExhaustive = false;
  /// 当前函数里**可以**被赋值的名字。只有 `let` 建立的名字在这里;
  /// 形参和闭包捕获的值不在 —— 见 T0427。
  ///
  /// 放在 Impl 上是因为 `infer` 处理 `Assign` 时要查它,而 `infer` 是逐层递归的:
  /// 作用域是逐层传参的,而「哪些名字可写」在整个函数里是常量。
  std::set<std::string> assignable;
  /// 当前函数里**用 `const` 声明过**的名字。它和 `assignable` 不互补:
  /// 既不在 `assignable` 也不在这里的,是形参和捕获值。
  ///
  /// 分成两个集合是因为「不能赋值」有两种不同的原因,而读者需要知道是哪种 ——
  /// 报 `T0409` 才知道自己写的是 `const`;报 `T0427` 才知道那是形参。
  std::set<std::string> consts;
  /// 文件顶层的 `const`:名字 → 类型。整份文件可见,包括每条分支和每个 example。
  /// 与函数体里的 `const` 不共用 `assignable` —— 本地的 `assignable` 每个函数清空一次。
  std::map<std::string, Ty> globals;
  /// 现在正处在第几层循环里。`break` / `continue` 要靠它判断位置(T0447)。
  /// 循环体在 `checkLoopBody` 里进出时加减,所以它是「当前」而不是「曾经」。
  LoopEnv loopEnv;

  Impl(Program &p, bool exhaustive) : program(p), requireExhaustive(exhaustive) {}

  /// 现在正在推的是哪个函数。诊断要引用 `intent`,而 `intent` 挂在**函数**上,
  /// 不在表达式上 —— 所以这个指针是整个函数体体检期间不变的常量,
  /// 由 `implCheckFn` 进出时设好、退出时还原(闭包/嵌套推推断会重入)。
  /// 为 nullptr 时只能拿到**当前声明**的 intent,拿不到就说拿不到。
  const FnDecl *currentFn = nullptr;

  /// 当前函数写下的 `intent` 原文。没有、为空、或处在 `intent` 自己那一行
  /// (比如「intent 写得太短」这类诊断)时返回空串 —— 不引用自己当前在说的那句话。
  std::string quotedIntent(size_t errorLine) const {
    if (currentFn == nullptr || !currentFn->hasIntent) return std::string();
    if (currentFn->intent.text.empty()) return std::string();
    if (errorLine != 0 && currentFn->intent.line == errorLine) return std::string();
    return currentFn->intent.text;
  }

  /// 把 `intent` 挂进一条诊断。挂不上就原样返回 —— 渲染层会看码表开关,
  /// 所以不需要「这条码支不支持」的判断。
  ThesisError withIntent(ThesisError e, size_t errorLine) const {
    const std::string text = quotedIntent(errorLine);
    if (text.empty()) return e;
    return e.withIntent(text, currentFn->intent.line)
        .withIntentSourceLine(currentFn->intent.sourceLine);
  }

  ThesisError err(DiagCode code, const std::string &msg, size_t line) const {
    return withIntent(
        ThesisError(msg).withCode(code).withFile(program.file).at(line, 1), line);
  }

  /// 一个枚举声明了哪些变体,按声明顺序。`match` 的穷尽性判断要用它 ——
  /// 「漏了哪几支」这句诊断必须能点名,所以不能只返回个数。
  const std::vector<VariantDecl> &enumVariants(const std::string &enumName) const {
    static const std::vector<VariantDecl> kNone;
    const auto it = enumNames.find(enumName);
    if (it == enumNames.end()) return kNone;
    return program.decls[it->second].en.variants;
  }

  /// 把类型注解翻译成 Ty,能认得已声明的枚举名。
  ///
  /// 规范身份用枚举**名字**而不是下标:声明 `-> S` 和写法 `S.A` 必须能对上。
  Ty resolve(const TypeRef &t) {
    typeKey(t);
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
    if (!t.args.empty() && (t.name == "Int" || t.name == "Bool" || t.name == "Text" || t.name == "Unit" || t.name == "Path"))
      throw err(DiagCode::ArgTypeMismatch, "primitive type has type arguments", t.line);
    if (t.name == "Unit") return Ty(Ty::Unit);
    if (t.name == "Int") return Ty(Ty::Int);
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
      return Ty::list(resolve(t.args[0]));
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
        if (value.kind != Ty::Int && value.kind != Ty::Bool && value.kind != Ty::Text && value.kind != Ty::Path)

          throw err(DiagCode::ArgTypeMismatch, "集合目前仅支持 Int、Bool、Text", t.line);
        args.push_back(value);
      }
      return Ty::collection(t.name, std::move(args));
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

  void checkFn(FnDecl &f);
  /// 推断一个表达式,结果写进节点的 `ty`,同时返回给调用方。
  Ty infer(Expr &e, const Scope &scope);
};

#include "thesis/generics_impl.inc"

void Impl::checkConstraint(const TypeParameter &parameter, const TypeRef &argument) {
  if (preparingTraits) { traitObligations.emplace_back(parameter, argument); return; }
  for (const auto &constraint : parameter.constraints) {
    if (!traits.count(constraint.name) || !constraint.args.empty() || !constraint.ret.empty())
      throw err(DiagCode::UnknownType, "unknown trait constraint: " + constraint.name, constraint.line);
    if (!traitMethods.count({constraint.name, typeKey(argument)}))
      throw err(DiagCode::ArgTypeMismatch, "unsatisfied trait constraint: " + constraint.name + " for " + formatType(argument), constraint.line);
  }
}

void Impl::prepareTraits() {
  preparingTraits = true;
  for (const auto &entry : traits) {
    const auto &trait = program.decls[entry.second].tr;
    std::set<std::string> names;
    for (const auto &method : trait.methods) {
      if (!names.insert(method.name).second) throw err(DiagCode::DuplicateName, "duplicate trait method: " + method.name, method.line);
      if (method.params.empty() || typeKey(method.params[0].ty) != typeKey(TypeRef{"Self"}))
        throw err(DiagCode::ArgTypeMismatch, "trait method requires first parameter self: Self", method.line);
      for (const auto &p : method.params) if (p.hasDefault)
        throw err(DiagCode::ArgTypeMismatch, "trait method defaults are not supported", p.line);
      std::function<void(const TypeRef &)> validate = [&](const TypeRef &t) {
        typeKey(t);
        if (t.name == "Self") {
          if (!t.args.empty() || !t.ret.empty()) throw err(DiagCode::ArgTypeMismatch, "Self cannot take type arguments", t.line);
          return;
        }
        std::function<bool(const TypeRef &)> containsSelf = [&](const TypeRef &v) {
          if (v.name == "Self") return true;
          for (const auto &a : v.args) if (containsSelf(a)) return true;
          for (const auto &r : v.ret) if (containsSelf(r)) return true;
          return false;
        };
        if (!containsSelf(t)) { resolve(t); return; }
        if (t.name == "List" || t.name == "Option" || t.name == "Iterator") {
          if (t.args.size() != 1 || !t.ret.empty()) throw err(DiagCode::ArgTypeMismatch, "trait signature type arity mismatch", t.line);
        } else if (t.name == "Result") {
          if (t.args.size() != 2 || !t.ret.empty()) throw err(DiagCode::ArgTypeMismatch, "trait signature type arity mismatch", t.line);
        } else if (t.name == "Fn") {
          if (t.ret.size() != 1) throw err(DiagCode::ArgTypeMismatch, "trait signature type arity mismatch", t.line);
        } else if (genericEnums.count(t.name)) {
          if (program.decls[genericEnums.at(t.name)].en.typeParams.size() != t.args.size())
            throw err(DiagCode::ArgTypeMismatch, "trait signature type arity mismatch", t.line);
        } else throw err(DiagCode::UnknownType, "unknown trait signature type: " + t.name, t.line);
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
      throw err(DiagCode::UnknownType, "impl requires a non-generic trait: " + im.trait.name, im.line);
    const TypeRef target = typeRef(resolve(im.target));
    if (target.name == "Unit") throw err(DiagCode::ArgTypeMismatch, "Unit cannot implement a receiver trait", im.line);
    const auto key = std::make_pair(im.trait.name, typeKey(target));
    if (traitMethods.count(key)) throw err(DiagCode::DuplicateName, "duplicate or overlapping trait impl: " + im.trait.name, im.line);
    auto &methods = traitMethods[key];
    const auto &trait = program.decls[traits.at(im.trait.name)].tr;
    const TypeBindings binding{{"Self", target}};
    std::set<std::string> provided;
    for (auto &method : im.methods) {
      if (!provided.insert(method.name).second) throw err(DiagCode::DuplicateName, "duplicate impl method: " + method.name, method.line);
      const FnDecl *signature = nullptr;
      for (const auto &candidate : trait.methods) if (candidate.name == method.name) signature = &candidate;
      if (!signature) throw err(DiagCode::UnknownFunction, "unknown impl method: " + method.name, method.line);
      if (!method.typeParams.empty() || !method.hasRet || method.params.size() != signature->params.size())
        throw err(DiagCode::ArgTypeMismatch, "trait method signature mismatch: " + method.name, method.line);
      if (resolve(method.ret) != resolve(substituteType(signature->ret, binding)))
        throw err(DiagCode::ArgTypeMismatch, "trait method return type mismatch: " + method.name, method.line);
      for (size_t p = 0; p < method.params.size(); ++p)
        if (method.params[p].hasDefault || resolve(method.params[p].ty) != resolve(substituteType(signature->params[p].ty, binding)))
          throw err(DiagCode::ArgTypeMismatch, "trait method parameter type mismatch: " + method.name, method.line);
      const auto &identity = trait.canonicalIdentity.empty() ? im.trait.name : trait.canonicalIdentity;
      const std::string symbol = "$trait$" + specializationName(identity + "." + method.name, {typeIdentity(program, target)});
      methods[method.name] = symbol;
      bool exists = false;
      for (const auto &f : program.decls) if (f.kind == Decl::Fn && f.fn.name == symbol) exists = true;
      if (!exists) {
        Decl f; f.fn = method; f.fn.sourceName = method.name; f.fn.name = symbol;
        f.fn.examples.clear();
        program.decls.push_back(std::move(f));
      }
      for (auto &example : method.examples) {
        example.call.callee().text = symbol;
        example.call.callee().sourceText = method.name;
      }
    }
    for (const auto &method : trait.methods) if (!methods.count(method.name))
      throw err(DiagCode::UnknownFunction, "missing trait method: " + method.name, im.line);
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
      throw err(DiagCode::ArgTypeMismatch, "dependent method requires trait bound: " + p.name + ": " + trait, line);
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
      const auto result = visit(e.childAt(0), inner);
      if (!result) return std::nullopt;
      signature.ret.push_back(*result);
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
                inner[arm.binders[j]] = substituteType(v.params[j].ty, bindings);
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
    if (e.kind == ExprKind::Proj && !children.empty() && children[0]) {
      const auto &source = *children[0];
      const auto en = genericEnums.count(source.name) ? genericEnums.at(source.name) :
          (enumNames.count(source.name) ? enumNames.at(source.name) : program.decls.size());
      if (en < program.decls.size()) {
        const auto &declaration = program.decls[en].en;
        TypeBindings bindings;
        for (size_t i = 0; i < declaration.typeParams.size() && i < source.args.size(); ++i)
          bindings[declaration.typeParams[i].name] = source.args[i];
        for (const auto &v : declaration.variants) for (const auto &p : v.params)
          if (p.name == e.text) return substituteType(p.ty, bindings);
      }
    }
    if (e.kind != ExprKind::Call) return std::nullopt;
    const auto &callee = e.callee();
    if (callee.kind == ExprKind::Field && callee.childAt(0).kind == ExprKind::Ident) {
      const auto &base = callee.childAt(0);
      const auto found = traits.find(base.text);
      if (found != traits.end() && !scope.count(base.text)) {
        const FnDecl *signature = nullptr;
        for (const auto &m : program.decls[found->second].tr.methods) if (m.name == callee.text) signature = &m;
        if (!signature) throw err(DiagCode::UnknownFunction, "unknown trait method: " + callee.text, e.line);
        if (e.argCount() != signature->params.size())
          throw err(DiagCode::WrongArgCount, "trait method argument count mismatch: " + callee.text, e.line);
        if (!children[1]) return std::nullopt;
        requireBound(*children[1], found->first, e.line);
        return substituteType(signature->ret, TypeBindings{{"Self", *children[1]}});
      }
      if (base.text == "Option" && !enumNames.count(base.text) && callee.text == "Some" &&
          e.argCount() == 1 && children[1]) return TypeRef{"Option", {*children[1]}};
      if (!scope.count(base.text) && (genericEnums.count(base.text) || enumNames.count(base.text)))
        return children[0];
    }
    if (callee.kind == ExprKind::Closure && children[0] && children[0]->ret.size() == 1)
      return children[0]->ret[0];
    if (callee.kind != ExprKind::Ident) return std::nullopt;
    const auto local = scope.find(callee.text);
    if (local != scope.end())
      return local->second.name == "Fn" && local->second.ret.size() == 1 ? MaybeType{local->second.ret[0]} : MaybeType{};
    const FnDecl *signature = nullptr;
    for (const auto &d : program.decls) if (d.kind == Decl::Fn && d.fn.name == callee.text) { signature = &d.fn; break; }
    if (signature) {
      TypeBindings bindings;
      for (size_t i = 0; i < callee.typeArgs.size() && i < signature->typeParams.size(); ++i)
        bindings[signature->typeParams[i].name] = callee.typeArgs[i];
      for (size_t i = 0; i < e.argCount() && i < signature->params.size(); ++i)
        if (children[i + 1]) bindSymbolic(signature->params[i].ty, *children[i + 1], bindings, signature->typeParams);
      for (const auto &p : signature->typeParams) if (bindings.count(p.name))
        for (const auto &c : p.constraints) requireBound(bindings.at(p.name), c.name, e.line);
      if (!signature->hasRet) return TypeRef{"Unit"};
      const auto result = substituteType(signature->ret, bindings);
      validateType(result, e.line);
      return result;
    }
    if (e.argCount() && children[1]) {
      if (callee.text == "Some") return TypeRef{"Option", {*children[1]}};
      if (callee.text == "iter" && children[1]->args.size() == 1) return TypeRef{"Iterator", {children[1]->args[0]}};
    }
    if ((callee.text == "list_append" && e.argCount() == 2) ||
        (callee.text == "list_get" && e.argCount() == 3)) {
      MaybeType element;
      if (children[1] && children[1]->name == "List" && children[1]->args.size() == 1)
        element = children[1]->args[0];
      mergeResult(element, children.back());
      if (callee.text == "list_get") return element;
      if (element) return TypeRef{"List", {*element}};
    }
    // Text 操作:返回值与实参无关,所以只固定形状,不看 children。
    if (callee.text == "text_len" && e.argCount() == 1) return TypeRef{"Int"};
    if (callee.text == "text_slice" && e.argCount() == 3) return TypeRef{"Text"};
    if (callee.text == "text_contains" && e.argCount() == 2) return TypeRef{"Bool"};
    if (callee.text == "text_from_int" && e.argCount() == 1) return TypeRef{"Text"};
    if (callee.text == "text_to_int" && e.argCount() == 2) return TypeRef{"Int"};
    if (const auto *builtin = collectionBuiltin(callee.text)) {
      if (e.argCount() != static_cast<size_t>(builtin->argc)) return std::nullopt;
      if (builtin->action == 'n' || builtin->action == 'e') {
        TypeRef collection{builtin->type};
        for (size_t i = 1; i < children.size(); ++i) {
          if (!children[i]) return std::nullopt;
          collection.args.push_back(*children[i]);
        }
        return collection;
      }
      if (builtin->action == 'r') {
        MaybeType value;
        if (children[1] && children[1]->name == builtin->type && !children[1]->args.empty())
          value = children[1]->args.back();
        mergeResult(value, children.back());
        return value;
      }
      return TypeRef{builtin->action == 'w' ? "Unit" : builtin->op == 2 ? "Int" : "Bool"};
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

/// `Ok(3)` 推断出来是 Result<Int, Int>,但它要能喂给 Result<Int, E>。
/// 规矩:两边的「标签 + 值」分别相容就算相容 —— 半成品只在一侧有空位。
///
/// 还要认「错位」的一种形状:`Err(Enum.V)` 的标签写在成功位、值写在失败位
/// (语言里没有 `Ok`/`Err` 关键字,它们只是两个构造器名字),所以两个方向都比一次。
static bool resultCompatible(const Ty &a, const Ty &b) {
  if (a == b) return true;
  if ((a.kind == Ty::Option && b.kind == Ty::Option) || (a.kind == Ty::List && b.kind == Ty::List))
    return a.elementUnknown || b.elementUnknown || resultCompatible(*a.element, *b.element);
  if (a.kind == Ty::Closure && b.kind == Ty::Closure) {
    if (a.params.size() != b.params.size() || !a.ret || !b.ret) return false;
    for (size_t i = 0; i < a.params.size(); ++i)
      if (!resultCompatible(a.params[i], b.params[i])) return false;
    return resultCompatible(*a.ret, *b.ret);
  }
  if (a.kind == Ty::Collection && b.kind == Ty::Collection && a.enumName == "Iterator" && b.enumName == "Iterator") {
    if (a.fields.size() != b.fields.size()) return false;
    for (size_t i = 0; i < a.fields.size(); ++i)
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

/* ---------- 函数 ---------- */

/// 推断一个表达式并**把类型写回节点**(`e.ty` / `e.hasTy`)。
/// 声明在这里而不是 §2 的开头:下面推 prelude 时要用它,而它的定义在更下面。
Ty implInfer(Impl &impl, Expr &e, const Scope &scope, const Ty *expected = nullptr);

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
  if (e.ty.kind == Ty::List && target.kind == Ty::List && target.element && e.kind == ExprKind::List) {
    if (!resultCompatible(e.ty, target)) throw impl.err(DiagCode::ArgTypeMismatch, "列表元素类型不相容", e.line);
    for (Expr &child : e.children) contextualize(impl, child, *target.element);
    e.ty = target;
  }
  if (e.kind == ExprKind::When)
    for (size_t i = 0; i < e.whenArms.size(); ++i) contextualize(impl, e.childAt(2*i+1), target);
  if (e.kind == ExprKind::Match)
    for (size_t i = 0; i < e.matchArms.size(); ++i) contextualize(impl, e.childAt(i+1), target);
  if ((e.kind == ExprKind::When || e.kind == ExprKind::Match) && resultCompatible(e.ty, target)) e.ty = target;
}

void requireKnown(Impl &impl, const Expr &e) {
  if (e.hasTy && e.ty.kind == Ty::Option && e.ty.elementUnknown)
    throw impl.err(DiagCode::UnknownType, "无法推导 None 的 Option 元素类型", e.line);
  // 半成品的 Result 没有运行期表示:`let r = Ok(1)` 不知道失败那一支是什么。
  if (e.hasTy && e.ty.isPlaceholderResult())
    throw impl.err(DiagCode::UnknownType, "只写了 Result 的一支，另一支的类型推不出来", e.line)
        .withHint("给它一个类型注解，例如 let r: Result<Int, MyError> = Ok(1)");
  for (const Expr &child : e.children) requireKnown(impl, child);
}

/// 一串语句的类型检查。`topLevel` 区分**函数体**和**循环体**,这不是细节:
///
/// - 函数体那一层,`let` 建立的名字活到函数结束,并且可以被后面的行改写 ——
///   这是既有语义(见 `INTEPRETER.md` 的「一张表」读法)。
/// - 循环体那一层,名字是**这一轮的**:出了循环就读不到,也不该读得到。
///
/// 两层共用同一个函数,是因为除了作用域边界之外,规则完全一样 ——
/// 两套代码只会让「循环体里能不能写 X」变成要读两遍才知道的事。
void checkStmts(Impl &impl, std::vector<Stmt> &stmts, Scope &scope, LoopEnv &env,
                bool topLevel);

/// 一条语句。返回「这条语句之后同一层还能不能继续执行」——
/// `break` / `continue` 之后的那一行是走不到的,但**不报错**:
/// 它和 `when` 的分支一样是「这一支已经结束了」,而语言没有 unreachable 诊断码,
/// 硬造一个只会让读者去删一段本来表达意图的代码。
void checkStmt(Impl &impl, Stmt &s, Scope &scope, LoopEnv &env, bool topLevel);

/// 循环体:新建一层作用域再交给 `checkStmts`。
void checkLoopBody(Impl &impl, Expr &block, Scope &scope, LoopEnv &env);

void checkStmts(Impl &impl, std::vector<Stmt> &stmts, Scope &scope, LoopEnv &env,
                bool topLevel) {
  for (Stmt &s : stmts) checkStmt(impl, s, scope, env, topLevel);
}

void checkStmt(Impl &impl, Stmt &s, Scope &scope, LoopEnv &env, bool topLevel) {
  if (s.isBinding()) {
    if (scope.count(s.name)) {
      throw impl.err(DiagCode::DuplicateName,
                     "局部名字 " + s.name + " 和同作用域里已有的名字重复", s.line)
          .withHint("改一个名字:形参、let 和 const 在同一个作用域里共用一张名字表");
    }
    const Ty annotation = s.hasAnno ? impl.resolve(s.anno) : Ty();
    const Ty vt = implInfer(impl, s.expr, scope, s.hasAnno ? &annotation : nullptr);
    requireKnown(impl, s.expr);
    if (vt.isUnit()) {
      throw impl.err(DiagCode::LetValueIsUnit,
                     (s.kind == Stmt::Const ? "const " : "let ") + s.name +
                         " 的初值没有类型（Unit），绑不住",
                     s.line)
          .withHint("绑一个有值的表达式，比如一个数字、一段文本或者一次调用");
    }
    // 注解是写给读者的,不是权威 —— 但写错了要报,而且要说清写的是什么。
    if (s.hasAnno) {
      const Ty at = impl.resolve(s.anno);
      if (!resultCompatible(vt, at)) {
        throw impl.err(DiagCode::AssignTypeMismatch,
                       s.name + " 的注解是 " + at.displayName() + "，初值却是 " +
                           vt.displayName(),
                       s.line)
            .withHint("注解可以不写；写了就要和推断出来的类型一致");
      }
    }
    scope[s.name] = vt;
    // 只有**函数体那一层**的 `let` 进全局可写集合:循环体里的名字出了那一层
    // 就没了,把它加进去会让后面的语句以为自己能改一个不存在的变量。
    if (topLevel) {
      if (s.kind == Stmt::Let) {
        impl.assignable.insert(s.name);
      } else {
        // 记下来是为了在 `Assign` 那里区分两种「不能赋值」:写了 `const`(T0429),
        // 还是形参/捕获值(T0427)。两个集合都不在 = 后者。
        impl.consts.insert(s.name);
      }
    } else if (s.kind == Stmt::Let) {
      // 循环体里的 `let` 只在这一层可写。用一个内层的集合做判断:
      // 直接并进 `impl.assignable` 会污染循环之后的作用域。
      impl.assignable.insert(s.name);
      impl.consts.erase(s.name);  // 内层 `let` 遮蔽外层 `const`
    } else {
      impl.assignable.erase(s.name);  // 内层 `const` 遮蔽外层 `let`
      impl.consts.insert(s.name);
    }
    return;
  }

  if (s.isLoop()) {
    // 循环节点自己走 `implInfer`(条件类型、范围类型都在那里判),
    // 体是 Block,由那边递归下来。
    impl.infer(s.expr, scope);
    return;
  }

  // 语句:赋值,或者 `break` / `continue`。判完就得是 Unit 的语义,所以这里推一次并验形状。
  if (isTerminatorExpr(s.expr.kind)) {
    // 「在不在循环里」只有这里知道 —— `implInfer` 拿不到 `env`。
    // 报错时点明是哪个词,因为这两个词的下一步动作完全不同。
    if (env.depth == 0) {
      const bool isBreak = s.expr.kind == ExprKind::Break;
      throw impl.err(DiagCode::BreakOutsideLoop,
                     isBreak ? "break 不在循环里" : "continue 不在循环里", s.line)
          .withHint("把它挪进 while / for 的循环体；break 只跳出最近的一层");
    }
    implInfer(impl, s.expr, scope);
    return;
  }
  implInfer(impl, s.expr, scope);
  if (s.expr.kind != ExprKind::Assign && s.expr.kind != ExprKind::Bind &&
      !(s.expr.kind == ExprKind::Call && s.expr.ty.isUnit())) {
    throw impl.err(DiagCode::ExprNotAStatement,
                   "这一行算出来的值没人用，只有赋值能单独成行", s.line)
        .withHint("要保存这个值就用 let 起个名字");
  }
}

void checkLoopBody(Impl &impl, Expr &block, Scope &scope, LoopEnv &env) {
  // 一层新的作用域:循环体里的 `let` 出了这一层就消失。
  Scope inner = scope;
  // 可写集合也按层保存/恢复 —— 和 `Scope` 一样是「这一层的事」。
  const std::set<std::string> outerAssignable = impl.assignable;
  const std::set<std::string> outerConsts = impl.consts;
  env.depth += 1;
  for (Expr &item : block.children) {
    Stmt s;
    s.line = item.line;
    // 块里的绑定走 `Bind` 节点:它是「从这一行起才有这个名字」,
    // 而不是「改一个已经存在的名字」。两种 kind 在类型层要分别处理
    // (`Bind` 建表、`Assign` 查表),所以这里还原成绑定语句再交下去。
    if (item.kind == ExprKind::Bind) {
      s.kind = item.boolValue ? Stmt::Const : Stmt::Let;
      s.name = item.text;
      s.expr = std::move(item.childAt(0));
      checkStmt(impl, s, inner, env, /*topLevel=*/false);
      // 判完把形状还原回去,发射层还要按 `Bind` 认这条语句。
      item.childAt(0) = std::move(s.expr);
      // 绑定自己的类型留在节点上 —— 发射层靠它给这个名字开栈槽。
      auto it = inner.find(s.name);
      if (it != inner.end()) {
        item.ty = it->second;
        item.hasTy = true;
      }
      continue;
    }
    s.expr = std::move(item);
    // 体里的每一项要么是循环(自带 Stmt::Loop 的形状),要么是普通语句。
    s.kind = isLoopExpr(s.expr.kind) ? Stmt::Loop : Stmt::Plain;
    // `Assign` 在类型层已经能自己判「这个名字可不可写」,所以这里统一按 Plain 走。
    checkStmt(impl, s, inner, env, /*topLevel=*/false);
    item = std::move(s.expr);
  }
  env.depth -= 1;
  impl.assignable = outerAssignable;
  impl.consts = outerConsts;
}

/// `Result` 的分支穷尽性:when 分支要么同时给出 Ok 和 Err,要么以 otherwise 收尾。
///
/// 只在 `check` 那条路径上开。理由:现有样例把 `Result` 当「整数或错误编号」写,
/// 打开会把它们判红;而 `test` / `run` 走的是同一套推断,不能因为检查而拒绝能跑的程序。
///
/// `match` 上线之后这条规矩还在:它管的是**函数体的分支表**有没有给 Result 的
/// 两边留出路。而 `match` 自己已经强制穷尽(T0431),所以只要分支体里出现过
/// `match`,这里就认它已经处理过两侧 —— 两个检查不要互相要求对方写一遍。
void checkResultExhaustive(Impl &impl, const FnDecl &f, const Ty &ret) {
  if (ret.kind != Ty::Result) return;
  // 以 otherwise 收尾就认为「其余情况都归到那一支」——这是语言给的兜底出口。
  const bool hasOtherwise =
      !f.clauses.empty() && f.clauses.back().kind == Clause::Otherwise;
  if (hasOtherwise) return;
  bool sawOk = false;
  bool sawErr = false;
  for (const Clause &c : f.clauses) {
    if (c.kind != Clause::When) continue;
    bool isOk = false;
    if (resultTagOf(c.body, isOk)) (isOk ? sawOk : sawErr) = true;
  }
  // 有 when 分支、但只写了 Ok 那一边:失败没有出路,报出来。
  // 一条 otherwise 都没有的分支链在规则检查阶段就已经被拒了,轮不到这里。
  if (sawErr || !sawOk) return;
  throw impl.err(DiagCode::MissingResultBranch,
                 "函数 " + f.name + " 返回 " + ret.displayName() + "，但 when 分支没有同时处理 Ok 和 Err",
                 f.line)
      .withHint("补一条 otherwise，或者把缺的那一支写成 Ok(...) / Err(...)");
}

/* ---------- 函数 ---------- */

void implCheckFn(Impl &impl, FnDecl &f) {
  // 整个函数体体检期间 ``currentFn`` 指向这个函数:诊断要能引它写下的 `intent`。
  // RAII 还原而不是手动两行 —— 中途 throw 是常态(每条诊断都是一次 throw),
  // 手动还原一定会漏一处,而漏了不会有症状,只会把别的函数的 intent 引错。
  struct FnScope {
    Impl &impl;
    const FnDecl *saved;
    FnScope(Impl &i, const FnDecl &fn) : impl(i), saved(i.currentFn) { impl.currentFn = &fn; }
    ~FnScope() { impl.currentFn = saved; }
  } fnScope(impl, f);

  const Ty ret = impl.fnSig.count(f.name) ? impl.fnSig[f.name].ret : Ty(Ty::Unit);
  // 参数作用域。先铺顶层常量,再让形参和局部覆盖 —— 这就是「内层优先」:
  // 同一个名字,近的那个赢。不靠控制流判断,只看缩进深度。
  Scope scope = impl.globals;
  for (Param &p : f.params) scope[p.name] = impl.resolve(p.ty);
  // 默认值也要推断:发射时在调用点补默认值,得知道它是什么类型。
  Scope defaultScope = impl.globals;
  for (Param &p : f.params) {
    const Ty parameterType = impl.resolve(p.ty);
    if (p.hasDefault) {
      const Ty expected = parameterType;
      const Ty actual = implInfer(impl, p.defaultExpr, defaultScope, &expected);
      if (!resultCompatible(actual, expected)) throw impl.err(DiagCode::ArgTypeMismatch, "默认参数类型不相容", p.line);
      requireKnown(impl, p.defaultExpr);
    }
    defaultScope[p.name] = parameterType;
  }

  // example 的期望值(右边)也要推
  for (Example &ex : f.examples) {
    implInfer(impl, ex.expected, scope, ret.kind == Ty::Option ? &ret : nullptr);
    impl.infer(ex.call, scope);
    impl.requireIteratorOutput(ex.call.ty, ex.call.line);
  }

  // 分支之前的语句,按书写顺序推 —— `let` / `const` / 循环 / 赋值走同一轮,
  // 因为后面的行看得见前面的名字,而反过来不行。
  //
  // `assignable` 只装 `let` 建立的名字:形参是调用者给的,捕获值是闭包创建时
  // 拍下的快照,`const` 是「不会变」的承诺 —— 三类都不该被本地代码改写
  // (形参见 T0427,`const` 见 T0409)。
  //
  // 循环体里的名字**不**并进这两个集合:它们是那一层的局部量,
  // 出了循环就不该再被改写(编译器也访问不到)。
  impl.assignable.clear();
  impl.consts.clear();
  LoopEnv env;
  checkStmts(impl, f.prelude, scope, env, /*topLevel=*/true);

  // 分支:每条 body 的类型必须和返回类型一致
  for (Clause &c : f.clauses) {
    if (c.kind == Clause::When) {
      const Ty ct = impl.infer(c.cond, scope);
      requireKnown(impl, c.cond);
      if (ct.kind != Ty::Bool) {
        throw impl.err(DiagCode::GuardNotBool,
                       "when 的条件必须是 Bool，这里是 " + ct.displayName(), c.line);
      }
    }
    const Ty bt = implInfer(impl, c.body, scope, &ret);
    requireKnown(impl, c.body);
    if (!resultCompatible(bt, ret)) {
      throw impl.err(DiagCode::ReturnTypeMismatch,
                     f.name + " 声明返回 " + ret.displayName() + "，但这里给出 " +
                         bt.displayName(),
                     c.line);
    }
  }

  if (impl.requireExhaustive) checkResultExhaustive(impl, f, ret);
}

void Impl::checkFn(FnDecl &f) { implCheckFn(*this, f); }

/* ---------- 表达式 ---------- */

Ty implInfer(Impl &impl, Expr &e, const Scope &scope, const Ty *expected) {  Ty result(Ty::Unit);
  switch (e.kind) {
    case ExprKind::Int:
      result = Ty(Ty::Int);
      break;
    case ExprKind::Text:
      result = Ty(Ty::Text);
      break;
    case ExprKind::Bool:
      result = Ty(Ty::Bool);
      break;
    case ExprKind::Unit:
      result = Ty(Ty::Unit);
      break;
    case ExprKind::Break:
    case ExprKind::Continue:
      // 这两个只在循环体里合法,而「在不在循环里」要问调用链上的 `LoopEnv`。
      // `implInfer` 拿不到它 —— 所以位置检查落在 `checkStmt` 那一层(那里有 env),
      // 这里只负责给出类型:它们不产生值。
      result = Ty(Ty::Unit);
      break;
    case ExprKind::Block: {
      // 一个 Block 出现在值的位置,说明上层忘了处理它。类型层仍然走一遍,
      // 让里面的错误照样报出来,而不是被一个空壳吞掉。
      for (Expr &c : e.children) implInfer(impl, c, scope);
      result = Ty(Ty::Unit);
      break;
    }
    case ExprKind::Bind: {
      // 绑定不产生值(它的作用是给名字一个类型)。正常路径是 `checkLoopBody`,
      // 那里已经带着可写性建过表了;走到这里是防御性的兜底。
      result = Ty(Ty::Unit);
      break;
    }
    case ExprKind::While: {
      // `children[0]` 是条件,`children[1]` 是体(Block)。
      const Ty ct = implInfer(impl, e.childAt(0), scope);
      if (ct.kind != Ty::Bool) {
        throw impl.err(DiagCode::LoopCondNotBool,
                       "while 的条件是 " + ct.displayName() + "，不是 Bool", e.line)
            .withHint("写成比较，例如 while n > 0；数字不做真值");
      }
      // 循环体是**另一层作用域**:里面的 `let` 和循环变量出了循环就不存在。
      // 所以要一份可写的副本 —— `checkLoopBody` 往里加名字,
      // 而 `implInfer` 拿到的 `scope` 是调用方那一层的快照,不能改。
      Scope loopScope = scope;
      checkLoopBody(impl, e.childAt(1), loopScope, impl.loopEnv);
      // 循环是语句:它不产生值。
      result = Ty(Ty::Unit);
      break;
    }
    case ExprKind::For: {
      const std::string &name = e.text;
      const Ty sourceTy = implInfer(impl, e.childAt(0), scope);
      Ty itemTy;
      if (e.boolValue) {
        if (sourceTy.kind != Ty::List || sourceTy.elementUnknown || !sourceTy.element) {
          throw impl.err(DiagCode::ArgTypeMismatch, "for 遍历需要元素类型已知的 List", e.line)
              .withHint("写成 for item in [1, 2]");
        }
        itemTy = *sourceTy.element;
      } else {
        const Ty toTy = implInfer(impl, e.childAt(1), scope);
        if (sourceTy.kind != Ty::Int) {
          throw impl.err(DiagCode::LoopRangeNotInt,
                         "for 的起点是 " + sourceTy.displayName() + "，不是 Int", e.line)
              .withHint("两端都写成 Int，例如 for i in 0..n");
        }
        if (toTy.kind != Ty::Int) {
          throw impl.err(DiagCode::LoopRangeNotInt,
                         "for 的终点是 " + toTy.displayName() + "，不是 Int", e.line)
              .withHint("两端都写成 Int，例如 for i in 0..n");
        }
        itemTy = Ty(Ty::Int);
      }
      Scope bodyScope = scope;
      if (bodyScope.count(name)) {
        throw impl.err(DiagCode::DuplicateName,
                       "for 的循环变量 " + name + " 和外层已有的名字重复", e.line)
            .withHint("改一个名字：循环变量只在这一层可见");
      }
      bodyScope[name] = itemTy;
      const bool wasVar = impl.loopEnv.vars.count(name) != 0;
      impl.loopEnv.vars.insert(name);
      checkLoopBody(impl, e.childAt(2), bodyScope, impl.loopEnv);
      if (!wasVar) impl.loopEnv.vars.erase(name);
      result = Ty(Ty::Unit);
      break;
    }
    case ExprKind::List: {
      // 元素类型由**第一个元素**定下来,后面的必须和它相容。
      // 空列表 `[]` 没有第一个元素,所以它的类型带着 `elementUnknown` 出发,
      // 等着上下文(签名、let 注解、另一侧的分支)把它补上。
      if (e.children.empty()) {
        result = Ty::emptyList();
        break;
      }
      const Ty *itemExpected = expected && expected->kind == Ty::List ? expected->element.get() : nullptr;
      Ty elem = implInfer(impl, e.childAt(0), scope, itemExpected);
      if (elem.isUnit()) {
        throw impl.err(DiagCode::ListElementMismatch,
                       "列表的第一个元素是 " + elem.displayName() + "（没有值），不能作为元素类型",
                       e.line)
            .withHint("Unit 表示「什么也没有」，一串「什么也没有」不能当值用");
      }
      for (size_t i = 1; i < e.children.size(); ++i) {
        const Ty at = implInfer(impl, e.childAt(i), scope, itemExpected);
        // 先出现的那一个说了算 —— 但只在不矛盾的时候。空列表元素
        // (`[[], [1]]`)会让元素类型从「?"变成具体的,这时候要往前走一步。
        if (!resultCompatible(at, elem)) {
          throw impl.err(DiagCode::ListElementMismatch,
                         "列表的第 1 个元素是 " + elem.displayName() + "，第 " +
                             std::to_string(i + 1) + " 个是 " + at.displayName(),
                         e.childAt(i).line)
              .withHint("列表里所有元素要同一个类型；混合的东西请收进一个带字段的枚举");
        }
        if (auto merged = mergeBranches(elem, at)) elem = *merged;
      }
      result = Ty::list(elem);
      for (Expr &child : e.children) contextualize(impl, child, elem);
      break;
    }
    case ExprKind::Template: {
      // 插值只接受能变成文本的值。不做隐式 toString:枚举该打名字还是打编号
      // 是一个语义选择,把它藏在字符串拼接里等于替读者做了这个选择。
      for (Expr &child : e.children) {
        const Ty t = implInfer(impl, child, scope);
        if (t.kind != Ty::Text) {
          throw impl.err(DiagCode::InterpNotText,
                         "插值里这个值是 " + t.displayName() + "，拼不进文本", child.line)
              .withHint("插值里只放 Text；数字要先用 let 转成文本，或者整段都写成字符串");
        }
      }
      result = Ty(Ty::Text);
      break;
    }
    case ExprKind::Proj: {
      const Ty base = implInfer(impl, e.childAt(0), scope);
      if (base.kind != Ty::Payload) {
        throw impl.err(DiagCode::ProjNotStruct,
                       base.displayName() + " 没有字段 " + e.text + " 可以取", e.line)
            .withHint("字段投影只对带字段的变体有效；拆开变体请用 match");
      }
      const auto it = impl.variantInfo.find({base.enumName, base.variantName});
      if (it == impl.variantInfo.end()) {
        throw impl.err(DiagCode::ProjNotStruct,
                       base.displayName() + " 没有字段 " + e.text, e.line);
      }
      const std::vector<Ty> &fields = it->second.fields;
      const std::vector<std::string> &names = it->second.fieldNames;
      size_t idx = fields.size();
      for (size_t i = 0; i < names.size(); ++i) {
        if (names[i] == e.text) {
          idx = i;
          break;
        }
      }
      if (idx == fields.size()) {
        throw impl.err(DiagCode::ProjNotStruct,
                       base.displayName() + " 没有字段 " + e.text, e.line)
            .withHint("检查字段名的拼写；字段名就是变体声明里括号内的名字");
      }
      // 字段的下标记在 `intValue` 上,发射时直接用 —— 免得到时候再查一遍名字表。
      e.intValue = static_cast<long long>(idx);
      result = fields[idx];
      break;
    }
    case ExprKind::Ident: {
      auto it = scope.find(e.text);
      if (it != scope.end()) {
        result = it->second;
        break;
      }
      if ((e.text == "none" || e.text == "None") && !impl.fnSig.count(e.text)) {
        e.resultTag = -2;
        result = Ty::none();
        break;
      }
      auto fn = impl.fnSig.find(e.text);
      if (fn != impl.fnSig.end()) {
        throw impl.err(DiagCode::IdentIsFunction,
                       e.text + " 是一个函数（返回 " + fn->second.ret.displayName() +
                           "），v0 不支持把函数当值用",
                       e.line);
      }
      throw impl.err(DiagCode::UnknownName, "没有定义的名字 " + e.text, e.line);
    }
    case ExprKind::Closure: {
      // 闭包体里的作用域 = 外层作用域 + 自己的参数。参数先压上去,重名就报 ——
      // 闭包的参数遮蔽外层名字会让「这个 a 是哪个 a」变成要看嵌套深度才知道的事,
      // 和 `let` 不许重名是同一条理由。
      Scope inner = scope;
      std::vector<Ty> ps;
      for (const ParamLite &p : e.closureParams) {
        if (scope.count(p.name)) {
          throw impl.err(DiagCode::DuplicateName,
                         "闭包的参数 " + p.name + " 和外层已有的名字重复", p.line)
              .withHint("改一个名字：闭包里的参数和外面的 let、形参是两套作用域，但这里要求不重名");
        }
        Ty pt = impl.resolve(p.ty);
        ps.push_back(pt);
        inner[p.name] = std::move(pt);
      }
      const Ty *bodyExpected = expected && expected->kind == Ty::Closure ? expected->ret.get() : nullptr;
      Ty body = implInfer(impl, e.childAt(0), inner, bodyExpected);
      // 捕获 = 体里用到的、外层有而参数里没有的名字(以及不是函数名)。
      // 发射时要按这份清单建环境结构体,所以现在就得算出来。
      std::vector<std::string> caps;
      e.captureTypes.clear();
      for (const auto &kv : inner) {
        bool isParam = false;
        for (const ParamLite &p : e.closureParams) {
          if (p.name == kv.first) {
            isParam = true;
            break;
          }
        }
        if (!isParam && scope.count(kv.first)) {
          caps.push_back(kv.first);
          e.captureTypes.push_back(kv.second);
        }
      }
      e.captures = std::move(caps);
      result = Ty::closure(std::move(ps), body);
      break;
    }
    case ExprKind::Assign: {
      // 赋值只改一个**已经存在的** `let` 绑定。三条规矩,每一条都对应一种
      // 「读者会误以为自己在做什么」的情况:
      auto it = scope.find(e.text);
      if (it == scope.end()) {
        if (impl.fnSig.count(e.text)) {
          throw impl.err(DiagCode::AssignToUndefined,
                         "不能给函数 " + e.text + " 赋值", e.line)
              .withHint("函数名不是变量；要保存一个值请用 let");
        }
        throw impl.err(DiagCode::AssignToUndefined,
                       "没有定义的名字 " + e.text + "，不能给它赋值", e.line)
            .withHint("检查拼写；要新建一个变量请用 let");
      }
      // 形参不是变量,它是调用者传进来的值;`const` 是「不会变」的承诺。
      // 两者都不可赋值,但原因不同,所以分开报:
      //   - `const` 报了 T0409,读者才知道自己写的是 const 而不是 let;
      //   - 其余(形参、捕获值)报 T0427。
      if (impl.assignable.find(e.text) == impl.assignable.end()) {
        if (impl.consts.count(e.text)) {
          throw impl.err(DiagCode::ConstAssigned,
                         "不能给 const 常量 " + e.text + " 赋值", e.line)
              .withHint("真的需要可变就用 let；需要新值就再起一个 const（换名字）");
        }
        // 循环变量和形参都不能赋值,但读者要做的下一步不同:`i` 是 `for`
        // 每轮绑好的下标,改它改不到循环本身。
        if (impl.loopEnv.vars.count(e.text)) {
          throw impl.err(DiagCode::AssignImmutable,
                         "不能给循环变量 " + e.text + " 赋值", e.line)
              .withHint("要跟着变就另起一个 let 下标：在体里 let j = i，改 j");
        }
        throw impl.err(DiagCode::AssignImmutable,
                       "不能给 " + e.text + " 赋值：它是形参或者闭包捕获的值", e.line)
            .withHint("先用 let 拷一份到本地名字，再改那个名字");
      }
      const Ty vt = implInfer(impl, e.childAt(0), scope, &it->second);
      if (!resultCompatible(vt, it->second)) {
        throw impl.err(DiagCode::AssignTypeMismatch,
                       e.text + " 的类型是 " + it->second.displayName() + "，赋给它的是 " +
                           vt.displayName(),
                       e.line)
            .withHint("赋一个同类型的值；要换类型就用一个新的 let");
      }
      // 赋值的值是 Unit:它是一句话,不是一个结果。
      result = Ty(Ty::Unit);
      break;
    }
    case ExprKind::Unary: {
      const Ty t = implInfer(impl, e.childAt(0), scope);
      if (e.text == "-" && t.kind == Ty::Int) {
        result = Ty(Ty::Int);
      } else if (e.text == "not" && t.kind == Ty::Bool) {
        result = Ty(Ty::Bool);
      } else {
        throw impl.err(DiagCode::UnaryNotApplicable,
                       e.text + " 不能用在 " + t.displayName() + " 上", e.line);
      }
      break;
    }
    case ExprKind::Binary: {
      const Ty lt = implInfer(impl, e.childAt(0), scope);
      const Ty rt = implInfer(impl, e.childAt(1), scope);
      std::optional<Ty> merged = binaryResult(e.text, lt, rt);
      if (!merged.has_value()) {
        throw impl.err(DiagCode::BinaryNotApplicable,
                       e.text + " 不能用在 " + lt.displayName() + " 和 " + rt.displayName() +
                           " 之间",
                       e.line);
      }
      result = *merged;
      break;
    }
    case ExprKind::Call: {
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
        break;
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
        break;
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
          break;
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
        break;
      }
      if (callee.kind != ExprKind::Ident) {
        throw impl.err(DiagCode::CallMustBeNamed,
                       "只能直接调用函数名，或者作用域里的一个闭包值", e.line);
      }
      const std::string name = callee.text;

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
        break;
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
        break;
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
          if (input.kind == Ty::Collection && element.kind != Ty::Int && element.kind != Ty::Bool && element.kind != Ty::Text)
            throw impl.err(DiagCode::ArgTypeMismatch, "iter collection ABI supports only Int/Bool/Text", e.line);
          TypeRef iterator; iterator.name = "Iterator"; iterator.args.push_back(impl.typeRef(element));
          result = impl.resolve(iterator);
        }
        break;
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
          break;
        }
        if (list.kind != Ty::List)
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 需要 List", e.line);
        if (name == "len") { result = Ty(Ty::Int); break; }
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
        break;
      }
      if (const auto *builtin = collectionBuiltin(name)) {
        if (argc != static_cast<size_t>(builtin->argc))
          throw impl.err(DiagCode::WrongArgCount, name + " 参数数量错误", e.line);
        std::vector<Ty> args;
        for (size_t i = 0; i < argc; ++i) args.push_back(implInfer(impl, e.argAt(i), scope));
        if (builtin->action == 'n' || builtin->action == 'e') {
          for (const auto &a : args)
            if (a.kind != Ty::Int && a.kind != Ty::Bool && a.kind != Ty::Text)
              throw impl.err(DiagCode::ArgTypeMismatch, "集合目前仅支持 Int、Bool、Text", e.line);
          result = Ty::collection(builtin->type, args);
          break;
        }
        const Ty &collection = args[0];
        if (collection.kind != Ty::Collection || collection.enumName != builtin->type)
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 需要 " + builtin->type, e.line);
        auto require = [&](size_t i, const Ty &expected) {
          if (args[i] != expected)
            throw impl.err(DiagCode::ArgTypeMismatch, name + " 参数类型不匹配", e.line);
        };
        const Ty &key = collection.fields[0];
        const Ty &value = collection.fields.back();
        if (builtin->action == 'r') {
          if (builtin->argc == 3) require(1, builtin->kind == 0 ? key : Ty(Ty::Int));
          require(argc - 1, value);
          result = value;
        } else {
          require(1, key);
          if (argc == 3) require(2, builtin->kind == 0 ? value : key);
          result = builtin->action == 'w' ? Ty(Ty::Unit) : Ty(builtin->op == 2 ? Ty::Int : Ty::Bool);
        }
        break;
      }
      if (name == "println") {
        for (size_t i = 0; i < argc; ++i)
          impl.requireIteratorOutput(implInfer(impl, e.argAt(i), scope), e.line);
        result = Ty(Ty::Unit);
        break;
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
        break;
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
      break;
    }
    case ExprKind::Field: {
      Expr &target = e.childAt(0);
      if (target.kind == ExprKind::Ident && impl.genericEnums.count(target.text)) {
        auto args = target.typeArgs.empty() ? e.typeArgs : target.typeArgs;
        if (args.empty() && expected && !expected->enumName.empty()) {
          const auto &en = impl.program.decls.at(impl.enumNames.at(expected->enumName)).en;
          if (en.genericOrigin == target.text) args = en.typeArgs;
        }
        const auto index = impl.instantiate(target.text, args, true);
        if (target.sourceText.empty()) target.sourceText = target.text;
        target.text = impl.program.decls[index].en.name;
        // Keep explicit arguments for source/example rendering.
      }
      if (target.kind != ExprKind::Ident) {
        throw impl.err(DiagCode::VariantPathExpected, "只有 枚举.变体 这种写法合法", e.line);
      }
      const std::string &enumName = target.text;
      if (enumName == "Option" && e.text == "None" && !impl.enumNames.count(enumName)) {
        e.resultTag = -2;
        result = Ty::none();
        break;
      }
      if (!impl.enumNames.count(enumName)) {
        throw impl.err(DiagCode::UnknownTypeName, "没有定义的类型名 " + enumName, e.line);
      }
      if (!impl.variants.contains(enumName, e.text)) {
        throw impl.err(DiagCode::UnknownVariant, enumName + " 没有变体 " + e.text, e.line);
      }
      const auto it = impl.variantInfo.find({enumName, e.text});
      if (it != impl.variantInfo.end() && it->second.hasFields) {
        throw impl.err(DiagCode::VariantNeedsArgs,
                       enumName + "." + e.text + " 有 " +
                           std::to_string(it->second.fields.size()) + " 个字段，得写成调用",
                       e.line)
            .withHint("写成 " + enumName + "." + e.text + "(字段…)");
      }
      // 没有字段的变体:它就是一个编号,和 `-> E` 里的 Variant 是同一种类型。
      result = Ty::variant(enumName, e.text);
      break;
    }
    case ExprKind::When: {
      // 表达式位置的 `when`:每个分支产出一个值,所有分支的值必须相容,
      // 而且必须以 `otherwise` 收尾(T0439)。最后一条 `otherwise` 是兜底,
      // 所以「这个值可能什么都没匹配上」这件事根本不存在 —— 这正是
      // 它和函数体的分支表(允许没有 otherwise)的区别。
      if (e.whenArms.empty() || !e.whenArms.back().isOtherwise) {
        throw impl.err(DiagCode::IfWithoutElse,
                       "when 表达式没有 otherwise，可能一个分支都匹配不上", e.line)
            .withHint("补一条 otherwise → 值；或者改用函数体的 when/otherwise 分支表");
      }
      Ty merged = Ty(Ty::Unit);
      bool first = true;
      for (size_t i = 0; i < e.whenArms.size(); ++i) {
        const Expr::WhenArm &arm = e.whenArms[i];
        Expr &condExpr = e.children[2 * i];
        Expr &bodyExpr = e.children[2 * i + 1];
        if (!arm.isOtherwise) {
          const Ty ct = implInfer(impl, condExpr, scope);
          if (ct.kind != Ty::Bool) {
            throw impl.err(DiagCode::WhenNotBool,
                           "when 的条件是 " + ct.displayName() + "，不是 Bool", arm.line);
          }
        }
        const Ty bt = implInfer(impl, bodyExpr, scope, expected);
        if (first) {
          merged = bt;
          first = false;
          continue;
        }
        std::optional<Ty> ok = mergeBranches(merged, bt);
        if (!ok.has_value()) {
          throw impl.err(DiagCode::BranchTypeMismatch,
                         "when 的分支类型不一致：" + merged.displayName() + " 和 " +
                             bt.displayName(),
                         bodyExpr.line)
              .withHint("所有分支要产出同一种类型的值");
        }
        merged = *ok;
      }
      result = merged;
      for (size_t i = 0; i < e.whenArms.size(); ++i) contextualize(impl, e.childAt(2*i+1), result);
      break;
    }
    case ExprKind::Match: {
      const Ty subjTy = implInfer(impl, e.childAt(0), scope);
      if (subjTy.kind != Ty::Variant && subjTy.kind != Ty::Payload && subjTy.kind != Ty::Option &&
          subjTy.kind != Ty::Result) {
        throw impl.err(DiagCode::MatchNotEnum,
                       "match 的值是 " + subjTy.displayName() + "，不是枚举", e.line)
            .withHint("match 用来拆开枚举变体；比较标量请用 when x == 1 → …");
      }
      // `Result` 和 `Option` 一样是内建的两支枚举:`Result.Ok(v)` / `Result.Err(e)`。
      // 这是 `Result` 唯一的出口 —— 语言没有 `?`,失败怎么传是表里写出来的一支。
      const bool isResult = subjTy.kind == Ty::Result;
      if (isResult && subjTy.isPlaceholderResult()) {
        throw impl.err(DiagCode::MatchNotEnum, "这个 Result 的两支类型还没定下来，没法拆", e.line)
            .withHint("先把它绑给一个带注解的 let，或者匹配一个声明了返回类型的调用");
      }
      const bool option = subjTy.kind == Ty::Option;
      const bool builtin = option || isResult;
      const std::string enumName = option ? "Option" : isResult ? "Result" : subjTy.enumName;
      if (option && subjTy.elementUnknown) throw impl.err(DiagCode::UnknownType, "无法推导 None 的元素类型", e.line);
      auto variantFields = [&](const std::string &name) {
        if (option) return name == "Some" ? std::vector<Ty>{*subjTy.element} : std::vector<Ty>{};
        if (isResult) return std::vector<Ty>{name == "Ok" ? *subjTy.ok : *subjTy.err};
        auto it = impl.variantInfo.find({enumName, name});
        return it == impl.variantInfo.end() ? std::vector<Ty>{} : it->second.fields;
      };
      auto builtinVariant = [&](const std::string &name) {
        return option ? (name == "Some" || name == "None") : (name == "Ok" || name == "Err");
      };

      // 分支的合法性:变体属于这个枚举、字段个数对得上、没有重复分支。
      std::set<std::string> seen;
      bool hasOtherwise = false;
      std::vector<const MatchArm *> ordered;
      for (MatchArm &arm : e.matchArms) {
        if (!builtin && !arm.isOtherwise && impl.enumNames.count(enumName)) {
          const auto &en = impl.program.decls.at(impl.enumNames.at(enumName)).en;
          if (arm.enumName == en.genericOrigin) arm.enumName = enumName;
        }
        if (arm.isOtherwise) {
          hasOtherwise = true;
          continue;
        }
        if (arm.enumName != enumName) {
          throw impl.err(DiagCode::MatchVariantMismatch,
                         "分支写的是 " + arm.enumName + "." + arm.variant + "，而被匹配的值是 " +
                             enumName,
                         arm.line)
              .withHint("分支左边的枚举名要和被匹配的值的类型一致");
        }
        if (builtin ? !builtinVariant(arm.variant) : !impl.variants.contains(enumName, arm.variant)) {
          throw impl.err(DiagCode::UnknownVariant, enumName + " 没有变体 " + arm.variant,
                         arm.line);
        }
        if (!seen.insert(arm.variant).second) {
          throw impl.err(DiagCode::MatchRepeatedVariant,
                         enumName + "." + arm.variant + " 在 match 里出现了两次", arm.line)
              .withHint("第二条永远走不到；删掉它，或者把两条的意图合并");
        }
        const size_t want = variantFields(arm.variant).size();
        if (arm.binders.size() != want) {
          throw impl.err(DiagCode::MatchBinderArity,
                         enumName + "." + arm.variant + " 有 " + std::to_string(want) +
                             " 个字段，这里绑定了 " + std::to_string(arm.binders.size()) + " 个",
                         arm.line)
              .withHint("按变体声明里的字段个数写绑定；不想用的那一位写 _");
        }
        ordered.push_back(&arm);
      }

      // `intent` 里点到、`match` 却没写的那几支。
      //
      // 这里只做一个**可判定**的推论:intent 里如果写明了某个分支的全名
      // (`Shape.Rect`),而 match 没写它,那就是「没实现自己写下的意图」。
      // 不做中文分词、不做语义猜测 —— 自然语言那部分是设计里画的目标
      // (见 design-rulings.md §5),一条正则不该假装做到了;而「点名的分支
      // 漏了」这种话被驳回时,能指着那个词说清楚为什么。
      // `otherwise` 不豁免这条检查:一只 `otherwise` 正好能把「intent 说有三种
      // 形状、代码只写了两种」整个盖住 —— 穷尽性那张表被填平了,意图的窟窿还在。
      if (!builtin && !impl.quotedIntent(e.line).empty()) {
        std::string unhandled;
        for (const VariantDecl &v : impl.enumVariants(enumName)) {
          if (seen.count(v.name)) continue;
          if (!intentNamesVariant(impl.quotedIntent(e.line), v.name)) continue;
          if (!unhandled.empty()) unhandled += "、";
          unhandled += enumName + "." + v.name;
        }
        if (!unhandled.empty()) {
          throw impl.err(DiagCode::IntentContradiction,
                         "intent 提到了 " + unhandled + "，但 match 里没有这一支", e.line)
              .withHint("补上这些分支，或者把 intent 改写成代码真正覆盖的范围");
        }
      }

      // 穷尽性:要么每一支都写,要么以 otherwise 收尾。
      if (!hasOtherwise) {
        std::string missing;
        std::vector<VariantDecl> variants = option ? std::vector<VariantDecl>{{"Some"}, {"None"}}
            : isResult ? std::vector<VariantDecl>{{"Ok"}, {"Err"}} : impl.enumVariants(enumName);
        for (const VariantDecl &v : variants) {
          if (seen.count(v.name)) continue;
          if (!missing.empty()) missing += "、";
          missing += enumName + "." + v.name;
        }
        if (!missing.empty()) {
          throw impl.err(DiagCode::MatchNotExhaustive,
                         "match 漏了 " + missing + "，而且没有 otherwise", e.line)
              .withHint("补上缺的变体，或者在最后写一条 otherwise → …");
        }
      }

      // 分支体的类型。绑定名只在它自己那一条分支里可见。
      Ty merged = Ty(Ty::Unit);
      bool first = true;
      for (size_t ai = 0; ai < e.matchArms.size(); ++ai) {
        const MatchArm &arm = e.matchArms[ai];
        Expr &bodyExpr = e.children[1 + ai];
        Scope inner = scope;
        if (!arm.isOtherwise) {
          const auto fields = variantFields(arm.variant);
          if (!fields.empty()) {
            for (size_t i = 0; i < arm.binders.size(); ++i) {
              // `_` 是「这一位我不要」的写法:不建立任何名字,
              // 否则 `_` 会互相覆盖,而它本来就不该有身份。
              if (arm.binders[i] == "_") continue;
              if (inner.count(arm.binders[i])) {
                throw impl.err(DiagCode::DuplicateName,
                               "match 绑定的名字 " + arm.binders[i] + " 和外层已有的名字重复",
                               arm.line)
                    .withHint("改一个名字：分支里的绑定和外面的 let、形参要求不重名");
              }
              inner[arm.binders[i]] = fields[i];
            }
          }
        }
        const Ty bt = implInfer(impl, bodyExpr, inner, expected);
        if (first) {
          merged = bt;
          first = false;
          continue;
        }
        std::optional<Ty> ok = mergeBranches(merged, bt);
        if (!ok.has_value()) {
          throw impl.err(DiagCode::BranchTypeMismatch,
                         "match 的分支类型不一致：" + merged.displayName() + " 和 " +
                             bt.displayName(),
                         bodyExpr.line)
              .withHint("所有分支要产出同一种类型的值");
        }
        merged = *ok;
      }
      result = merged;
      for (size_t i = 0; i < e.matchArms.size(); ++i) contextualize(impl, e.childAt(i+1), result);
      break;
    }
  }
  e.ty = result;
  e.hasTy = true;
  if (expected) contextualize(impl, e, *expected);
  return e.ty;
}

Ty Impl::infer(Expr &e, const Scope &scope) { return implInfer(*this, e, scope); }

}  // namespace

/* ---------- 变体编号 ---------- */

Variants Variants::fromProgram(const Program &program) {
  Variants v;
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Enum) continue;
    for (const VariantDecl &var : d.en.variants) v.intern(d.en.name, var.name);
  }
  return v;
}

std::optional<long long> Variants::indexOf(const std::string &enumName,
                                          const std::string &variant) const {
  auto it = index_.find(Key{enumName, variant});
  if (it == index_.end()) return std::nullopt;
  return it->second;
}

bool Variants::contains(const std::string &enumName, const std::string &variant) const {
  return index_.count(Key{enumName, variant}) > 0;
}

long long Variants::intern(const std::string &enumName, const std::string &variant) {
  Key key{enumName, variant};
  auto it = index_.find(key);
  if (it != index_.end()) return it->second;
  const long long n = static_cast<long long>(order_.size());
  order_.push_back(key);
  index_.insert({key, n});
  return n;
}

/* ---------- 合并与相容 ---------- */

std::optional<Ty> thesis::mergeResultBranches(const Ty &a, const Ty &b) {
  if (a == b) return a;
  const bool aInt = a.kind == Ty::Int, bInt = b.kind == Ty::Int;
  const bool aVar = a.kind == Ty::Variant, bVar = b.kind == Ty::Variant;
  const bool aBool = a.kind == Ty::Bool, bBool = b.kind == Ty::Bool;
  // 变体和 Bool 都能放进 Int 的表示里;Text 和数字不行(指针和整数混在一起
  // 就是把类型系统骗过去),所以明确报错,而不是悄悄按 ptr 处理。
  if ((aInt && bVar) || (aVar && bInt)) return Ty(Ty::Int);
  if ((aInt && bBool) || (aBool && bInt)) return Ty(Ty::Int);
  if (aVar && bVar) return Ty(Ty::Int);
  return std::nullopt;
}

bool thesis::tyMatches(const Ty &a, const Ty &b) {
  if (a == b) return true;
  if (a.kind == Ty::Variant && b.kind == Ty::Variant) return a.enumName == b.enumName;
  if (a.kind == Ty::Payload && b.kind == Ty::Payload) {
    return a.enumName == b.enumName && a.variantName == b.variantName;
  }
  // 声明 `-> R` 只知道枚举,不知道是哪个变体 —— 带字段的变体也算这个枚举的一支。
  if (a.kind == Ty::Variant && b.kind == Ty::Payload) {
    return !a.enumName.empty() && a.enumName == b.enumName;
  }
  if (a.kind == Ty::Payload && b.kind == Ty::Variant) {
    return !b.enumName.empty() && a.enumName == b.enumName;
  }
  return false;
}

bool thesis::resultTagOf(const Expr &e, bool &isOk) {
  if (e.kind != ExprKind::Call || e.resultTag == 0) return false;
  isOk = e.resultTag > 0;
  return true;
}

/// 推断入口。顺序有讲究:枚举编号 → 变体形状 → 函数签名 → 函数体,
/// 因为后面的每一步都会引用前面那一步建好的表。
Typed thesis::inferTypes(Program &program, bool requireExhaustive, const ConstraintCheck &constraints) {
  bool installed = false;
  for (const auto &d : program.decls)
    if (d.kind == Decl::Fn && d.fn.canonicalIdentity == "thesis.iterator.next") installed = true;
  bool needed = false;
  std::function<void(const Expr &)> usesIterator = [&](const Expr &e) {
    if (e.kind == ExprKind::Call && e.callee().kind == ExprKind::Ident) {
      const auto &name = e.callee().text;
      if (name == "next" || name == "collect" || name == "map" || name == "filter" || name == "fold" ||
          name.rfind("$iterator$", 0) == 0) needed = true;
    }
    for (const auto &c : e.children) usesIterator(c);
  };
  const auto usesFunction = [&](const FnDecl &f) {
    for (const auto &p : f.params) if (p.hasDefault) usesIterator(p.defaultExpr);
    for (const auto &ex : f.examples) { usesIterator(ex.call); usesIterator(ex.expected); }
    for (const auto &s : f.prelude) usesIterator(s.expr);
    for (const auto &c : f.clauses) { usesIterator(c.cond); usesIterator(c.body); }
  };
  for (const auto &d : program.decls) {
    if (d.kind == Decl::Const) usesIterator(d.co.value);
    if (d.kind == Decl::Fn) usesFunction(d.fn);
    if (d.kind == Decl::Implementation)
      for (const auto &method : d.implementation.methods) usesFunction(method);
  }
  if (needed && !installed) {
    auto library = parse(iteratorLibrary(), "<iterator>");
    std::map<std::string, std::string> names;
    for (const auto &d : library.decls) {
      names[d.fn.name] = d.fn.name;
      for (const auto &existing : program.decls)
        if (existing.name() == d.fn.name) names[d.fn.name] = "$iterator$" + d.fn.name;
    }
    std::function<void(Expr &)> rename = [&](Expr &e) {
      if (e.kind == ExprKind::Call && e.callee().kind == ExprKind::Ident) {
        auto it = names.find(e.callee().text);
        if (it != names.end()) e.callee().text = it->second;
      }
      for (auto &child : e.children) rename(child);
    };
    std::function<void(Expr &)> bindLibrary = [&](Expr &e) {
      if (e.kind == ExprKind::Ident && e.text.rfind("$iterator$", 0) == 0)
        e.text = names.at(e.text.substr(10));
      for (auto &child : e.children) bindLibrary(child);
    };
    const auto bindFunction = [&](FnDecl &f) {
      for (auto &p : f.params) if (p.hasDefault) bindLibrary(p.defaultExpr);
      for (auto &ex : f.examples) { bindLibrary(ex.call); bindLibrary(ex.expected); }
      for (auto &s : f.prelude) bindLibrary(s.expr);
      for (auto &c : f.clauses) { bindLibrary(c.cond); bindLibrary(c.body); }
    };
    for (auto &d : program.decls) {
      if (d.kind == Decl::Const) bindLibrary(d.co.value);
      if (d.kind == Decl::Fn) bindFunction(d.fn);
      if (d.kind == Decl::Implementation)
        for (auto &f : d.implementation.methods) bindFunction(f);
    }
    for (auto &d : library.decls) {
      d.fn.canonicalIdentity = "thesis.iterator." + d.fn.name;
      d.fn.name = names.at(d.fn.name);
      for (auto &s : d.fn.prelude) rename(s.expr);
      for (auto &c : d.fn.clauses) { rename(c.cond); rename(c.body); }
      program.decls.push_back(std::move(d));
    }
  }
  Impl impl(program, requireExhaustive);
  impl.constraints = [&](const TypeParameter &p, const TypeRef &a) {
    // Existing hook-only constraints remain supported; declared traits are always enforced.
    TypeParameter declared{p.name, {}};
    for (const auto &c : p.constraints)
      if (!constraints || impl.traits.count(c.name)) declared.constraints.push_back(c);
    impl.checkConstraint(declared, a);
    if (constraints) constraints(p, a);
  };
  for (size_t i = 0; i < program.decls.size(); ++i)
    if (program.decls[i].kind == Decl::Trait) impl.traits[program.decls[i].tr.name] = i;
  Typed typed;
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const auto &d = program.decls[i];
    if (d.kind == Decl::Fn && !d.fn.typeParams.empty()) impl.genericFns[d.fn.name] = i;
    if (d.kind == Decl::Enum && !d.en.typeParams.empty()) impl.genericEnums[d.en.name] = i;

  }

  // 1. 先收集枚举变体编号,表达式里可能会引用
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const Decl &d = program.decls[i];
    if (d.kind != Decl::Enum) continue;
    if (!d.en.typeParams.empty()) continue;
    impl.enumNames.insert({d.en.name, i});
    impl.enumTypes[d.en.name] = Ty::variant(d.en.name, "");
    for (const VariantDecl &v : d.en.variants) impl.variants.intern(d.en.name, v.name);
  }

  // Restore the existing engine's cache from concrete declaration metadata.
  // Revalidate constraints in this pass, including instances whose calls have
  // already been rewritten to concrete symbols by an earlier inference.
  impl.preparingTraits = true;
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const auto &d = program.decls[i];
    const bool isEnum = d.kind == Decl::Enum;
    if (!isEnum && d.kind != Decl::Fn) continue;
    const auto &origin = isEnum ? d.en.genericOrigin : d.fn.genericOrigin;
    if (origin.empty()) continue;
    const auto &source = program.decls[(isEnum ? impl.genericEnums : impl.genericFns).at(origin)];
    const auto &identity = isEnum ? source.en.canonicalIdentity : source.fn.canonicalIdentity;
    const auto &args = isEnum ? d.en.typeArgs : d.fn.typeArgs;
    std::vector<TypeRef> identities;
    for (const auto &a : args) identities.push_back(typeIdentity(program, a));
    const auto symbol = specializationName(identity.empty() ? origin : identity, identities);
    if (impl.instances.size() >= 128) throw ThesisError("generic instantiation limit exceeded").withCode(DiagCode::ResourceLimit);
    if (!impl.instances.emplace(symbol, i).second) throw ThesisError("duplicate generic specialization").withCode(DiagCode::TypeArgMismatch);
    checkTypeConstraints(isEnum ? source.en.typeParams : source.fn.typeParams, args, impl.constraints);
  }
  impl.prepareTraits();

  // 2. 枚举变体的形状(带不带字段、字段什么类型)要在检查前就位。
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Enum || !d.en.typeParams.empty()) continue;
    for (const VariantDecl &v : d.en.variants) {
      VariantInfo info;
      info.hasFields = !v.params.empty();
      for (const Param &p : v.params) {
        info.fields.push_back(impl.resolve(p.ty));
        info.fieldNames.push_back(p.name);
      }
      impl.variantInfo.insert({{d.en.name, v.name}, info});
    }
  }

  // 函数签名:按名字索引,顺手记住它在 decls 里的位置。
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const Decl &d = program.decls[i];
    if (d.kind != Decl::Fn) continue;
    const FnDecl &f = d.fn;
    if (!f.typeParams.empty()) continue;
    FnSig sig;
    sig.ret = f.hasRet ? impl.resolve(f.ret) : Ty(Ty::Unit);
    for (const Param &p : f.params) sig.params.push_back(impl.resolve(p.ty));
    impl.fnSig.insert({f.name, sig});
    typed.fnRet.insert({i, sig.ret});
    typed.fnParams.insert({i, sig.params});
  }

  // 3.5 顶层 `const`:按声明顺序推,后面的常量看得见前面的。
  //
  // 为什么不是两轮(先声明后推断):`const a = b` 写在 `const b = 1` 前面就不该看得见 `b`。
  // 「声明顺序就是求值顺序」和 `let` 完全一致,也让「读第 N 行时有哪些名字」这个问题
  // 有一个只看文本的答案。
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Const) continue;
    const ConstDecl &c = d.co;
    if (impl.globals.count(c.name) || impl.fnSig.count(c.name) || impl.enumNames.count(c.name)) {
      throw impl.err(DiagCode::DuplicateName,
                     "顶层名字 " + c.name + " 和文件里已有的名字重复", c.line)
          .withHint("改一个名字:函数、枚举和顶层常量共用一张顶层名字表");
    }
    // 初值能看见**前面已经声明过的**顶层常量。这就是「声明顺序就是求值顺序」:
    // `const a = b` 写在 `const b = 1` 前面会报「没有定义的名字 b」,
    // 而不是延迟解析到后面那个 —— 和 `let` 完全一致。
    Scope visible = impl.globals;
    const Ty annotation = c.hasAnno ? impl.resolve(c.anno) : Ty();
    const Ty vt = implInfer(impl, const_cast<Expr &>(c.value), visible, c.hasAnno ? &annotation : nullptr);
    requireKnown(impl, c.value);
    if (vt.isUnit()) {
      throw impl.err(DiagCode::LetValueIsUnit,
                     "const " + c.name + " 的初值没有类型（Unit），绑不住", c.line)
          .withHint("绑一个有值的表达式，比如一个数字、一段文本或者一次调用");
    }
    if (c.hasAnno) {
      const Ty at = impl.resolve(c.anno);
      if (!resultCompatible(vt, at)) {
        throw impl.err(DiagCode::AssignTypeMismatch,
                       c.name + " 的注解是 " + at.displayName() + "，初值却是 " +
                           vt.displayName(),
                       c.line)
            .withHint("注解可以不写；写了就要和推断出来的类型一致");
      }
    }
    impl.globals.insert({c.name, vt});
  }

  // 4. 函数体(需要非 const 才能把类型写回节点)
  for (size_t i = 0; i < program.decls.size(); ++i) {
    auto &d = program.decls[i];
    if (d.kind == Decl::Implementation) {
      for (auto &method : d.implementation.methods) for (auto &example : method.examples) {
        impl.infer(example.call, impl.globals);
        implInfer(impl, example.expected, impl.globals, &example.call.ty);
        impl.requireIteratorOutput(example.call.ty, example.call.line);
      }
      continue;
    }
    if (d.kind != Decl::Fn) continue;
    if (!d.fn.typeParams.empty()) {
      impl.validateTraitCalls(d.fn);
      Scope independent = impl.globals;
      std::function<void(Expr &)> validate = [&](Expr &e) {
        if (!dependsOnGeneric(impl, e, independent)) { implInfer(impl, e, independent); return; }
        for (auto &child : e.children) validate(child);
      };
      // Generic examples remain on the template; each call selects its own instance.
      for (auto &ex : d.fn.examples) {
        implInfer(impl, ex.call, impl.globals);
        implInfer(impl, ex.expected, impl.globals, &ex.call.ty);
        impl.requireIteratorOutput(ex.call.ty, ex.call.line);
      }
      for (auto &s : d.fn.prelude) {
        validate(s.expr);
        if (s.isBinding() && s.expr.hasTy) independent[s.name] = s.expr.ty;
      }
      for (auto &c : d.fn.clauses) {
        if (c.kind == Clause::When) {
          validate(c.cond);
          if (c.cond.hasTy && c.cond.ty.kind != Ty::Bool)
            throw impl.err(DiagCode::GuardNotBool, "generic condition must be Bool", c.line);
        }
        validate(c.body);
      }
      continue;
    }
    impl.loopEnv.depth = 0;
    impl.checkFn(d.fn);
    typed.fnRet[i] = impl.fnSig.at(d.fn.name).ret;
    typed.fnParams[i] = impl.fnSig.at(d.fn.name).params;
  }

  // Recheck after forward enum fields and all specializations are registered.
  for (const auto &input : impl.iteratorInputs) {
    std::set<std::string> seen;
    if (!impl.iteratorElementSafe(input.first, seen))
      throw impl.err(DiagCode::ArgTypeMismatch, "Iterator cannot retain Unit or closure values", input.second);
  }
  typed.variants = impl.variants;
  return typed;
}

}  // namespace thesis
