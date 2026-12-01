#include "thesis/bit_builtins.h"
#include "thesis/sized_types.h"
#include "thesis/types_internal.h"
#include "thesis/collections.h"
#include "thesis/numeric_builtins.h"
#include "thesis/service_builtins.h"

namespace thesis::types_detail {

namespace {

/// `Net` 能力形参 + 一个具名形参的类型断言。签名表在下面 `inferNetBuiltin`；
/// 这张表是 specs/net-design.md §2 的机器镜像，运行期原语在 `runtime/net.h`。
bool capabilityIs(const Ty &t, const char *name) {
  return t.isCapability() && t.displayName() == name;
}

bool resourceIs(const Ty &t, const char *name) {
  return t.isResource() && t.displayName() == name;
}

/// A callable's explicit capability parameters require authority in its caller.
/// A pure factory may create the callable; only execution crosses this boundary.
void requireCallerCapabilities(Impl &impl, const std::vector<Ty> &parameters,
                               const std::string &callee, size_t line) {
  if (!impl.currentFn) return; // Internal example/driver inference has no caller.
  for (const auto &parameter : parameters) {
    if (!parameter.isCapability() || fnHasCapability(*impl.currentFn, parameter.enumName)) continue;
    throw impl.err(DiagCode::ImpureCall,
        "调用 " + callee + " 需要 " + parameter.displayName() + " 能力；当前函数签名没有该能力", line)
        .withHint("把 " + parameter.displayName() + " 写进当前函数的形参，再显式往下传；"
                  "构造假能力不能替代调用者签名上的授权");
  }
}

/// `println(out, conn)` 打印一个资源句柄：句柄只是个编号，打出来对读者没有意义，
/// 而且它会让「谁在什么时候关它」失去唯一的答案（specs/net-design.md §1）。
/// 能力的打印早已被 T0461 挡在门外，资源同理，这里报 T0475。
void rejectPrintedResource(Impl &impl, const Ty &type, size_t line) {
  if (!type.isResource()) return;
  throw impl.err(DiagCode::ResourceEscapes, "资源句柄 " + type.displayName() + " 不能打印",
                 line)
      .withHint("句柄不是数据：要告诉读者「服务在哪个端口」，打印端口号"
                "（`net_local_port` 的结果）而不是句柄本身");
}

/// 预置错误枚举在本模块里的名字。导入层会给模块私有声明加 `$mN$` 前缀
/// （imports.cpp），而内建调用的结果类型是在这里合成的 —— 前缀必须跟着走，
/// 否则类型层指向一个不存在的枚举名，发射器找不到布局。
std::string builtinEnumName(Impl &impl, const char *base) {
  return impl.currentFn != nullptr ? impl.currentFn->modulePrefix + base : std::string(base);
}

/// `println(out, h)` 打印一个 C 句柄：指针值对读者没有意义，而且暴露的是
/// 对象的身份而不是内容（specs/foreign-handle-design.md 规则四）。
void rejectPrintedHandle(Impl &impl, const Ty &type, size_t line) {
  if (!type.isForeignHandle()) return;
  throw impl.err(DiagCode::ForeignHandleNotPrintable,
                 "C 句柄 ForeignHandle 不能打印", line)
      .withHint("句柄是不透明指针；打印它背后的数据（例如 C 侧返回的长度或名字），"
                "或者只打印一句固定文本");
}

}  // namespace

Ty inferCall(Impl &impl, Expr &e, const Scope &scope, const Ty *expected) {
  Ty result(Ty::Unit);
  Expr &callee = e.callee();
  if (callee.kind == ExprKind::Field && callee.childAt(0).kind == ExprKind::Ident &&
      impl.traits.count(callee.childAt(0).text)) {
    const std::string trait = callee.childAt(0).text;
    if (!callee.typeArgs.empty() || !callee.childAt(0).typeArgs.empty())
      throw impl.genericErr(DiagCode::ArgTypeMismatch, "trait 方法不接受类型实参", e.line,
                            "类型写在 impl 的目标类型上，不在调用处写 ::<…>");
    if (e.argCount() == 0) throw impl.genericErr(DiagCode::WrongArgCount, "trait 方法需要一个接收者", e.line,
                                                 "第一个实参就是 self；写成 Trait.method(值, …)");
    const auto receiver = impl.typeRef(implInfer(impl, e.argAt(0), scope), e.line);
    auto *found = impl.findTraitImpl(trait, receiver, e.line);
    if (found == nullptr)
      throw impl.genericErr(DiagCode::ArgTypeMismatch, "类型 " + formatType(receiver) + " 没有实现 " + trait, e.line,
                            "给 " + formatType(receiver) + " 写一份 impl " + trait + "；trait 只做静态分发");
    const auto method = found->find(callee.text);
    if (method == found->end()) throw impl.genericErr(DiagCode::UnknownFunction, "trait " + trait + " 里没有方法 " + callee.text, e.line,
                                                      "可用方法就是 trait 声明里的那些");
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
    const auto index = impl.instantiate(target.text, args, true, e.line);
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
  // 空值只有 `None` 一种写法：`none`、`None()`、`Option.None` 都给同一条诊断。
  const bool noneSpelling = (builtinName && callee.text == "none") ||
      (callee.text == "None" && argc == 0 && (builtinName || optionPath));
  if (noneSpelling) {
    const std::string written =
        optionPath ? "Option.None" : (callee.text == "none" ? "none" : "None");
    throw impl.err(DiagCode::NoneSpelling, "None 只有一种写法：这里写的是 `" + written + "`",
                   e.line)
        .withHint("空值统一写成 `None`；`match` 的模式里才写 `Option.None`");
  }
  if (some) {
    if (argc != 1u) throw impl.err(DiagCode::WrongArgCount, "Option 构造器参数个数不正确", e.line);
    e.resultTag = 2;
    result = Ty::option(implInfer(impl, e.argAt(0), scope, expected && expected->kind == Ty::Option ? expected->element.get() : nullptr));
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
      requireCallerCapabilities(impl, sig.params, callee.text, e.line);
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
    requireCallerCapabilities(impl, sig.params, "闭包", e.line);
    result = sig.ret ? *sig.ret : Ty(Ty::Unit);
    return result;
  }
  if (callee.kind != ExprKind::Ident) {
    throw impl.err(DiagCode::CallMustBeNamed,
                   "只能直接调用函数名，或者作用域里的一个闭包值", e.line);
  }
  const std::string name = callee.text;

  // 命名实参：按名字重排成位置顺序，之后整条链路（类型检查、发射、生成）都只见
  // 位置实参。规则三条：名字必须存在、不能重复、不能跳过一个没有默认值的参数。
  if (!e.argNames.empty()) {
    const FnDecl *decl = nullptr;
    for (const auto &d : impl.program.decls)
      if (d.kind == Decl::Fn && d.fn.name == name) { decl = &d.fn; break; }
    if (decl == nullptr)
      throw impl.err(DiagCode::ArgTypeMismatch,
                     "只有本文件声明的函数支持命名实参：" + name, e.line)
          .withHint("内建函数和 extern fn 只按位置传参");
    const size_t params = decl->params.size();
    std::vector<Expr> ordered(params);
    std::vector<bool> filled(params, false);
    size_t positional = 0;
    for (size_t i = 0; i < e.argNames.size(); ++i) {
      size_t slot = params;
      if (e.argNames[i].empty()) {
        while (positional < params && filled[positional]) ++positional;
        if (positional >= params)
          throw impl.err(DiagCode::WrongArgCount,
                         name + " 最多接受 " + std::to_string(params) + " 个实参", e.line);
        slot = positional++;
      } else {
        for (size_t p = 0; p < params; ++p)
          if (decl->params[p].name == e.argNames[i]) { slot = p; break; }
        if (slot == params)
          throw impl.err(DiagCode::WrongArgCount,
                         name + " 没有名为 " + e.argNames[i] + " 的参数", e.line)
              .withHint("参数名见函数声明；拼写要和声明一字不差");
      }
      if (filled[slot])
        throw impl.err(DiagCode::WrongArgCount,
                       name + " 的参数 " + decl->params[slot].name + " 给了两次", e.line)
            .withHint("命名实参和位置实参不能指向同一个参数");
      ordered[slot] = std::move(e.children[i + 1]);
      filled[slot] = true;
    }
    size_t provided = 0;
    for (size_t p = 0; p < params; ++p)
      if (filled[p]) provided = p + 1;
    for (size_t p = 0; p < provided; ++p)
      if (!filled[p])
        throw impl.err(DiagCode::WrongArgCount,
                       "命名实参漏了 " + name + " 的参数 " + decl->params[p].name, e.line)
            .withHint("没有默认值的参数必须给；命名实参不能跳过中间那个");
    // 末尾只省略有默认值的参数：位置调用那边本来就是这么处理的。
    for (size_t p = provided; p < params; ++p)
      if (!decl->params[p].hasDefault)
        throw impl.err(DiagCode::WrongArgCount,
                       "命名实参漏了 " + name + " 的参数 " + decl->params[p].name, e.line)
            .withHint("没有默认值的参数必须给");
    e.children.resize(1 + provided);
    for (size_t p = 0; p < provided; ++p) e.children[p + 1] = std::move(ordered[p]);
    e.argNames.clear();
  }

  // 并发 B 期切片：有界通道的四个内建（specs/concurrency-syntax-design.md
  // 规则七到九）。和 join 一样，它们不是关键字；用户自己声明同名函数时
  // 用户那个优先。
  if (!scope.count(name) && !impl.fnSig.count(name) &&
      (name == "channel" || name == "send" || name == "recv" || name == "close")) {
    if (name == "channel") {
      if (argc != 1)
        throw impl.err(DiagCode::WrongArgCount,
                       "channel 需要一个容量参数", e.line)
            .withHint("写成 `let jobs: Channel<Text> = channel(16)`，或者 "
                      "`let jobs = channel::<Text>(16)`");
      Ty channelTy;
      if (!callee.typeArgs.empty()) {
        if (callee.typeArgs.size() != 1)
          throw impl.err(DiagCode::ChannelElementType,
                         "channel 的类型实参只能有一个元素类型", e.line)
              .withHint("写成 `channel::<Text>(16)`");
        const Ty elem = impl.resolve(callee.typeArgs[0]);
        if (elem.isResource() || containsTaskResource(elem))
          throw impl.err(DiagCode::ResourceEscapes,
                         "通道的元素类型不能是资源句柄：" + elem.displayName(), e.line)
              .withHint("句柄不能进容器；通道里只放普通数据值");
        channelTy = Ty::channel(elem);
      } else if (expected != nullptr && expected->isChannel() && expected->element) {
        // 注解 `let jobs: Channel<Text> = channel(16)`：空通道推不出元素类型，
        // 所以元素类型从注解来（和 `map_new()` 是同一个问题）。
        channelTy = *expected;
      } else {
        throw impl.err(DiagCode::ChannelElementType,
                       "推不出通道的元素类型", e.line)
            .withHint("写成 `let jobs: Channel<Text> = channel(16)`，或者 "
                      "`let jobs = channel::<Text>(16)`");
      }
      // 容量必须是 ≥ 1 的编译期常量（规则七）：只认整数字面量，`let n = 4`
      // 之后 `channel(n)` 不行 —— 「缓冲多少」要写在源码里。
      const Expr &capacityArg = e.argAt(0);
      long long capacity = -1;
      bool isConstant = false;
      if (capacityArg.kind == ExprKind::Int) {
        capacity = capacityArg.intValue;
        isConstant = true;
      } else if (capacityArg.kind == ExprKind::Unary && capacityArg.text == "-" &&
                 capacityArg.childAt(0).kind == ExprKind::Int) {
        capacity = -capacityArg.childAt(0).intValue;
        isConstant = true;
      }
      if (!isConstant || capacity < 1)
        throw impl.err(DiagCode::ChannelCapacity,
                       isConstant ? "通道容量必须 ≥ 1，这里是 " + std::to_string(capacity)
                                   : "通道容量必须是整数字面量",
                       e.line)
            .withHint("写成 `channel(16)` 这样的正整数字面量；没有 0 缓冲的会合通道");
      if (&e != impl.channelInitializer)
        throw impl.err(DiagCode::ResourceEscapes,
                       "channel 只能写在函数体顶层 let 的初值位置", e.line)
            .withHint("先用 let 创建通道，再把通道句柄传给 send 或 recv");
      return channelTy;
    }

    const size_t want = name == "send" ? 2 : 1;
    if (argc != want) {
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                         std::to_string(argc) + " 个",
                     e.line)
          .withHint(name == "send" ? "写成 send(通道, 值)"
                                   : "写成 " + name + "(通道)");
    }
    const Ty channel = implInfer(impl, e.argAt(0), scope);
    if (!channel.isChannel() || !channel.element) {
      throw impl.err(DiagCode::ChannelRequiresChannel,
                     name + " 的第一个参数是 " + channel.displayName() + "，不是通道", e.line)
          .withHint("通道只能来自同一个函数里的 `let ... = channel(...)`，"
                    "或者一个 Channel<T> 形参");
    }
    if (name == "send") {
      const Ty element = *channel.element;
      const Ty at = implInfer(impl, e.argAt(1), scope, &element);
      if (!resultCompatible(at, element))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "send 的值应该是 " + element.displayName() + "，给的是 " +
                           at.displayName(),
                       e.line);
      return Ty(Ty::Bool);
    }
    if (name == "recv") return Ty::option(*channel.element);
    // close：只有创建通道的那个函数能调（规则九）。形参上的通道是借来的，
    // 在这个函数里关闭它会让「谁负责关」失去唯一答案。
    if (e.argAt(0).kind != ExprKind::Ident) {
      throw impl.err(DiagCode::ChannelCloseNotOwner,
                     "close 只能作用在一个名字上，而且那个名字必须是本函数创建的通道",
                     e.line)
          .withHint("写成 `close(jobs)`；被调方只管 send / recv，不负责关闭");
    }
    const std::string &target = e.argAt(0).text;
    if (impl.channelParams.count(target)) {
      throw impl.err(DiagCode::ChannelCloseNotOwner,
                     "通道 " + target + " 是形参，不能在这里关闭", e.line)
          .withHint("把 close 交回创建通道的那个函数：它也是唯一知道"
                    "「所有生产者都已经 join 完」的函数");
    }
    if (!impl.channelHandles.count(target)) {
      throw impl.err(DiagCode::ChannelCloseNotOwner,
                     "通道 " + target + " 不是这个函数里创建的，不能关闭", e.line)
          .withHint("只有 `let " + target + ": Channel<…> = channel(…)` 创建它的"
                    "函数能关闭它；别名不改变这一点");
    }
    return Ty(Ty::Unit);
  }

