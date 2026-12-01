#include "thesis/types_internal.h"
#include <cctype>

namespace thesis::types_detail {

namespace {
bool containsScopedResource(const Ty &type) {
  if (type.isResource()) return true;
  if (type.kind == Ty::Result) return type.ok && containsScopedResource(*type.ok);
  if (type.kind == Ty::Option) return type.element && containsScopedResource(*type.element);
  return false;
}
}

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

Ty implInfer(Impl &impl, Expr &e, const Scope &scope, const Ty *expected) {  Ty result(Ty::Unit);
  switch (e.kind) {
    case ExprKind::Int:
      result = Ty(Ty::Int);
      break;
    case ExprKind::Float:
      result = Ty(Ty::Float);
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
    case ExprKind::For:
      result = inferCollectionFor(impl, e, scope);
      break;
    case ExprKind::Tuple: {
      // 字段类型逐个推；能和期望类型对上时把期望传给对应字段（`(None, 1)` 靠它定 None）。
      std::vector<Ty> fields;
      fields.reserve(e.children.size());
      for (size_t i = 0; i < e.children.size(); ++i) {
        const Ty *fieldExpected =
            expected && expected->kind == Ty::Tuple && expected->fields.size() == e.children.size()
                ? &expected->fields[i]
                : nullptr;
        fields.push_back(implInfer(impl, e.children[i], scope, fieldExpected));
      }
      result = Ty::tuple(std::move(fields));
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
      // 资源句柄不能当列表元素（specs/net-design.md §1）：列表会活得比句柄长。
      if (elem.isResource()) {
        throw impl.err(DiagCode::ResourceEscapes,
                       "资源句柄 " + elem.displayName() + " 不能放进列表", e.line)
            .withHint("句柄只能出现在 let、形参、实参和 match 绑定位置；"
                      "列表会活得比句柄的作用域长，`net_close` 就找不到唯一的调用点");
      }
      if (elem.isForeignHandle()) {
        throw impl.err(DiagCode::ForeignHandleMisplaced,
                       "C 句柄 ForeignHandle 不能放进列表", e.line)
            .withHint("句柄是不透明指针，不能装进集合；要保存一组 C 对象，"
                      "让 C 侧管理数组，thesis 侧只留普通数据");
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
      if (base.kind != Ty::Variant && base.kind != Ty::Payload) {
        throw impl.err(DiagCode::ProjNotStruct,
                       base.displayName() + " 没有字段 " + e.text + " 可以取", e.line)
            .withHint("字段投影只对恰好有一个变体的枚举有效；多变体枚举请用 match");
      }
      const auto &variants = impl.enumVariants(base.enumName);
      if (variants.size() != 1) {
        throw impl.err(DiagCode::ProjNotStruct,
                       "不能直接读取 " + base.enumName + "." + e.text +
                           "：这个枚举有 " + std::to_string(variants.size()) + " 个变体", e.line)
            .withHint("多变体枚举必须先用 match 解构，已知构造出的具体变体也不能直接投影");
      }
      const std::string &variant = variants.front().name;
      const auto it = impl.variantInfo.find({base.enumName, variant});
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
      // A named record parameter only carried its enum identity. Record the sole
      // variant on this expression for field layout lookup, without changing its signature.
      e.childAt(0).ty.variantName = variant;
      result = fields[idx];
      break;
    }
    case ExprKind::Ident: {
      auto it = scope.find(e.text);
      if (it != scope.end()) {
        result = it->second;
        break;
      }
      if (e.text == "none" && !impl.fnSig.count(e.text)) {
        throw impl.err(DiagCode::NoneSpelling, "None 只有一种写法：这里写的是 `none`", e.line)
            .withHint("空值统一写成 `None`");
      }
      if (e.text == "None" && !impl.fnSig.count(e.text)) {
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
          // 顶层常量：内层优先是合法的，只提醒；别的同名（外层 let/形参）是错误。
          if (impl.globals.count(p.name) && !impl.localNames.count(p.name)) {
            impl.warnShadow(p.name, p.line);
          } else {
            throw impl.err(DiagCode::DuplicateName,
                           "闭包的参数 " + p.name + " 和外层已有的名字重复", p.line)
                .withHint("改一个名字：闭包里的参数和外面的 let、形参是两套作用域，但这里要求不重名");
          }
        }
        Ty pt = impl.resolve(p.ty);
        ps.push_back(pt);
        inner[p.name] = std::move(pt);
      }
      const Ty *bodyExpected = expected && expected->kind == Ty::Closure ? expected->ret.get() : nullptr;
      // Preserve the capability-escape diagnostic before checking the closure's
      // own effects. An outer capability is never an implicit closure parameter.
      std::set<std::string> explicitParameters;
      for (const auto &parameter : e.closureParams) explicitParameters.insert(parameter.name);
      std::function<void(const Expr &)> rejectCapabilityCapture = [&](const Expr &node) {
        const auto found = scope.find(node.text);
        if (node.kind == ExprKind::Ident && found != scope.end() &&
            found->second.isCapability() && !explicitParameters.count(node.text))
          throw impl.err(DiagCode::CapabilityEscapes,
                         "闭包不能捕获能力 " + found->second.displayName(), e.line)
              .withHint("能力只能往下传：把 " + found->second.displayName() +
                        " 作为形参直接传给需要的函数，不要拿进闭包；这样闭包保持纯");
        for (const auto &child : node.children) rejectCapabilityCapture(child);
      };
      rejectCapabilityCapture(e.childAt(0));
      FnDecl closureDeclaration;
      closureDeclaration.name = impl.currentFn ? impl.currentFn->name + " 的闭包" : "闭包";
      if (impl.currentFn) {
        closureDeclaration.hasIntent = impl.currentFn->hasIntent;
        closureDeclaration.intent = impl.currentFn->intent;
        closureDeclaration.modulePrefix = impl.currentFn->modulePrefix;
        closureDeclaration.typeParams = impl.currentFn->typeParams;
        closureDeclaration.line = impl.currentFn->line;
      }
      for (const auto &parameter : e.closureParams) {
        Param p;
        p.name = parameter.name;
        p.ty = parameter.ty;
        closureDeclaration.params.push_back(std::move(p));
      }
      Ty body;
      {
        struct CurrentFunction {
          Impl &impl;
          const FnDecl *previous;
          ~CurrentFunction() { impl.currentFn = previous; }
        } guard{impl, impl.currentFn};
        impl.currentFn = &closureDeclaration;
        body = implInfer(impl, e.childAt(0), inner, bodyExpected);
      }
      // 捕获 = 体里用到的、外层有而参数里没有的名字(以及不是函数名)。
      // 发射时要按这份清单建环境结构体,所以现在就得算出来。
      std::set<std::string> used;
      std::set<std::string> parameters;
      for (const auto &parameter : e.closureParams) parameters.insert(parameter.name);
      std::function<void(const Expr &, const std::set<std::string> &)> freeNames;
      freeNames = [&](const Expr &node, const std::set<std::string> &bound) {
        if (node.kind == ExprKind::Ident || node.kind == ExprKind::Assign) {
          if (!bound.count(node.text)) used.insert(node.text);
        }
        if (node.kind == ExprKind::Closure) {
          // Nested closures were already inferred. Propagate their true free
          // names, not their parameters or locally bound names.
          for (const auto &name : node.captures) if (!bound.count(name)) used.insert(name);
          return;
        }
        if (node.kind == ExprKind::Field) return;  // resolved enum/trait path; value fields are Proj
        if (node.kind == ExprKind::Match) {
          freeNames(node.childAt(0), bound);
          for (size_t i = 0; i < node.matchArms.size(); ++i) {
            auto branchBound = bound;
            for (const auto &name : node.matchArms[i].binders) if (name != "_") branchBound.insert(name);
            freeNames(node.childAt(i + 1), branchBound);
          }
          return;
        }
        if (node.kind == ExprKind::Block) {
          auto local = bound;
          for (const auto &child : node.children) {
            freeNames(child, local);
            if (child.kind == ExprKind::Bind) local.insert(child.text);
          }
          return;
        }
        if (node.kind == ExprKind::For) {
          auto bodyBound = bound;
          bodyBound.insert(node.text);
          if (!node.forValueName.empty()) bodyBound.insert(node.forValueName);
          for (const auto &child : node.children)
            freeNames(child, &child == &node.loopBody() ? bodyBound : bound);
          return;
        }
        for (const auto &child : node.children) freeNames(child, bound);
      };
      freeNames(e.childAt(0), parameters);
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
        if (!isParam && scope.count(kv.first) && used.count(kv.first)) {
          caps.push_back(kv.first);
          e.captureTypes.push_back(kv.second);
        }
      }
      // 规则二（逃逸）：闭包捕获一个能力，等于让授权活得比函数长。
      // `Fn` 值可以在函数返回之后还活着，所以这条路必须堵住（T0461）。
      for (const Ty &captured : e.captureTypes) {
        if (captured.isCapability()) {
          throw impl.err(DiagCode::CapabilityEscapes,
                         "闭包不能捕获能力 " + captured.displayName(), e.line)
              .withHint("能力只能往下传：把 " + captured.displayName() +
                        " 作为形参直接传给需要的函数，不要拿进闭包；这样闭包保持纯");
        }
        // 6.2：资源句柄同理。闭包可以活过函数返回，捕获句柄等于让
        // 「谁在什么时候关它」失去唯一的答案（specs/net-design.md §1）。
        if (captured.isResource()) {
          // 关句柄的函数名随资源种类不同（网络句柄 `net_close`、文件句柄
          // `fs_close`）；提示里写错名字会把人引到不存在的函数上。
          const std::string shown = captured.displayName();
          const char *close = shown.rfind("File", 0) == 0 ? "fs_close" : "net_close";
          throw impl.err(DiagCode::ResourceEscapes,
                         "闭包不能捕获资源句柄 " + captured.displayName(), e.line)
              .withHint("句柄只能出现在 let、形参、实参和 match 绑定位置："
                        "把 " + captured.displayName() +
                        " 作为形参直接传给需要的函数，用完 " + close);
        }
        // 6.1：句柄的寿命就是创建它的函数，闭包可以活得更久（T0475）。
        if (containsTaskResource(captured)) {
          throw impl.err(DiagCode::ResourceEscapes,
                         "闭包不能捕获任务句柄 " + captured.displayName(), e.line)
              .withHint("在创建任务的函数里 join 掉它；闭包只捕获普通值");
        }
        // specs/foreign-handle-design.md：闭包可以活过函数返回，捕获 C 句柄
        // 等于让「谁把它传回释放函数」没有答案。句柄只能顺着形参往下传。
        if (captured.isForeignHandle()) {
          throw impl.err(DiagCode::ForeignHandleMisplaced,
                         "闭包不能捕获 C 句柄 ForeignHandle", e.line)
              .withHint("把句柄作为形参直接传给需要的函数，用完传回释放函数；"
                        "闭包只捕获普通值");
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
      // 并发 B 期切片：通道句柄不能重新赋值。旧句柄没有析构函数，重新赋值
      // 会让它逃出「创建它的那个名字」——出口只能释放最后一个，前一个泄漏。
      if (it->second.isChannel()) {
        throw impl.err(DiagCode::ResourceEscapes,
                       "通道 " + e.text + " 不能重新赋值", e.line)
            .withHint("一个通道配一个名字；要换缓冲大小就再起一个 let");
      }
      if (containsScopedResource(it->second)) {
        throw impl.err(DiagCode::ResourceEscapes,
                       "资源绑定 " + e.text + " 不能重新赋值", e.line)
            .withHint("资源的关闭责任属于创建它的作用域；需要新资源时再声明一个 let，"
                      "不要把内层句柄赋给外层绑定");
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
      if (e.text == "-" && (t.kind == Ty::Int || t.kind == Ty::Float || t.kind == Ty::Decimal)) {
        result = Ty(t.kind);
      } else if (e.text == "-" && t.kind == Ty::Sized) {
        result = t;
      } else if (e.text == "not" && t.kind == Ty::Bool) {
        result = Ty(Ty::Bool);
      } else {
        throw impl.err(DiagCode::UnaryNotApplicable,
                       e.text + " 不能用在 " + t.displayName() + " 上", e.line);
      }
      break;
    }
    case ExprKind::Binary: {
      if (e.text == "==" || e.text == "!=") {
        result = inferEquality(impl, e, scope);
        break;
      }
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
    case ExprKind::Call:
      result = inferCall(impl, e, scope, expected);
      break;
    case ExprKind::Spawn: {
      // 规则二：`spawn` 只能写在 `let` 的初值位置。`spawnInitializer` 由
      // `checkStmt` 在推断那条初值之前设好，别的任何位置（实参、分支值、条件、
      // `const` 初值、循环体里的绑定、example）都还是 null → T0476。
      if (&e != impl.spawnInitializer) {
        throw impl.err(DiagCode::TaskNotConsumed,
                       "spawn 只能写在 let 的初值位置", e.line)
            .withHint("写成 `let 名字 = spawn f(实参)`；实参、分支值、条件、const 初值或 "
                      "example 里的 spawn 都不行");
      }
      // 规则一：值是 `Task<T>`，`T` 就是那次调用的返回类型 —— 不用注解。
      const Ty inner = implInfer(impl, e.childAt(0), scope);
      if (inner.isUnit()) {
        throw impl.err(DiagCode::TaskNotConsumed,
                       "被 spawn 的调用没有返回值（Unit），绑不住任务的结果", e.line)
            .withHint("spawn 一个返回 Unit 的调用没有意义：那一步本来就不产生值，直接调用它");
      }
      // 6.1 A 期只支持「直接调用一个用户函数」：任务的入口要能独立发射成一个
      // 只收 ctx 的 thunk，闭包/内建/外部函数没有这个形状（见 specs/verifications/PHASE-6.1.md）。
      const Expr &target = e.childAt(0).callee();
      bool external = false;
      for (const Decl &d : impl.program.decls)
        if (d.kind == Decl::External && d.ext.fn.name == target.text) { external = true; break; }
      if (target.kind != ExprKind::Ident || !impl.fnSig.count(target.text) || external) {
        throw impl.err(DiagCode::TaskNotConsumed,
                       "spawn 的操作数必须直接调用一个用户函数", e.line)
            .withHint("6.1 的任务入口只支持 `spawn 函数名(实参)`；闭包、内建和 `extern fn` "
                      "先写成一个普通用户函数再 spawn");
      }
      result = Ty::task(inner);
      break;
    }
    case ExprKind::Field: {
      Expr &target = e.childAt(0);
      if (target.kind == ExprKind::Ident && scope.count(target.text)) {
        e.kind = ExprKind::Proj;
        return implInfer(impl, e, scope, expected);
      }
      if (target.kind == ExprKind::Ident && impl.genericEnums.count(target.text)) {
        auto args = target.typeArgs.empty() ? e.typeArgs : target.typeArgs;
        if (args.empty() && expected && !expected->enumName.empty()) {
          const auto &en = impl.program.decls.at(impl.enumNames.at(expected->enumName)).en;
          if (en.genericOrigin == target.text) args = en.typeArgs;
        }
        const auto index = impl.instantiate(target.text, args, true, e.line);
        if (target.sourceText.empty()) target.sourceText = target.text;
        target.text = impl.program.decls[index].en.name;
        // Keep explicit arguments for source/example rendering.
      }
      if (target.kind != ExprKind::Ident) {
        throw impl.err(DiagCode::VariantPathExpected, "只有 枚举.变体 这种写法合法", e.line);
      }
      const std::string &enumName = target.text;
      if (enumName == "Option" && e.text == "None" && !impl.enumNames.count(enumName)) {
        throw impl.err(DiagCode::NoneSpelling, "None 只有一种写法：这里写的是 `Option.None`",
                       e.line)
            .withHint("表达式里的空值写成 `None`；`match` 的模式里才写 `Option.None`");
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
      //
      // 1.11：这是一条**提示**,不是错误。intent 是自然语言，而机器只能做
      // 「点名的变体没处理」这一种可判定推论；当成错误会让「intent 明确排除某支、
      // 代码用 otherwise 接住」这种正当写法编译不过（ROADMAP §6）。
      if (!builtin && !impl.quotedIntent(e.line).empty()) {
        std::string unhandled;
        for (const VariantDecl &v : impl.enumVariants(enumName)) {
          if (seen.count(v.name)) continue;
          if (!intentNamesVariant(impl.quotedIntent(e.line), v.name)) continue;
          if (!unhandled.empty()) unhandled += "、";
          unhandled += enumName + "." + v.name;
        }
        if (!unhandled.empty()) {
          impl.warnIntentContradiction(unhandled, e.line);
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

}  // namespace thesis::types_detail
