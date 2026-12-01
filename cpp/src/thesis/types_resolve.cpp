#include "thesis/types_internal.h"
#include "thesis/collections.h"
#include "thesis/sized_types.h"
#include <functional>

namespace thesis::types_detail {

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

ThesisError Impl::err(DiagCode code, const std::string &msg, size_t line,
                      const std::string &hint) const {
  return err(code, msg, line).withHint(hint);
}

ThesisError Impl::genericErr(DiagCode code, const std::string &msg, size_t line,
                             const std::string &hint) const {
  // 行号是契约:调用方拿不到真实位置时,退回当前正在检查的函数那一行 ——
  // 指到「这个函数里」也比指到空气强。
  const size_t where = line != 0 ? line : (currentFn != nullptr ? currentFn->line : 1);
  return err(code, msg, where, hint);
}

const std::vector<VariantDecl> &Impl::enumVariants(const std::string &enumName) const {
  static const std::vector<VariantDecl> kNone;
  const auto it = enumNames.find(enumName);
  if (it == enumNames.end()) return kNone;
  return program.decls[it->second].en.variants;
}

bool containsTaskResource(const Ty &type) {
  std::function<bool(const Ty &)> check = [&](const Ty &t) -> bool {
    switch (t.kind) {
      case Ty::Task: return true;
      case Ty::Option: return t.element && check(*t.element);
      case Ty::Result: return (t.ok && check(*t.ok)) || (t.err && check(*t.err));
      case Ty::List: return t.element && check(*t.element);
      case Ty::Collection: {
        for (const Ty &field : t.fields) if (check(field)) return true;
        return false;
      }
      case Ty::Closure: {
        for (const Ty &param : t.params) if (check(param)) return true;
        return t.ret && check(*t.ret);
      }
      case Ty::Payload: {
        for (const Ty &field : t.fields) if (check(field)) return true;
        return false;
      }
      default: return false;
    }
  };
  return check(type);
}

void requireNoTaskNesting(Impl &impl, const Ty &inner, size_t line, const std::string &where) {
  if (!containsTaskResource(inner)) return;
  throw impl.err(DiagCode::ResourceEscapes,
                 "任务句柄不能装进 " + where + "：" + inner.displayName(), line)
      .withHint("Task<T> 只能出现在 let / 形参的最外层，或者作为实参往下传；"
                "把任务在创建它的函数里 join 掉，别把它存起来");
}

Ty Impl::resolve(const TypeRef &t) {
  typeKey(t);
  if (removedCollectionType(t.name) && !enumNames.count(t.name) && !genericEnums.count(t.name))
    throw err(DiagCode::UnknownType, "集合类型已删除：" + t.name, t.line).withHint("1.8只留下List、Map、Set");
  if (traits.count(t.name))
    throw genericErr(DiagCode::UnknownType, "不支持动态 trait 对象：" + t.name, t.line,
                     "trait 只做静态分发：写 fn f<T: " + t.name + ">(x: T)，或者直接用实现类型");
  if (genericEnums.count(t.name)) {
    const size_t i = instantiate(t.name, t.args, true, t.line);
    return enumTypes.at(program.decls[i].en.name);
  }
  if (enumNames.count(t.name)) {
    if (!t.args.empty()) throw genericErr(DiagCode::ArgTypeMismatch, "枚举 " + t.name + " 不是泛型的，不能带类型实参", t.line,
                                          "去掉 <…>；要带参数就先把它声明成泛型");
    auto it = enumTypes.find(t.name);
    return it == enumTypes.end() ? Ty::variant(t.name, "") : it->second;
  }
  if (!t.args.empty() && (t.name == "Int" || t.name == "Float" || t.name == "Bool" || t.name == "Text" || t.name == "Unit" || t.name == "Path" || t.name == "Bytes" || t.name == "Decimal" || t.name == "BigInt" || t.name == "FloatArray"))
    throw genericErr(DiagCode::ArgTypeMismatch, "基础类型 " + t.name + " 不能带类型实参", t.line,
                     "Int / Bool / Text / Unit / Float / Path / Decimal / BigInt / FloatArray 都是单个类型，没有参数");
  // ROADMAP 6.2：两个资源句柄类型（specs/net-design.md §1.1）。它们和枚举一样是
  // 具名类型，但**只能裸露地出现**：`Listener` / `Connection` 就是它本身，
  // 没有类型实参；装进容器、闭包签名或 `Option` 由下面各分支报 T0475。
  if (Ty::isResourceName(t.name)) {
    if (!t.args.empty())
      throw genericErr(DiagCode::ResourceEscapes,
                       "资源句柄类型 " + t.name + " 不能带类型实参", t.line,
                       "句柄没有参数：`" + t.name + "` 就是它本身");
    return Ty::resource(t.name);
  }
  // specs/foreign-handle-design.md：C 侧不透明句柄。它只有一种写法、不具名
  // （所有 C 指针在 thesis 侧是同一个类型），也不带类型实参。
  if (t.name == "ForeignHandle") {
    if (!t.args.empty())
      throw genericErr(DiagCode::ForeignHandleMisplaced,
                       "ForeignHandle 不能带类型实参", t.line,
                       "句柄是不透明指针：`ForeignHandle` 就是它本身，不记录 C 侧类型");
    return Ty(Ty::ForeignHandle);
  }
  if (Ty::isCapabilityName(t.name)) {
    if (!t.args.empty())
      throw genericErr(DiagCode::ArgTypeMismatch, "能力类型 " + t.name + " 不能带类型实参", t.line,
                       "能力没有参数：`" + t.name + "` 就是它本身");
    return Ty::capability(t.name);
  }

  // 规则二（逃逸）：能力只能当作**形参**，不能装在别的类型里。
  // 在类型解析这一层拦，比在每个构造点拦更彻底：`List<Console>`、
  // `Map<Text, Fs>`、枚举字段 `Fn(c: Console)` 一共只有这一个入口。
  // 注意形参本身不走这里 —— 形参的类型直接是 `Console`，不是容器。
  if (t.name == "Unit") return Ty(Ty::Unit);
  if (t.name == "Int") return Ty(Ty::Int);
  if (t.name == "Float") return Ty(Ty::Float);
  if (t.name == "Bool") return Ty(Ty::Bool);
  if (t.name == "Text") return Ty(Ty::Text);
  if (t.name == "Path") return Ty(Ty::Path);
  // （ROADMAP 2.3 / 2.6）：任意字节序。2.3 只在运行期用它，2.6 起
  // 它也是一个可以在源码里写出来的类型名（ /  的参数）。
  if (t.name == "Bytes") return Ty(Ty::Bytes);
  // ROADMAP 7.4 的三个数值类型（specs/numeric-design.md §2.1 / §3.1 / §4.1）。
  // `Decimal` / `BigInt` / `FloatArray` 都是具名类型，不带类型参数。
  if (t.name == "Decimal") return Ty(Ty::Decimal);
  if (t.name == "BigInt") return Ty(Ty::BigInt);
  if (t.name == "FloatArray") return Ty(Ty::FloatArray);

  if (t.name == "Option") {
    if (t.args.size() != 1) throw err(DiagCode::ArgTypeMismatch, "Option 需要一个类型参数", t.line);
    Ty inner = resolve(t.args[0]);
    // 资源句柄不能装进 Option：`Option<Listener>` 让「有没有句柄」和「句柄什么时候关」
    // 分成两个问题，而语言只有一条开/关路径（specs/net-design.md §1）。
    if (inner.isResource())
      throw err(DiagCode::ResourceEscapes,
                "资源句柄 " + inner.displayName() + " 不能放进 Option", t.line)
          .withHint("句柄只能出现在 let、形参、实参和 match 绑定位置；"
                    "要表达「可能没有」，用 net_* 的 Result 或一个普通数据值");
    if (inner.isForeignHandle())
      throw err(DiagCode::ForeignHandleMisplaced,
                "C 句柄 ForeignHandle 不能放进 Option", t.line)
          .withHint("ForeignHandle 只能裸露出现：let 绑定、形参、返回类型、extern 实参；"
                    "「有没有拿到句柄」由 C 侧函数自己回答（例如返回一个状态 Int）");
    requireNoTaskNesting(*this, inner, t.line, "Option");
    return Ty::option(std::move(inner));
  }
  // 6.1：`Task<T>` 只在这里成形。T 是 spawn 那次调用的返回类型。
  if (t.name == "Task") {
    if (t.args.size() != 1)
      throw genericErr(DiagCode::ArgTypeMismatch, "Task 需要一个类型参数：Task<Int>", t.line,
                       "Task<T> 的 T 就是被 spawn 的那次调用的返回类型，join 之后拿到的就是它");
    Ty inner = resolve(t.args[0]);
    if (inner.isResource() || containsTaskResource(inner))
      throw genericErr(DiagCode::ResourceEscapes,
                       "Task 的类型参数不能再是资源句柄：" + inner.displayName(), t.line,
                       "Task<Task<Int>> / Task<Channel<Text>> 没有意义：join 只能拿回一个值，"
                       "不能拿回一个还没结束的任务或一个句柄");
    return Ty::task(std::move(inner));
  }
  // 并发 B 期切片：`Channel<T>` 有界通道（specs/concurrency-syntax-design.md
  // 规则七）。它是资源句柄，但**带一个**元素类型；容量不是类型的一部分。
  if (t.name == "Channel") {
    if (t.args.size() != 1)
      throw genericErr(DiagCode::ChannelElementType,
                       "Channel 需要一个元素类型：Channel<Text>", t.line,
                       "写成 `let jobs: Channel<Text> = channel(16)`，或者 "
                       "`let jobs = channel::<Text>(16)`");
    Ty inner = resolve(t.args[0]);
    if (inner.isResource() || containsTaskResource(inner))
      throw genericErr(DiagCode::ResourceEscapes,
                       "通道的元素类型不能是资源句柄：" + inner.displayName(), t.line,
                       "句柄不能进容器，`Channel<Task<Int>>` / `Channel<Channel<Text>>` 都不行；"
                       "要传结果就传普通数据值");
    return Ty::channel(std::move(inner));
  }
  if (t.name == "Result") {
    if (t.args.size() != 2) {
      throw err(DiagCode::ResultArity, "Result 需要两个类型参数", t.line);
    }
    Ty ok = resolve(t.args[0]), error = resolve(t.args[1]);
    requireNoTaskNesting(*this, ok, t.line, "Result 的成功分支");
    requireNoTaskNesting(*this, error, t.line, "Result 的错误分支");
    if (ok.isForeignHandle() || error.isForeignHandle())
      throw err(DiagCode::ForeignHandleMisplaced,
                "C 句柄 ForeignHandle 不能放进 Result", t.line)
          .withHint("ForeignHandle 只能裸露出现；要表达「创建失败」，让 C 侧返回状态码，"
                    "或者给包装函数一个普通数据返回值");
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
    Ty element = resolve(t.args[0]);
    if (element.isResource())
      throw err(DiagCode::ResourceEscapes,
                "资源句柄 " + element.displayName() + " 不能放进 List", t.line)
          .withHint("句柄只能出现在 let、形参、实参和 match 绑定位置；"
                    "`List<Listener>` 会让「谁在什么时候关它」失去唯一的答案");
    if (element.isForeignHandle())
      throw err(DiagCode::ForeignHandleMisplaced,
                "C 句柄 ForeignHandle 不能放进 List", t.line)
          .withHint("句柄是不透明指针，不能装进集合：要保存一组 C 对象，"
                    "先在 thesis 侧记录它们的普通数据（编号、名字），或者由 C 侧管理数组");
    Ty value = Ty::list(std::move(element));
    requireNoTaskNesting(*this, value, t.line, "List");
    collectionInputs.emplace_back(value, t.line);
    validateCollectionType(*this, value, t.line, true);
    return value;
  }
  if (t.name == "Iterator")
    throw err(DiagCode::UnknownType, "Iterator 已删除", t.line).withHint("1.9 删除了迭代器和组合子；遍历用 for");
  if (Ty::isCollectionName(t.name)) {
    const size_t count = t.name == "Map" ? 2 : 1;
    if (t.args.size() != count)
      throw err(DiagCode::ArgTypeMismatch, t.name + " 类型参数数量错误", t.line);
    std::vector<Ty> args;
    for (const auto &a : t.args) {
      Ty value = resolve(a);
      if (value.isResource())
        throw err(DiagCode::ResourceEscapes,
                  "资源句柄 " + value.displayName() + " 不能放进 " + t.name, t.line)
            .withHint("句柄只能出现在 let、形参、实参和 match 绑定位置；"
                      "集合会活得比句柄的作用域长");
      if (value.isForeignHandle())
        throw err(DiagCode::ForeignHandleMisplaced,
                  "C 句柄 ForeignHandle 不能放进 " + t.name, t.line)
            .withHint("句柄是不透明指针，不能装进集合；要按名字查 C 对象，"
                      "让 C 侧提供按名字查找的 extern fn");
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
    requireNoTaskNesting(*this, value, t.line, t.name);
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
    for (const TypeRef &a : t.args) {
      Ty value = resolve(a);
      // 闭包是一类会活过函数返回的值：句柄进了它的签名，就等于让「谁在什么时候关它」
      // 没有答案（specs/net-design.md §1）。
      if (value.isResource())
        throw err(DiagCode::ResourceEscapes,
                  "资源句柄 " + value.displayName() + " 不能出现在闭包形参里", t.line)
            .withHint("句柄只能往下传给普通函数：`fn serve(net: Net, conn: Connection)`");
      if (value.isForeignHandle())
        throw err(DiagCode::ForeignHandleMisplaced,
                  "C 句柄 ForeignHandle 不能出现在闭包形参里", t.line)
            .withHint("句柄只能往下传给普通函数：`fn use(ffi: Foreign, h: ForeignHandle)`");
      requireNoTaskNesting(*this, value, t.line, "Fn 的参数");
      ps.push_back(std::move(value));
    }
    Ty closureRet = resolve(t.ret[0]);
    if (closureRet.isResource())
      throw err(DiagCode::ResourceEscapes,
                "资源句柄 " + closureRet.displayName() + " 不能作为闭包返回值", t.line)
          .withHint("在这一层把句柄用完（net_close），闭包只交出普通数据值");
    if (closureRet.isForeignHandle())
      throw err(DiagCode::ForeignHandleMisplaced,
                "C 句柄 ForeignHandle 不能作为闭包返回值", t.line)
          .withHint("闭包只交出普通数据值；句柄由普通函数返回，再显式传回释放函数");
    requireNoTaskNesting(*this, closureRet, t.line, "Fn 的返回类型");
    return Ty::closure(std::move(ps), std::move(closureRet));
  }
  if (findSizedType(t.name) != nullptr) {
    // 定宽标量不带类型实参：`U8` 就是 U8，没有 `U8<…>`。
    if (!t.args.empty() || !t.ret.empty())
      throw err(DiagCode::ArgTypeMismatch, "定宽类型不接受类型实参: " + t.name, t.line)
          .withHint("写成 " + t.name + "；位宽已经写在名字里");
    return Ty::sized(t.name);
  }
  if (t.name == "Tuple") {
    std::vector<Ty> fields;
    for (const TypeRef &arg : t.args) fields.push_back(resolve(arg));
    if (fields.empty()) return Ty(Ty::Unit);
    return Ty::tuple(std::move(fields));
  }
  throw err(DiagCode::UnknownType, "不认识的类型 " + t.name, t.line)
      .withHint("v0.4 的类型是 Unit / Int / Bool / Text / (A, B) / List<T> / Result<,> / Fn<…> -> … / 已声明的枚举名");
}

}  // namespace thesis::types_detail