  // 6.1：`join` / `join_until` 是内建（规则一：它们不是关键字）。用户自己声明
  // 同名函数时用户那个优先 —— 和 1.13 的规矩一致。
  if (!scope.count(name) && !impl.fnSig.count(name) &&
      (name == "join" || name == "join_until")) {
    const size_t want = name == "join" ? 1 : 3;
    if (argc != want) {
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                         std::to_string(argc) + " 个",
                     e.line)
          .withHint(name == "join" ? "写成 join(任务句柄)"
                                   : "写成 join_until(任务句柄, clock, 绝对毫秒时刻)");
    }
    const Ty handle = implInfer(impl, e.argAt(0), scope);
    if (handle.kind != Ty::Task || !handle.element) {
      throw impl.err(DiagCode::JoinRequiresTask,
                     name + " 的参数是 " + handle.displayName() + "，不是任务句柄", e.line)
          .withHint("只能 join 同一个函数里 `let 名字 = spawn f(…)` 绑出来的句柄，"
                    "或者一个 Task<T> 形参");
    }
    // 规则五：join 一次就算「用过」这个句柄。
    if (e.argAt(0).kind == ExprKind::Ident && impl.taskHandles.count(e.argAt(0).text))
      impl.consumedTasks.insert(e.argAt(0).text);
    if (name == "join") return *handle.element;
    // join_until(t, clock, deadline_ms)：第二个参数是 Clock 能力（真假编码在
    // 指针里），第三个是绝对毫秒时刻；返回 Option<T>。
    const Ty clockType = implInfer(impl, e.argAt(1), scope);
    if (!clockType.isCapability() || clockType.displayName() != "Clock") {
      throw impl.err(DiagCode::ArgTypeMismatch,
                     "join_until 的第二个参数需要 Clock 能力，给的是 " +
                         clockType.displayName(),
                     e.line);
    }
    const Ty deadline(Ty::Int);
    if (implInfer(impl, e.argAt(2), scope, &deadline).kind != Ty::Int) {
      throw impl.err(DiagCode::ArgTypeMismatch,
                     "join_until 的截止时刻需要 Int（Unix 毫秒的绝对时刻）", e.line);
    }
    return Ty::option(*handle.element);
  }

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
  // ROADMAP 7.4：三个数值类型的全部内建。名字的名单在 `numeric_builtins.h`
  // （一处定义、三处引用），这里只负责**签名**。
  if (isNumericBuiltinName(name)) return numericBuiltinResult(impl, e, scope, name, argc);
  if (name == "path_join" || name == "path_name") {
    const size_t expected = name == "path_join" ? 2 : 1;
    if (argc != expected) {
      throw impl.err(DiagCode::WrongArgCount, name + " 参数数量错误", e.line);
    }
    for (size_t i = 0; i < argc; ++i) {
      Ty arg = implInfer(impl, e.argAt(i), scope);
      if (arg.kind != Ty::Text && arg.kind != Ty::Path)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 参数需要 Text 或 Path", e.line);
    }
    result = name == "path_join" ? Ty(Ty::Path) : Ty(Ty::Text);
    return result;
  }
  if (name == "path_match") {
    // `path_match(pattern, path) -> Bool`（ROADMAP 7.6）。
    //
    // **纯内建**：只比较两个 Text，不读目录、不读文件、不碰环境。按 2.1 的规则
    // 「没有能力形参的函数是纯的」，它必须留在纯的那一侧 —— 否则每个要在
    // example 里测匹配的函数都得揣一个什么也不授权的假能力
    // （specs/automation-design.md §2.4）。
    if (argc != 2)
      throw impl.err(DiagCode::WrongArgCount, "path_match 需要 2 个参数：pattern 和 path",
                     e.line);
    for (size_t i = 0; i < argc; ++i) {
      const Ty arg = implInfer(impl, e.argAt(i), scope);
      if (arg.kind != Ty::Text && arg.kind != Ty::Path)
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第 " + std::to_string(i + 1) + " 个参数需要 Text 或 Path",
                       e.line);
    }
    return Ty(Ty::Bool);
  }
  // Text 操作。长的先判:这几个名字互不为前缀,但把 `text_slice` 写在
  // `text_len` 前面可以避免以后加 `text_` 前缀时自己踩到自己的分支。
  if (name == "text_len" || name == "text_slice" || name == "text_contains" ||
      name == "text_from_int" || name == "text_to_int") {
    const size_t expected = name == "text_slice" ? 3 : name == "text_contains" ? 2 : 1;
    if (argc != expected) {
      ThesisError error = impl.err(DiagCode::WrongArgCount, name + " 参数数量错误", e.line);
      if (name == "text_to_int" && argc == 2)
        error.withHint("新写法：text_to_int(s) 返回 Option<Int>，解析失败是 None");
      throw error;
    }
    const auto textAt = [&](size_t i, const char *what) {
      const Ty arg = implInfer(impl, e.argAt(i), scope);
      if (arg.kind != Ty::Text && arg.kind != Ty::Path)
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的" + what + "需要 Text，给的是 " + arg.displayName(),
                       e.line);
    };
    const auto intAt = [&](size_t i, const char *what) {
      // 期望类型要有个名字：clang 不接受对临时量取地址（`&Ty(Ty::Int)`）。
      const Ty expected(Ty::Int);
      if (implInfer(impl, e.argAt(i), scope, &expected).kind != Ty::Int)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的" + what + "需要 Int", e.line);
    };
    if (name == "text_len") { textAt(0, "参数"); result = Ty(Ty::Int); }
    else if (name == "text_slice") { textAt(0, "参数"); intAt(1, "起点"); intAt(2, "终点"); result = Ty(Ty::Text); }
    else if (name == "text_contains") { textAt(0, "参数"); textAt(1, "查找值"); result = Ty(Ty::Bool); }
    else if (name == "text_from_int") { intAt(0, "参数"); result = Ty(Ty::Text); }
    else { textAt(0, "参数"); result = Ty::option(Ty(Ty::Int)); }
    return result;
  }
  // 位运算：没有运算符，只有这几个名字。实现在 `types_bit.cpp`。
  // 和别的内建一样，**用户定义的同名函数优先**：`examples/tabular.ths` 自己就有
  // 一个 `int_or(byte)`，标题要是被内建抢走，那个库整片例子都会挂。
  if (isBitBuiltin(name) && !scope.count(name) && !impl.fnSig.count(name))
    return inferBitBuiltin(impl, e, scope, name);
  {
    SizedConversion probe{nullptr, false};
    if (sizedConversion(name, probe) && !scope.count(name) && !impl.fnSig.count(name))
      return inferSizedConversion(impl, e, scope, name);
  }
  if (name == "len" || name == "list_get" || name == "list_append" || name == "list_set") {
    if (isCollectionUpdate(name) && !impl.collectionUpdateRoots.count(&e))
      throw impl.err(DiagCode::CollectionUpdatePosition, "集合更新只能作为赋值右侧、绑定初值或分支值", e.line)
          .withHint("单独写成 xs = " + name + "(xs, …)");
    const size_t arity = name == "len" ? 1 : name == "list_get" ? 2 : name == "list_append" ? 2 : 3;
    if (argc != arity) {
      ThesisError error = impl.err(DiagCode::WrongArgCount, name + " 参数数量错误", e.line);
      if (name == "list_get" && argc == 3)
        error.withHint("新写法：list_get(xs, i) 返回 Option<T>，越界是 None，用 match 处理");
      throw error;
    }
    Ty list = implInfer(impl, e.argAt(0), scope);
    if (name == "len" && list.kind == Ty::Collection) {
      result = Ty(Ty::Int);
      return result;
    }
    // ROADMAP 2.6：`len` 也认 `Bytes`（字节数），否则「一段字节多长」要另起一个名字。
    if (name == "len" && list.kind == Ty::Bytes) {
      result = Ty(Ty::Int);
      return result;
    }
    // ROADMAP 7.4：`len` 也认 `FloatArray`（元素个数）—— 和 `List` / `Map` / `Set`
    // 同一个名字，读者不用记第二套。
    if (name == "len" && list.kind == Ty::FloatArray) {
      result = Ty(Ty::Int);
      return result;
    }
    if (list.kind != Ty::List)
      throw impl.err(DiagCode::ArgTypeMismatch, name + " 需要 List", e.line);
    if (name == "len") { result = Ty(Ty::Int); return result; }
    if ((name == "list_get" || name == "list_set") && implInfer(impl, e.argAt(1), scope).kind != Ty::Int)
      throw impl.err(DiagCode::ArgTypeMismatch, "列表下标需要 Int", e.line);
    if (name == "list_get") {
      // 去掉哨兵参数之后,空列表的元素类型只能来自注解或上下文。
      if (list.elementUnknown) {
        if (expected && expected->kind == Ty::Option && expected->element && !expected->elementUnknown) {
          list = Ty::list(*expected->element);
          e.argAt(0).ty = list;
        } else {
          throw impl.err(DiagCode::UnknownType, "无法推断空列表的元素类型", e.line)
              .withHint("给列表一个元素类型注解，例如 let xs: List<Int> = []");
        }
      }
      return Ty::option(*list.element);
    }
    const Ty *element = !list.elementUnknown && list.element ? list.element.get() : nullptr;
    Ty value = implInfer(impl, e.argAt(arity - 1), scope, element);
    if (value.isUnit())
      throw impl.err(DiagCode::ArgTypeMismatch, "列表操作需要有值的元素", e.line);
    if (!list.elementUnknown && list.element && !resultCompatible(value, *list.element))
      throw impl.err(DiagCode::ArgTypeMismatch, "列表元素类型不匹配", e.line);
    // Resolve [] from its appended value for safe element loads.
    if (list.elementUnknown) e.argAt(0).ty = Ty::list(value);
    if (element) value = *element;
    result = Ty::list(value);
    return result;
  }
  if (name == "list_slice" || name == "list_concat" || name == "list_reverse" ||
      name == "list_sort" || name == "list_sort_by" || name == "list_has" ||
      name == "map_keys" || name == "map_values") {
    // ROADMAP 2.5：列表与映射的读侧算法。
    const size_t want = (name == "list_slice") ? 3
                        : (name == "list_concat" || name == "list_sort_by" || name == "list_has") ? 2
                        : 1;
    if (argc != want)
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                         std::to_string(argc) + " 个",
                     e.line);
    const Ty intType(Ty::Int);
    if (name == "map_keys" || name == "map_values") {
      const Ty map = implInfer(impl, e.argAt(0), scope);
      if (map.kind != Ty::Collection || map.enumName != "Map" || map.fields.size() != 2)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 需要 Map<K, V>", e.line);
      result = Ty::list(name == "map_keys" ? map.fields[0] : map.fields[1]);
      return result;
    }
    const Ty xs = implInfer(impl, e.argAt(0), scope);
    if (xs.kind != Ty::List)
      throw impl.err(DiagCode::ArgTypeMismatch, name + " 的第一个参数需要 List", e.line);
    if (xs.elementUnknown || !xs.element)
      throw impl.err(DiagCode::UnknownType, "无法推断空列表的元素类型", e.line)
          .withHint("给列表一个元素类型注解，例如 let xs: List<Int> = []");
    const Ty element = *xs.element;
    const auto ordered = [](const Ty &t) {
      return t.kind == Ty::Int || t.kind == Ty::Float || t.kind == Ty::Text;
    };
    if (name == "list_slice") {
      for (size_t i = 1; i <= 2; ++i)
        if (implInfer(impl, e.argAt(i), scope, &intType).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, "list_slice 的区间需要 Int", e.line);
    } else if (name == "list_concat") {
      const Ty other = implInfer(impl, e.argAt(1), scope);
      if (other.kind != Ty::List)
        throw impl.err(DiagCode::ArgTypeMismatch, "list_concat 需要两个 List", e.line);
      if (!other.elementUnknown && other.element && !resultCompatible(*other.element, element))
        throw impl.err(DiagCode::ArgTypeMismatch, "list_concat 两个列表的元素类型不同", e.line);
    } else if (name == "list_sort") {
      if (!ordered(element))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "list_sort 只接受 Int、Float、Text 元素，给的是 " + element.displayName(),
                       e.line)
            .withHint("其它元素类型用 list_sort_by，把元素映射成 Int、Float 或 Text 再排");
    } else if (name == "list_sort_by") {
      const Ty key = implInfer(impl, e.argAt(1), scope);
      if (key.kind != Ty::Closure)
        throw impl.err(DiagCode::ArgTypeMismatch, "list_sort_by 需要 Fn<T> -> K 形式的键函数", e.line);
      if (key.ret && !ordered(*key.ret))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "list_sort_by 的键必须是 Int、Float 或 Text，给的是 " +
                           key.ret->displayName(),
                       e.line);
      if (!key.params.empty() && !resultCompatible(element, key.params.front()))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "list_sort_by 的键函数参数需要 " + element.displayName(), e.line);
    } else if (name == "list_has") {
      const Ty value = implInfer(impl, e.argAt(1), scope, &element);
      if (!resultCompatible(value, element))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "list_has 的第二个参数需要 " + element.displayName(), e.line);
    }
    result = Ty::list(element);
    if (name == "list_has") result = Ty(Ty::Bool);
    return result;
  }
  if (collectionBuiltin(name)) return inferCollectionCall(impl, e, scope, expected);
  if (removedCollectionBuiltin(name) && !impl.fnSig.count(name))
    throw impl.err(DiagCode::UnknownFunction, "集合内建已删除：" + name, e.line)
        .withHint("1.8只留下List、Map、Set；空集合使用 map_new()/set_new()，查询使用 map_has/set_has");

  if (isFakeNetBuiltin(name)) {
    // 4.5 的两类假构造器在 6.2 分成三种返回类型（specs/net-design.md §4）：
    //   `fake_net()` / `fake_net_incoming(net, 请求)` → `Net`（能力，非 null = 假）；
    //   `fake_net_listener(端口)` → `Listener`（资源句柄）；
    //   `fake_net_connection(请求)` → `Connection`（资源句柄，带一段待读字节）。
    const size_t want = name == "fake_net" ? 0
                        : (name == "fake_net_listener" || name == "fake_net_connection") ? 1
                                                                                       : 2;
    if (argc != want) {
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                         std::to_string(argc) + " 个",
                     e.line);
    }
    if (name == "fake_net_listener") {
      if (implInfer(impl, e.argAt(0), scope).kind != Ty::Int)
        throw impl.err(DiagCode::ArgTypeMismatch, "fake_net_listener 的端口需要 Int", e.line);
      result = Ty::resource("Listener");
      return result;
    }
    if (name == "fake_net_connection") {
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(0), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fake_net_connection 的请求需要 Text", e.line);
      result = Ty::resource("Connection");
      return result;
    }
    if (name == "fake_net_incoming") {
      const Ty netType = implInfer(impl, e.argAt(0), scope);
      if (!capabilityIs(netType, "Net"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fake_net_incoming 的第一个参数需要 Net 能力，给的是 " +
                           netType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fake_net_incoming 的请求需要 Text", e.line);
      result = Ty::capability("Net");
      return result;
    }
    result = Ty::capability("Net");
    return result;
  }
  if (isFakeCapabilityBuiltin(name)) {
    // 假能力构造器：返回对应的能力类型。
    //
    // 它们不是 I/O：不碰外部世界，只造一个句柄，所以纯函数也能造、也不需要能力形参——
    // 这正是 example 能拿假能力的原因（specs/capability-design.md §2 规则一）。
    // `fake_console_input(console, 一行)` 是 2 个参数：它把一行揣进队列，
    // 并把同一个句柄递回去。其它假能力构造器都没有参数（`fake_clock` 取一个起始时刻）；
    // `fake_process_result(proc, 命令, 退出码, stdout, stderr)` 是 4.5 加的 5 个参数；
    // `fake_env_var(env, 名字, 值)` 是 7.6 加的 3 个参数。
    const size_t want = name == "fake_fs_file" || name == "fake_fs_bytes" ? 3
                        : (name == "fake_console_input" ? 2
                        : (name == "fake_clock" ? 1 : (name == "fake_process_result" ? 5 :
                        (name == "fake_env_var" ? 3 : 0))));
    if (argc != want) {
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                         std::to_string(argc) + " 个",
                     e.line);
    }
    for (size_t i = 0; i < argc; ++i) implInfer(impl, e.argAt(i), scope);
    result = Ty::capability(capabilityOfFakeBuiltin(name));
    return result;
  }
  if (name == "text_lines") {
    // 纯文本函数：按行拆开。它不是 I/O，不需要能力形参。
    const Ty textType(Ty::Text);
    if (argc != 1)
      throw impl.err(DiagCode::WrongArgCount, "text_lines 需要 1 个参数", e.line);
    if (implInfer(impl, e.argAt(0), scope, &textType).kind != Ty::Text)
      throw impl.err(DiagCode::ArgTypeMismatch, "text_lines 需要 Text", e.line);
    result = Ty::list(Ty(Ty::Text));
    return result;
  }
  // ROADMAP 2.4 的文本算法。参数一律 Text；返回类型见下。
  // ROADMAP 2.6：`Bytes` 上的按字节访问。0..255 的字节值，越界是 None。
  if (name == "text_from_codepoint") {
    if (argc != 1)
      throw impl.err(DiagCode::WrongArgCount, "text_from_codepoint 需要 1 个参数", e.line);
    if (implInfer(impl, e.argAt(0), scope).kind != Ty::Int)
      throw impl.err(DiagCode::ArgTypeMismatch, "text_from_codepoint 需要 Int 码点", e.line);
    result = Ty::result(Ty(Ty::Text), Ty::variant(builtinEnumName(impl, "TextError"), ""));
    return result;
  }
  if (name == "bytes_at" || name == "bytes_slice") {
    const size_t want = name == "bytes_at" ? 2 : 3;
    if (argc != want)
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 " + std::to_string(want) + " 个参数", e.line);
    const Ty bytesType = implInfer(impl, e.argAt(0), scope);
    if (bytesType.kind != Ty::Bytes)
      throw impl.err(DiagCode::ArgTypeMismatch, name + " 的第一个参数需要 Bytes", e.line);
    for (size_t i = 1; i < argc; ++i)
      if (implInfer(impl, e.argAt(i), scope).kind != Ty::Int)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的下标需要 Int", e.line);
    result = name == "bytes_at" ? Ty::option(Ty(Ty::Int)) : Ty(Ty::Bytes);
    return result;
  }
  if (name == "text_split" || name == "text_join" || name == "text_trim" ||
      name == "text_starts_with" || name == "text_ends_with" || name == "text_find" ||
      name == "text_replace" || name == "text_upper" || name == "text_lower" ||
      name == "text_chars" || name == "text_bytes" || name == "text_from_bytes" ||
      name == "text_from_bytes_range" || name == "bytes_from_list") {
    if (name == "bytes_from_list") {
      // `bytes_from_list(List<Int>) -> Option<Bytes>`：把这个列表的每个元素当成
      // 一个字节。超出 0..255 给 `None`，不截断 —— 截断会让 `[256]` 静默变成 `[0]`。
      if (argc != 1)
        throw impl.err(DiagCode::WrongArgCount, "bytes_from_list 需要 1 个参数，给了 " +
                           std::to_string(argc) + " 个", e.line);
      const Ty listTy = implInfer(impl, e.argAt(0), scope);
      if (listTy.kind != Ty::List || !listTy.element || listTy.element->kind != Ty::Int)
        throw impl.err(DiagCode::ArgTypeMismatch, "bytes_from_list 需要 List<Int>", e.line)
            .withHint("每个元素是 0..255 的一个字节；超出范围给 None");
      result = Ty::option(Ty(Ty::Bytes));
      return result;
    }
    const size_t want = (name == "text_split" || name == "text_join" ||
                         name == "text_starts_with" || name == "text_ends_with" ||
                         name == "text_find") ? 2
                        : (name == "text_replace" || name == "text_from_bytes_range") ? 3 : 1;
    if (argc != want)
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                         std::to_string(argc) + " 个",
                     e.line);
    const Ty textType(Ty::Text);
    if (name == "text_join") {
      // `text_join(parts: List<Text>, sep: Text) -> Text`。
      const Ty listTy = implInfer(impl, e.argAt(0), scope);
      if (listTy.kind != Ty::List || !listTy.element || listTy.element->kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "text_join 的第一个参数需要 List<Text>", e.line);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "text_join 的分隔符需要 Text", e.line);
      result = Ty(Ty::Text);
      return result;
    }
    if (name == "text_from_bytes" || name == "text_from_bytes_range") {
      const Ty bytesTy = implInfer(impl, e.argAt(0), scope);
      if (bytesTy.kind != Ty::Bytes)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 需要 Bytes", e.line);
      const Ty intType(Ty::Int);
      for (size_t i = 1; i < argc; ++i)
        if (implInfer(impl, e.argAt(i), scope, &intType).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 的区间端点需要 Int", e.line);
      result = Ty::result(Ty(Ty::Text), Ty::variant(builtinEnumName(impl, "TextError"), ""));
      return result;
    }
    for (size_t i = 0; i < argc; ++i)
      if (implInfer(impl, e.argAt(i), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的参数需要 Text", e.line);
    if (name == "text_split" || name == "text_chars") result = Ty::list(Ty(Ty::Text));
    else if (name == "text_join" || name == "text_trim" || name == "text_replace" ||
             name == "text_upper" || name == "text_lower") result = Ty(Ty::Text);
    else if (name == "text_starts_with" || name == "text_ends_with") result = Ty(Ty::Bool);
    else if (name == "text_find") result = Ty::option(Ty(Ty::Int));
    else if (name == "text_bytes") result = Ty(Ty::Bytes);
    else result = Ty::result(Ty(Ty::Text), Ty::variant(builtinEnumName(impl, "TextError"), ""));
    return result;
  }
  if (builtinName && isServiceBuiltinName(name)) return serviceBuiltinResult(impl, e, scope, name);
  if (name == "regex_match" || name == "regex_find" || name == "regex_replace") {
    // 正则三内建：纯函数（没有能力形参），参数一律 Text。
    // 失败是**具名的运行期值**（`RegexError.InvalidPattern(pattern, at)`），
    // 不是诊断码 —— 写错的正则和没匹配上是两件事，但都是程序的输入问题。
    const size_t want = name == "regex_replace" ? 3 : 2;
    if (argc != want)
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                         std::to_string(argc) + " 个",
                     e.line);
    const Ty textType(Ty::Text);
    for (size_t i = 0; i < argc; ++i)
      if (implInfer(impl, e.argAt(i), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的参数需要 Text", e.line);
    if (name == "regex_match")
      result = Ty::result(Ty(Ty::Bool), Ty::variant(builtinEnumName(impl, "RegexError"), ""));
    else if (name == "regex_find")
      result = Ty::result(Ty::option(Ty::variant(builtinEnumName(impl, "RegexMatch"), "")),
                          Ty::variant(builtinEnumName(impl, "RegexError"), ""));
    else
      result = Ty::result(Ty(Ty::Text), Ty::variant(builtinEnumName(impl, "RegexError"), ""));
    return result;
  }
  // P0-3：`json_decode::<T>(text)` —— derive Json 的解码方向。
  //
  // 为什么是内建 + 显式类型实参而不是 trait 方法：trait 方法的第一个形参必须是
  // `self: Self`，而「从文本造一个 T」根本没有接收者。显式类型实参是这个语言里
  // 已有的写法（`channel::<Text>(16)`），不需要新语法，也不靠上下文猜类型。
  if (name == "json_decode" && !scope.count(name) && !impl.fnSig.count(name)) {
    if (argc != 1)
      throw impl.err(DiagCode::WrongArgCount, "json_decode 需要一个 Text 参数", e.line)
          .withHint("写成 `json_decode::<Point>(text)`");
    if (callee.typeArgs.size() != 1)
      throw impl.err(DiagCode::TypeArgMismatch,
                     "json_decode 需要一个显式类型实参：要解成哪个类型", e.line)
          .withHint("写成 `json_decode::<Point>(text)`；目标类型必须 derive Json");
    const Ty textType(Ty::Text);
    if (implInfer(impl, e.argAt(0), scope, &textType).kind != Ty::Text)
      throw impl.err(DiagCode::ArgTypeMismatch, "json_decode 的参数需要 Text", e.line)
          .withHint("先 `fs_read` / `text_from_bytes` 拿到 Text");
    const Ty target = impl.resolve(callee.typeArgs[0]);
    if (target.kind != Ty::Variant && target.kind != Ty::Payload)
      throw impl.err(DiagCode::ArgTypeMismatch,
                     "json_decode 只能解成 derive Json 的具名枚举：" + target.displayName(), e.line)
          .withHint("给目标枚举加 `derive Json`；标量用 text_to_int / text_to_float");
    if (!impl.traitMethods.count({"Json", typeKey(impl.typeRef(target, e.line))}))
      throw impl.err(DiagCode::ArgTypeMismatch,
                     "类型 " + target.displayName() + " 没有 derive Json", e.line)
          .withHint("在枚举声明行尾写 `derive Json`；被嵌套的枚举也要写");
    result = Ty::result(target, Ty::variant(builtinEnumName(impl, "JsonDecodeError"), ""));
    return result;
  }
  if (isIoBuiltinName(name)) {
    // 能力规则：I/O 内建只能在带了对应能力形参的函数里调 —— 没有能力形参的
    // 函数是纯的，这不是约定而是编译器保证（ROADMAP 2.1）。
    // 能力的**值**从形参来，所以这里查的是当前函数的形参表。
    const std::string capability = capabilityOfIoBuiltin(name);
    if (impl.currentFn != nullptr && !fnHasCapability(*impl.currentFn, capability)) {
      // 提示里的形参名按能力取：写 `fs: Env` 会让人以为环境变量存在文件系统里。
      const std::string paramName = capability == "Console" ? "out" :
                                     capability == "Env" ? "env" :
                                     capability == "Process" ? "proc" :
                                     capability == "Clock" ? "clock" :
                                     capability == "Net" ? "net" : "fs";
      throw impl.err(DiagCode::ImpureCall,
                     "纯函数 " + impl.currentFn->name + " 不能调用 " + name + "：它要 " + capability, e.line)
          .withHint("给 " + impl.currentFn->name + " 加一个 " + capability +
                    " 形参（写 `" + impl.currentFn->name + "(…, " +
                    paramName + ": " + capability +
                    ")`），再把它传进来；没有能力形参的函数保持纯");
    }
    if (name == "replay_fs" || name == "replay_console") {
      // `replay_fs(磁带路径) -> Fs` / `replay_console(磁带路径) -> Console`。
      // 它们返回能力值，所以只能出现在能拿到对应能力的地方；example 的调用
      // 表达式按所属函数的形参表检查（checkExample 把 currentFn 设成 owner）。
      if (argc != 1)
        throw impl.err(DiagCode::WrongArgCount, name + " 需要 1 个参数", e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(0), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的磁带路径需要 Text", e.line);
      result = Ty::capability(name == "replay_fs" ? "Fs" : "Console");
      return result;
    }
    if (name == "http_serve" || name == "http_serve_with_fs" || name == "http_serve_tls" || name == "http_serve_tls_with_fs") {
      const bool withFs = name == "http_serve_with_fs" || name == "http_serve_tls_with_fs";
      const bool tls = name == "http_serve_tls" || name == "http_serve_tls_with_fs";
      const size_t offset = (withFs ? 1 : 0) + (tls ? 2 : 0);
      if (argc != 5 + offset) throw impl.err(DiagCode::WrongArgCount, name + " 的参数个数不正确", e.line);
      const Ty netType = implInfer(impl, e.argAt(0), scope);
      if (!capabilityIs(netType, "Net"))
        throw impl.err(DiagCode::ArgTypeMismatch, "http_serve 的第一个参数需要 Net", e.line);
      const Ty textType(Ty::Text), intType(Ty::Int);
      if (withFs && !capabilityIs(implInfer(impl, e.argAt(1), scope), "Fs"))
        throw impl.err(DiagCode::ArgTypeMismatch, "http_serve_with_fs 的第二个参数需要 Fs", e.line);
      if (withFs) requireCallerCapabilities(impl, {Ty::capability("Fs")}, name, e.line);
      if (tls) {
        const Ty bytes(Ty::Bytes);
        for (size_t i : {size_t{1} + (withFs ? 1 : 0), size_t{2} + (withFs ? 1 : 0)})
          if (implInfer(impl, e.argAt(i), scope, &bytes).kind != Ty::Bytes)
            throw impl.err(DiagCode::ArgTypeMismatch, name + " 的证书和密钥需要 Bytes", e.line);
      }
      if (implInfer(impl, e.argAt(1 + offset), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "http_serve 的 host 需要 Text", e.line);
      for (size_t i : {size_t{2} + offset, size_t{3} + offset})
        if (implInfer(impl, e.argAt(i), scope, &intType).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, "http_serve 的 port 和 max_requests 需要 Int", e.line);
      const Ty actual = implInfer(impl, e.argAt(4 + offset), scope);
      if (actual.kind != Ty::Closure || actual.params.size() != 1 + (withFs ? 1 : 0) || !actual.ret ||
          (withFs && !capabilityIs(actual.params.front(), "Fs")))
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的 handler 签名不正确", e.line);
      const Ty &request = actual.params.back();
      const Ty &reply = *actual.ret;
      auto requireRecord = [&](const Ty &type, const char *variant, const std::vector<Ty> &fields,
                               const std::vector<std::string> &names) {
        const auto declaration = impl.enumNames.find(type.enumName);
        if ((type.kind != Ty::Variant && type.kind != Ty::Payload) || declaration == impl.enumNames.end() ||
            !impl.program.decls[declaration->second].en.typeParams.empty() ||
            !impl.program.decls[declaration->second].en.genericOrigin.empty())
          throw impl.err(DiagCode::ArgTypeMismatch, std::string("http_serve 的 ") + variant + " 必须是具体记录", e.line);
        const auto found = impl.variantInfo.find({type.enumName, variant});
        if (impl.enumVariants(type.enumName).size() != 1 || found == impl.variantInfo.end() ||
            found->second.fields.size() != fields.size() || found->second.fieldNames != names)
          throw impl.err(DiagCode::ArgTypeMismatch, std::string("http_serve 的 ") + variant + " 声明形状不正确", e.line);
        for (size_t i = 0; i < fields.size(); ++i)
          if (!resultCompatible(found->second.fields[i], fields[i]))
            throw impl.err(DiagCode::ArgTypeMismatch, std::string("http_serve 的 ") + variant + " 字段类型不正确", e.line);
      };
      requireRecord(request, "HttpRequest", {textType, textType, Ty::list(textType), Ty(Ty::Bytes)},
                    {"method", "target", "headers", "body"});
      requireRecord(reply, "HttpReply", {intType, Ty::list(textType), Ty(Ty::Bytes)},
                    {"status", "headers", "body"});
      const std::string errorName = builtinEnumName(impl, tls ? "TlsServeError" : "NetError");
      const std::vector<std::string> errorVariants = tls ? std::vector<std::string>{"ListenFailed", "Configuration", "AcceptFailed", "Cancelled"}
          : std::vector<std::string>{"BindFailed", "ConnectFailed", "ResolveFailed", "AcceptFailed",
                                    "SendFailed", "RecvFailed", "Closed", "InvalidHandle",
                                    "PermissionDenied", "Cancelled"};
      if (impl.enumVariants(errorName).size() != errorVariants.size())
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的 NetError 声明形状不正确", e.line);
      for (const auto &variant : errorVariants) {
        const auto found = impl.variantInfo.find({errorName, variant});
        if (found == impl.variantInfo.end() || !found->second.fields.empty())
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 的 NetError 变体不正确", e.line);
      }
      // The bridge emits the actual module's layouts after schema validation;
      // protocol DTOs need not share a caller-local nominal enum identity.
      result = Ty::result(intType, Ty::variant(errorName, ""));
      return result;
    }
    if (isHttpBuiltinName(name)) {
      // 6.2 的 HTTP 客户端（specs/stdlib2-design.md §4 定下的接口形状）：
      //   http_get(net, url)                      -> Result<HttpResponse, HttpError>
      //   http_post(net, url, body, content_type) -> Result<HttpResponse, HttpError>
      //   fake_net_response(net, url, response)   -> Net
      // 两个枚举由 `parser.cpp` 按需注入（见到这三个名字或两个类型名）。
      const size_t want = name == "fake_net_response" ? 3 : (name == "http_post" ? 4 : 2);
      if (argc != want)
        throw impl.err(DiagCode::WrongArgCount,
                       name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                           std::to_string(argc) + " 个",
                       e.line);
      const Ty netType = implInfer(impl, e.argAt(0), scope);
      if (!capabilityIs(netType, "Net"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Net 能力，给的是 " + netType.displayName(),
                       e.line)
            .withHint("Net 从函数的形参表里来：`fn fetch(net: Net, url: Text)`，"
                      "由 main 往下传");
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的 URL 需要 Text", e.line);
      const std::string okName = builtinEnumName(impl, "HttpResponse");
      const std::string errName = builtinEnumName(impl, "HttpError");
      if (name == "fake_net_response") {
        // 第三个参数必须是一个真的 `HttpResponse` 值：预置表的键是「谁回答的」，
        // 值就是这个单变体的三个字段，写错类型到了发射器就没有字段可拆。
        const Ty response = implInfer(impl, e.argAt(2), scope);
        const bool isResponse =
            (response.kind == Ty::Variant || response.kind == Ty::Payload) &&
            response.enumName == okName;
        if (!isResponse)
          throw impl.err(DiagCode::ArgTypeMismatch,
                         "fake_net_response 的第三个参数需要 HttpResponse，给的是 " +
                             response.displayName(),
                         e.line)
              .withHint("造一个：`HttpResponse.HttpResponse(200, [\"Content-Type: text/plain\"], "
                        "\"hi\")`");
        result = Ty::capability("Net");
        return result;
      }
      if (name == "http_post") {
        if (implInfer(impl, e.argAt(2), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch, "http_post 的正文需要 Text", e.line);
        if (implInfer(impl, e.argAt(3), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch,
                         "http_post 的 content_type 需要 Text", e.line)
              .withHint("写 `\"text/plain\"` 或 `\"application/json\"`：它进 Content-Type 头");
      }
      result = Ty::result(Ty::variant(okName, ""), Ty::variant(errName, ""));
      return result;
    }
    if (name == "fs_read" || name == "fs_read_bytes") {
      // `fs_read(fs, path) -> Result<Text, IoError>`
      // `fs_read_bytes(fs, path) -> Result<Bytes, IoError>`
      // 两者只差结果的类型：`fs_read` 会拒绝非 UTF-8，`fs_read_bytes` 原样返回。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, name + " 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的路径需要 Text", e.line);
      result = Ty::result(name == "fs_read" ? Ty(Ty::Text) : Ty(Ty::Bytes),
                          Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return result;
    }
    if (name == "fs_write" || name == "fs_append") {
      // `fs_write(fs, path, text) -> Result<Unit, IoError>`
      if (argc != 3)
        throw impl.err(DiagCode::WrongArgCount, name + " 需要 3 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的路径需要 Text", e.line);
      if (implInfer(impl, e.argAt(2), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的内容需要 Text", e.line);
      result = Ty::result(Ty(Ty::Unit), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return result;
    }
    if (name == "fs_list") {
      // `fs_list(fs, dir) -> Result<List<Text>, IoError>`
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "fs_list 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_list 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "fs_list 的目录需要 Text", e.line);
      result = Ty::result(Ty::list(Ty(Ty::Text)), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return result;
    }
    if (name == "fs_exists") {
      // `fs_exists(fs, path) -> Bool`：唯一一个不返回 `Result` 的文件函数
      // （「存在吗」这个问题本身不失败），照 ROADMAP 表格。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "fs_exists 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_exists 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "fs_exists 的路径需要 Text", e.line);
      result = Ty(Ty::Bool);
      return result;
    }
    if (name == "fs_open_read" || name == "fs_open_write" || name == "fs_open_append") {
      // `fs_open_read(fs, path)  -> Result<FileReader, IoError>`
      // `fs_open_write(fs, path) -> Result<FileWriter, IoError>`（覆盖）
      // `fs_open_append(fs, path)-> Result<FileWriter, IoError>`（创建/追加）
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, name + " 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的路径需要 Text", e.line);
      result = Ty::result(Ty::resource(name == "fs_open_read" ? "FileReader" : "FileWriter"),
                          Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return result;
    }
    if (name == "fs_read_chunk") {
      // `fs_read_chunk(fs, reader, max_bytes) -> Result<Bytes, IoError>`
      if (argc != 3)
        throw impl.err(DiagCode::WrongArgCount, "fs_read_chunk 需要 3 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_read_chunk 的第一个参数需要 Fs 能力，给的是 " +
                           fsType.displayName(),
                       e.line);
      const Ty reader = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(reader, "FileReader"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_read_chunk 的第二个参数需要 FileReader，给的是 " +
                           reader.displayName(),
                       e.line)
            .withHint("读句柄来自 fs_open_read：`let reader = fs_open_read(fs, path)`");
      if (implInfer(impl, e.argAt(2), scope).kind != Ty::Int)
        throw impl.err(DiagCode::ArgTypeMismatch, "fs_read_chunk 的上限需要 Int", e.line);
      result = Ty::result(Ty(Ty::Bytes), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return result;
    }
    if (name == "fs_read_line") {
      // `fs_read_line(fs, reader) -> Result<Option<Text>, IoError>`
      // EOF 是 `Ok(None)`、空行是 `Ok(Some(""))`；两者必须分开。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "fs_read_line 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_read_line 的第一个参数需要 Fs 能力，给的是 " +
                           fsType.displayName(),
                       e.line);
      const Ty reader = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(reader, "FileReader"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_read_line 的第二个参数需要 FileReader，给的是 " +
                           reader.displayName(),
                       e.line)
            .withHint("读句柄来自 fs_open_read：`let reader = fs_open_read(fs, path)`");
      result = Ty::result(Ty::option(Ty(Ty::Text)), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return result;
    }
    if (name == "fs_write_bytes") {
      // `fs_write_bytes(fs, writer, bytes) -> Result<Unit, IoError>`
      if (argc != 3)
        throw impl.err(DiagCode::WrongArgCount, "fs_write_bytes 需要 3 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_write_bytes 的第一个参数需要 Fs 能力，给的是 " +
                           fsType.displayName(),
                       e.line);
      const Ty writer = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(writer, "FileWriter"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_write_bytes 的第二个参数需要 FileWriter，给的是 " +
                           writer.displayName(),
                       e.line)
            .withHint("写句柄来自 fs_open_write / fs_open_append："
                      "`let writer = fs_open_write(fs, path)`");
      const Ty bytesType = implInfer(impl, e.argAt(2), scope);
      if (bytesType.kind != Ty::Bytes)
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_write_bytes 的负载需要 Bytes，给的是 " + bytesType.displayName(),
                       e.line)
            .withHint("文本先过 text_bytes：`fs_write_bytes(fs, writer, text_bytes(s))`");
      result = Ty::result(Ty(Ty::Unit), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return result;
    }
    if (name == "fs_close") {
      // `fs_close(fs, handle) -> Unit`：Reader 或 Writer 都接受；幂等，
      // 所以和 `net_close` 一样不为「关不上」开错误支。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "fs_close 需要 2 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_close 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty handle = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(handle, "FileReader") && !resourceIs(handle, "FileWriter"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_close 的第二个参数需要 FileReader 或 FileWriter，给的是 " +
                           handle.displayName(),
                       e.line)
            .withHint("fs_close 只关文件句柄：`fs_close(fs, reader)` / "
                      "`fs_close(fs, writer)`；网络句柄用 net_close");
      result = Ty(Ty::Unit);
      return result;
    }
    if (name == "fs_remove" || name == "fs_mkdir" || name == "fs_stat") {
      // `fs_remove(fs, path) -> Result<Unit, IoError>`
      // `fs_mkdir(fs, path)  -> Result<Unit, IoError>`
      // `fs_stat(fs, path)   -> Result<FileStat, IoError>`
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount,
                       name + " 需要 2 个参数，给了 " + std::to_string(argc) + " 个",
                       e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, name + " 的路径需要 Text", e.line);
      result = Ty::result(name == "fs_stat" ? Ty::variant(builtinEnumName(impl, "FileStat"), "") : Ty(Ty::Unit),
                          Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return result;
    }
    if (name == "fs_rename") {
      // `fs_rename(fs, from, to) -> Result<Unit, IoError>`
      if (argc != 3)
        throw impl.err(DiagCode::WrongArgCount, "fs_rename 需要 3 个参数", e.line);
      const Ty fsType = implInfer(impl, e.argAt(0), scope);
      if (!fsType.isCapability() || fsType.displayName() != "Fs")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "fs_rename 的第一个参数需要 Fs 能力，给的是 " + fsType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      for (size_t i = 1; i < argc; ++i)
        if (implInfer(impl, e.argAt(i), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch, "fs_rename 的路径需要 Text", e.line);
      result = Ty::result(Ty(Ty::Unit), Ty::variant(builtinEnumName(impl, "IoError"), ""));
      return result;
    }
    if (isNetBuiltinName(name)) {
      // ROADMAP 6.2 的七个网络内建。签名照 specs/net-design.md §2：
      //   net_listen(net, host, port)        -> Result<Listener, NetError>
      //   net_local_port(net, listener)      -> Result<Int, NetError>
      //   net_accept(net, listener)          -> Result<Connection, NetError>
      //   net_connect(net, host, port)       -> Result<Connection, NetError>
      //   net_send(net, conn, bytes)         -> Result<Int, NetError>
      //   net_recv(net, conn, max_bytes)     -> Result<Bytes, NetError>
      //   net_close(net, listener|conn)      -> Unit（幂等，不为不会改变决策的失败开错误支）
      const size_t want = name == "net_listen" || name == "net_connect" ? 3
                          : name == "net_local_port" || name == "net_accept" ||
                                  name == "net_close" ? 2
                                                            : 3;
      if (argc != want)
        throw impl.err(DiagCode::WrongArgCount,
                       name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                           std::to_string(argc) + " 个",
                       e.line);
      const Ty netType = implInfer(impl, e.argAt(0), scope);
      if (!capabilityIs(netType, "Net"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Net 能力，给的是 " + netType.displayName(),
                       e.line)
            .withHint("Net 从函数的形参表里来：`fn serve(net: Net)`，由 main 往下传");
      const Ty textType(Ty::Text);
      const Ty errorType = Ty::variant(builtinEnumName(impl, "NetError"), "");
      if (name == "net_listen" || name == "net_connect") {
        if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 的主机需要 Text", e.line);
        if (implInfer(impl, e.argAt(2), scope).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, name + " 的端口需要 Int", e.line);
        result = Ty::result(Ty::resource(name == "net_listen" ? "Listener" : "Connection"),
                            errorType);
        return result;
      }
      if (name == "net_local_port" || name == "net_accept") {
        const Ty handle = implInfer(impl, e.argAt(1), scope);
        if (!resourceIs(handle, "Listener"))
          throw impl.err(DiagCode::ArgTypeMismatch,
                         name + " 的第二个参数需要 Listener，给的是 " + handle.displayName(),
                         e.line)
              .withHint("监听句柄来自 net_listen：`let listener = net_listen(net, host, port)`");
        result = name == "net_local_port" ? Ty::result(Ty(Ty::Int), errorType)
                                          : Ty::result(Ty::resource("Connection"), errorType);
        return result;
      }
      if (name == "net_close") {
        // 两个内建资源类型共用同一个关闭原语；别的类型报 T0414（设计稿 §2）。
        const Ty handle = implInfer(impl, e.argAt(1), scope);
        if (!handle.isResource())
          throw impl.err(DiagCode::ArgTypeMismatch,
                         "net_close 的第二个参数需要 Listener 或 Connection，给的是 " +
                             handle.displayName(),
                         e.line)
              .withHint("net_close 只关网络句柄：`net_close(net, listener)` / "
                        "`net_close(net, conn)`");
        result = Ty(Ty::Unit);
        return result;
      }
      const Ty conn = implInfer(impl, e.argAt(1), scope);
      if (!resourceIs(conn, "Connection"))
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第二个参数需要 Connection，给的是 " + conn.displayName(),
                       e.line)
            .withHint("连接句柄来自 net_accept / net_connect");
      if (name == "net_send") {
        const Ty bytesType = implInfer(impl, e.argAt(2), scope);
        if (bytesType.kind != Ty::Bytes)
          throw impl.err(DiagCode::ArgTypeMismatch,
                         "net_send 的负载需要 Bytes，给的是 " + bytesType.displayName(),
                         e.line)
              .withHint("文本先过 text_bytes：`net_send(net, conn, text_bytes(response))`");
        result = Ty::result(Ty(Ty::Int), errorType);
        return result;
      }
      if (implInfer(impl, e.argAt(2), scope).kind != Ty::Int)
        throw impl.err(DiagCode::ArgTypeMismatch, "net_recv 的上限需要 Int", e.line);
      result = Ty::result(Ty(Ty::Bytes), errorType);
      return result;
    }
    if (name == "env_get") {
      // `env_get(env, name) -> Option<Text>`（ROADMAP 7.6）。
      //
      // 1.9 起 `env_get` 返回 `Option<Text>`，7.6 只改**第一个参数**：`Env` 从
      // 占位名变成真能力。旧的一参数写法要报 T0413 并写明新写法 ——
      // 和 1.9 处理 `list_get` / `text_to_int` 那批「旧参数个数」是同一套流程。
      if (argc == 1)
        throw impl.err(DiagCode::WrongArgCount, "env_get 参数数量错误", e.line)
            .withHint("新写法：env_get(env, name) 返回 Option<Text>；`Env` 现在是能力形参"
                      "（specs/automation-design.md §3）");
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "env_get 参数数量错误", e.line);
      const Ty envType = implInfer(impl, e.argAt(0), scope);
      if (!envType.isCapability() || envType.displayName() != "Env")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "env_get 的第一个参数需要 Env 能力，给的是 " + envType.displayName(),
                       e.line)
            .withHint("env_get(env, name)：`Env` 从 7.6 起是能力形参，从函数的形参表里来");
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "env_get 的名字需要 Text", e.line);
      result = Ty::option(Ty(Ty::Text));
      return result;
    }
    if (name == "run_process") {
      // `run_process(proc, command) -> Result<ProcessOutput, ProcessError>`
      // （ROADMAP 4.5）。退出码在 `ProcessOutput.code` 里、**不是** `Err`
      // ——非零退出码是被调用程序的正常回答，见 specs/stdlib2-design.md §2.2。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "run_process 需要 2 个参数", e.line);
      const Ty procType = implInfer(impl, e.argAt(0), scope);
      if (!procType.isCapability() || procType.displayName() != "Process")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       "run_process 的第一个参数需要 Process 能力，给的是 " +
                           procType.displayName(),
                       e.line);
      const Ty textType(Ty::Text);
      if (implInfer(impl, e.argAt(1), scope, &textType).kind != Ty::Text)
        throw impl.err(DiagCode::ArgTypeMismatch, "run_process 的命令需要 Text", e.line);
      result = Ty::result(Ty::variant(builtinEnumName(impl, "ProcessOutput"), ""),
                          Ty::variant(builtinEnumName(impl, "ProcessError"), ""));
      return result;
    }
    if (name == "now_seconds" || name == "now_millis" || name == "sleep_seconds" ||
        name == "format_time") {
      // ROADMAP 4.5 的时钟：第一个形参一律是 `Clock` 能力（specs/stdlib2-design.md §3）。
      const size_t want = name == "sleep_seconds" ? 2 : (name == "format_time" ? 3 : 1);
      if (argc != want)
        throw impl.err(DiagCode::WrongArgCount,
                       name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                           std::to_string(argc) + " 个",
                       e.line);
      const Ty clockType = implInfer(impl, e.argAt(0), scope);
      if (!clockType.isCapability() || clockType.displayName() != "Clock")
        throw impl.err(DiagCode::ArgTypeMismatch,
                       name + " 的第一个参数需要 Clock 能力，给的是 " +
                           clockType.displayName(),
                       e.line);
      for (size_t i = 1; i < argc; ++i) implInfer(impl, e.argAt(i), scope);
      if (name == "sleep_seconds") {
        if (implInfer(impl, e.argAt(1), scope).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, "sleep_seconds 的秒数需要 Int", e.line);
        // 返回睡醒之后的读数（Unix 秒），不是 Unit：语言没有语句位置的 Unit 调用，
        // 返回 Unit 的话 `sleep` 只能当尾部表达式用（runtime/clock.h 有完整理由）。
        result = Ty(Ty::Int);
      } else if (name == "format_time") {
        if (implInfer(impl, e.argAt(1), scope).kind != Ty::Int)
          throw impl.err(DiagCode::ArgTypeMismatch, "format_time 的时刻需要 Int（Unix 秒）",
                         e.line);
        const Ty textType(Ty::Text);
        if (implInfer(impl, e.argAt(2), scope, &textType).kind != Ty::Text)
          throw impl.err(DiagCode::ArgTypeMismatch, "format_time 的格式串需要 Text", e.line);
        result = Ty::result(Ty(Ty::Text), Ty::variant(builtinEnumName(impl, "TimeError"), ""));
      } else {
        result = Ty(Ty::Int);
      }
      return result;
    }
    if (name == "read_line") {
      // `read_line(in: Console) -> Option<Text>`：输入结束是 `None`，
      // 空行是 `Some("")` —— 这两个必须分开。
      if (argc != 1)
        throw impl.err(DiagCode::WrongArgCount, "read_line 需要 1 个参数", e.line);
      for (size_t i = 0; i < argc; ++i) implInfer(impl, e.argAt(i), scope);
      result = Ty::option(Ty(Ty::Text));
      return result;
    }
    if (name == "eprintln") {
      // `eprintln(out: Console, text: Text) -> Unit`：和 `println` 一样，
      // 只是目标流是 stderr。`Console` 一个能力同时管 stdout 和 stderr，
      // 所以不新增能力名。
      if (argc != 2)
        throw impl.err(DiagCode::WrongArgCount, "eprintln 需要 2 个参数", e.line);
      const Ty textType(Ty::Text);
      for (size_t i = 0; i < argc; ++i) {
        const Ty arg = implInfer(impl, e.argAt(i), scope);
        rejectPrintedResource(impl, arg, e.line);
        rejectPrintedHandle(impl, arg, e.line);
      }
      result = Ty(Ty::Unit);
      return result;
    }
    for (size_t i = 0; i < argc; ++i) {
      const Ty arg = implInfer(impl, e.argAt(i), scope);
      rejectPrintedResource(impl, arg, e.line);
      rejectPrintedHandle(impl, arg, e.line);
      // 6.1 规则十：句柄不能打印 —— 打印它会暴露对象身份（I7）。
      if (containsTaskResource(arg)) {
        throw impl.err(DiagCode::ResourceEscapes,
                       "任务句柄不能打印", e.line)
            .withHint("先 join 出结果，打印那个值");
      }
    }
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
  if (f.typeParams.size() != callee.typeArgs.size())
    throw impl.genericErr(DiagCode::TypeArgMismatch, "泛型函数 " + name + " 的类型实参个数不对", e.line,
                          "按声明写全类型实参；也可以一个都不写，让实参把类型推出来");
  for (size_t i = 0; i < f.typeParams.size(); ++i) {
    impl.resolve(callee.typeArgs[i]);
    bindings[f.typeParams[i].name] = callee.typeArgs[i];
  }
    }
    if (argc > f.params.size()) throw impl.genericErr(DiagCode::WrongArgCount, "泛型函数 " + name + " 的参数个数不对", e.line,
                                                      "按声明传参：" + std::to_string(f.params.size()) + " 个形参，给了 " + std::to_string(argc) + " 个");
    if (callee.typeArgs.empty()) for (size_t i = 0; i < argc; ++i) {
  const Ty actual = implInfer(impl, e.argAt(i), scope);
  const auto &pattern = f.params[i].ty;
  if (pattern.name == "Result" && actual.isPlaceholderResult() && e.argAt(i).resultTag != 0) {
    const bool ok = e.argAt(i).resultTag > 0;
    impl.bind(pattern.args.at(ok ? 0 : 1), ok ? *actual.ok : *actual.err, bindings, f.typeParams, e.line);
  } else impl.bind(pattern, actual, bindings, f.typeParams, e.line);
    }
    std::vector<TypeRef> args;
    for (const auto &p : f.typeParams) {
  if (!bindings.count(p.name)) throw impl.genericErr(DiagCode::UnknownType, "推不出类型参数 " + p.name + " 的具体类型", e.line,
                                                     "显式写 f::<Int>(…)；形参里出现两次的类型参数要靠调用处对上");
  args.push_back(bindings.at(p.name));
    }
    const auto index = impl.instantiate(name, args, false, e.line);
    callee.text = impl.program.decls[index].fn.name;
    if (callee.sourceText.empty()) callee.sourceText = name;
  } else if (!callee.typeArgs.empty()) {
    bool specialized = false;
    for (const auto &d : impl.program.decls)
  if (d.kind == Decl::Fn && d.fn.name == name && !d.fn.genericOrigin.empty()) specialized = true;
    if (!specialized) throw impl.genericErr(DiagCode::ArgTypeMismatch, "函数 " + name + " 不是泛型的，不能写类型实参", e.line,
                                            "去掉 ::<…>；或者把这个函数声明成泛型函数");
  }
  auto fn = impl.fnSig.find(callee.text);
  if (fn == impl.fnSig.end()) {
    throw impl.err(DiagCode::UnknownFunction, "没有定义的函数 " + name, e.line);
  }
  // 规则三（4.1）：调用外部函数（`extern fn`）碰外部世界，所以当前函数必须在
  // 形参表里带了 `Foreign`——和 I/O 内建要 `Fs` / `Console` 是同一条思路。
  // 没有 `Foreign` 形参的函数是纯的，它的例子一定可重放，不能在里边调 C 库。
  bool external = false;
  for (const Decl &d : impl.program.decls)
    if (d.kind == Decl::External && d.ext.fn.name == callee.text) { external = true; break; }
  if (external && impl.currentFn != nullptr && !fnHasCapability(*impl.currentFn, "Foreign")) {
    throw impl.err(DiagCode::ForeignCallWithoutCapability,
                   "纯函数 " + impl.currentFn->name + " 不能调用外部函数 " + name +
                       "：它要 `Foreign`",
                   e.line)
        .withHint("给 " + impl.currentFn->name + " 加一个 `Foreign` 形参（写 `" +
                  impl.currentFn->name + "(ffi: Foreign, …)`）再往下传，"
                  "或者把这一步移到已经有 `Foreign` 的 `main` 里");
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
    // 6.1 规则五：句柄作为实参往下传，算「用过」——由被调方接住并 join。
    if (pt.kind == Ty::Task && e.argAt(i).kind == ExprKind::Ident &&
        impl.taskHandles.count(e.argAt(i).text))
      impl.consumedTasks.insert(e.argAt(i).text);
    // Result 的实参按「标签 + 值」比:Ok(3) 能喂给 Result<Int, E>。
    if (!resultCompatible(at, pt)) {
      throw impl.err(DiagCode::ArgTypeMismatch,
                     name + " 的第 " + std::to_string(i + 1) + " 个参数应该是 " +
                         pt.displayName() + "，给的是 " + at.displayName(),
                     e.line);
    }
  }
  requireCallerCapabilities(impl, params, callee.sourceText.empty() ? name : callee.sourceText, e.line);
  result = fn->second.ret;
  return result;
}

}  // namespace thesis::types_detail
