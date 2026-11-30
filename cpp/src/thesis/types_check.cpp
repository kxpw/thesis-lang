#include "thesis/types_internal.h"

namespace thesis::types_detail {

namespace {

/// 字节下标 → 码点下标（列按码点计，见 lexer.h）。
size_t codePointIndex(const std::string &s, size_t byteIndex) {
  size_t cp = 0;
  for (size_t i = 0; i < byteIndex && i < s.size(); ++cp) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) i += 1;
    else if ((c >> 5) == 0x6) i += 2;
    else if ((c >> 4) == 0xE) i += 3;
    else if ((c >> 3) == 0x1E) i += 4;
    else i += 1;
  }
  return cp;
}

/// 初值的类型是不是**只靠自己**就能推出来。多余标注的提示只在这种情况下发：
/// 空列表、空集合、裸 None 的类型来自上下文，删掉注解程序就编译不过——
/// 那不是「多余的标注」，是「必需的标注」。带调用的初值一律不莳。
bool typeComesFromNowhere(const Expr &e) {
  if (e.kind == ExprKind::Ident && e.text == "None") return true;
  if (e.kind == ExprKind::List && e.children.empty()) return true;
  if (e.kind == ExprKind::Call) return true;
  // `spawn` 的结果类型来自被调函数的返回类型，注解仍然是多余的。
  if (e.kind == ExprKind::Spawn) return true;
  // 分支表达式与闭包的类型可能带着未定的分支/参数，不冒险。
  if (e.kind == ExprKind::When || e.kind == ExprKind::Match) return true;
  if (e.kind == ExprKind::Closure) return true;
  return false;
}

}  // namespace

void Impl::warnShadow(const std::string &name, size_t line) {
  Warning w;
  w.file = program.file;
  w.line = line;
  w.col = 1;
  if (src) w.sourceLine = src->lineText(line);
  const auto it = globalConstLines.find(name);
  const size_t topLine = it == globalConstLines.end() ? 0 : it->second;
  w.message = "第 " + std::to_string(line) + " 行的 " + name + " 和顶层的 " + name +
              "（第 " + std::to_string(topLine) + " 行）同名，函数里用的是局部这个";
  w.hint = "内层优先；要读顶层那个常量就换一个名字，或者把它当参数传进来";
  warnings.push_back(std::move(w));
}

void Impl::warnIntentContradiction(const std::string &unhandled, size_t line) {
  const std::string message =
      "intent 提到了 " + unhandled + "，但 match 里没有单独写这一支";
  // 同一个 match 节点可能被推断两次（例如作为调用的被调用者），去重。
  for (const Warning &w : warnings) {
    if (w.code == DiagCode::IntentContradiction && w.line == line && w.message == message) return;
  }
  Warning w;
  w.code = DiagCode::IntentContradiction;
  w.message = message;
  w.hint = "补上这些分支，或者把 intent 改写成代码真正覆盖的范围";
  w.file = program.file;
  w.line = line;
  w.col = 1;
  if (src) w.sourceLine = src->lineText(line);
  w.intent = quotedIntent(line);
  if (currentFn) {
    w.intentLine = currentFn->intent.line;
    w.intentSourceLine = currentFn->intent.sourceLine;
  }
  warnings.push_back(std::move(w));
}

void Impl::warnRedundantAnnotation(const std::string &name, size_t line) {
  Warning w;
  w.file = program.file;
  w.line = line;
  w.col = 1;
  w.message = "`" + name + "` 的类型标注和推断出来的类型相同，是多余的";
  w.hint = "删掉 `: 类型`；注解只在推断需要上下文时才有用";
  if (src) {
    const std::string text = src->lineText(line);
    w.sourceLine = text;
    const size_t colon = text.find(':');
    const size_t eq = colon == std::string::npos ? std::string::npos : text.find('=', colon);
    if (colon != std::string::npos && eq != std::string::npos && colon < eq) {
      w.fixLine = line;
      w.fixCol = codePointIndex(text, colon) + 1;
      w.fixEndCol = codePointIndex(text, eq) + 1;
      w.fixReplacement = " ";
    }
  }
  warnings.push_back(std::move(w));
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
  if (s.isBinding() && !s.tupleNames.empty()) {
    // `let (a, b) = 元组`：按位置绑定，每个名字拿到对应字段的静态类型。
    const Ty vt = implInfer(impl, s.expr, scope, nullptr);
    if (vt.kind != Ty::Tuple || vt.fields.size() != s.tupleNames.size())
      throw impl.err(DiagCode::ArgTypeMismatch,
                     "解构的字段数和右边对不上：左边 " + std::to_string(s.tupleNames.size()) +
                         " 个，右边是 " + vt.displayName(),
                     s.line)
          .withHint("按元组的字段个数写名字；元组以外的东西不能这样拆开");
    for (size_t i = 0; i < s.tupleNames.size(); ++i) {
      const std::string &name = s.tupleNames[i];
      if (name != "_" && scope.count(name))
        throw impl.err(DiagCode::DuplicateName,
                       "局部名字 " + name + " 和同作用域里已有的名字重复", s.line)
            .withHint("改一个名字；解构出来的名字和别的 let 共用同一张表");
      impl.localNames.insert(name);
      if (name != "_") {
        scope[name] = vt.fields[i];
        impl.assignable.insert(name);
      }
    }
    return;
  }
  if (s.isBinding()) {
    // 撞了顶层的 `const`：内层优先是合法的，只提醒；撞了同作用域的局部名字
    // 仍然是错误。`localNames` 就是用来分辨这两件事的——`scope` 里两者混在一起。
    if (impl.globals.count(s.name) && !impl.localNames.count(s.name)) {
      impl.warnShadow(s.name, s.line);
    } else if (scope.count(s.name)) {
      throw impl.err(DiagCode::DuplicateName,
                     "局部名字 " + s.name + " 和同作用域里已有的名字重复", s.line)
          .withHint("改一个名字:形参、let 和 const 在同一个作用域里共用一张名字表");
    }
    impl.localNames.insert(s.name);
    const Ty annotation = s.hasAnno ? impl.resolve(s.anno) : Ty();
    // 规则二：`spawn` 只允许做**函数体那一层** `let` 的初值；`const` 初值和
    // 循环体里的绑定都不行（任务寿命 = 函数体，循环体可能跑 0 次或很多次）。
    const bool spawnLet =
        s.kind == Stmt::Let && topLevel && s.expr.kind == ExprKind::Spawn;
    const Expr *savedSpawnInitializer = impl.spawnInitializer;
    const Expr *savedChannelInitializer = impl.channelInitializer;
    if (spawnLet) impl.spawnInitializer = &s.expr;
    impl.channelInitializer = s.kind == Stmt::Let && topLevel ? &s.expr : nullptr;
    const Ty vt = implInfer(impl, s.expr, scope, s.hasAnno ? &annotation : nullptr);
    impl.channelInitializer = savedChannelInitializer;
    impl.spawnInitializer = savedSpawnInitializer;
    // 并发 B 期切片：通道是资源，寿命必须等于创建它的函数（规则七/九）。
    // `const` 和循环体里的绑定都不行 —— 后者的寿命比函数短，前者又永远
    // 等不到 close；两种情况都会留下一个没人释放的句柄。
    if (vt.isChannel() && (s.kind != Stmt::Let || !topLevel)) {
      throw impl.err(DiagCode::ResourceEscapes,
                     (s.kind == Stmt::Const ? "const " : "循环体里的 ") + s.name +
                         " 不能绑通道 " + vt.displayName(),
                     s.line)
          .withHint("通道的寿命必须等于创建它的函数：写成函数体那一层的 "
                    "`let " + s.name + ": Channel<…> = channel(…)`");
    }
    // 规则五：记下这个名字，函数体检收尾时核对它至少被 join / 传参一次。
    if (spawnLet && vt.kind == Ty::Task) impl.taskHandles[s.name] = s.line;
    // 并发 B 期切片：记下「这个通道是本函数创建的」。只有创建者能关闭它
    // （specs/concurrency-syntax-design.md 规则九）。
    if (s.kind == Stmt::Let && vt.isChannel() && s.expr.kind == ExprKind::Call &&
        s.expr.callee().kind == ExprKind::Ident && s.expr.callee().text == "channel")
      impl.channelHandles[s.name] = s.line;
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
      // 注解和推断出来的类型一致、而且初值不依赖上下文：提示删掉它。
      if (vt == at && !typeComesFromNowhere(s.expr)) {
        impl.warnRedundantAnnotation(s.name, s.line);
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
  requireKnown(impl, s.expr);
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
  const std::set<std::string> outerLocalNames = impl.localNames;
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
  impl.localNames = outerLocalNames;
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

/* ---------- 入口函数的签名 ---------- */

namespace {

/// `args: List<Text>`：命令行参数。元素类型必须是 Text —— `List<Int>` 那种
/// 入口包装不知道怎么从 `argv` 造出来。
bool isArgsList(const Ty &t) {
  return t.kind == Ty::List && t.element && t.element->kind == Ty::Text;
}

/// 入口的返回类型：`Unit`，或者 `Result<Unit, E>`（`E` 任意，但必须是 enum，
/// 那一条由 T0402 在 resolve 时就管了）。
bool isEntryReturn(const Ty &t) {
  if (t.kind == Ty::Unit) return true;
  return t.kind == Ty::Result && t.ok && t.ok->kind == Ty::Unit;
}

}  // namespace

/// 入口函数的签名规则（ROADMAP 2.2，specs/entry-design.md §2）。
///
/// 为什么校验在类型检查层，而不是发射层兜底：发射层只能「不崩」，给不出改法；
/// 而这里已经拿到了**解析过的**形参类型和返回类型，正好能把「形参只能是能力
/// 或者一个 `args: List<Text>`」说清楚。
///
/// 只有入口受约束：`program.entryFunction` 是导入解析阶段钉下的入口身份
/// （imports.cpp），库里叫 `main` 的普通函数与它不等，自然不受影响。
void checkEntrySignature(Impl &impl, const FnDecl &f, const Ty &ret) {
  if (impl.program.entryFunction.empty() || f.name != impl.program.entryFunction) return;
  // 诊断说用户写下的名字：私有入口在解析后带上了模块前缀（`$m0$main`）。
  const std::string &shown = f.sourceName.empty() ? f.name : f.sourceName;
  const auto sig = impl.fnSig.find(f.name);
  if (sig != impl.fnSig.end() && sig->second.params.size() == f.params.size()) {
    bool sawArgs = false;
    for (size_t i = 0; i < f.params.size(); ++i) {
      const Param &p = f.params[i];
      const Ty &t = sig->second.params[i];
      const size_t line = p.line != 0 ? p.line : f.line;
      if (t.isCapability()) continue;
      if (isArgsList(t)) {
        if (!sawArgs) {
          sawArgs = true;
          continue;
        }
        throw impl.err(DiagCode::MainSignature,
                       "入口函数 " + shown + " 有两个 List<Text> 形参，命令行参数只能有一个",
                       line)
            .withHint("只留一个 List<Text> 形参（习惯叫 args），它是程序的命令行参数，不含程序名");
      }
      throw impl.err(DiagCode::MainSignature,
                     "入口函数 " + shown + " 的形参 " + p.name + " 是 " + t.displayName() +
                         "，入口只接受能力或者一个 List<Text>",
                     line)
          .withHint("改成能力形参（Console / Fs / Env / Clock / Net / Process），或者 args: List<Text>；"
                    "别的值在函数体里自己算出来，或者由调用方传给普通函数");
    }
  }
  if (!isEntryReturn(ret)) {
    throw impl.err(DiagCode::MainSignature,
                   "入口函数 " + shown + " 不能返回 " + ret.displayName() +
                       "，只能是 Unit 或者 Result<Unit, 错误枚举>",
                   f.line)
        .withHint("返回 Unit 表示总是成功；要能失败就写 Result<Unit, 你的错误枚举>，"
                  "Err(e) 会渲染到 stderr 并让退出码变成 1");
  }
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
  // 6.1：每个函数独立核对自己的任务句柄，上一轮留下的集合不能漏进来。
  impl.spawnInitializer = nullptr;
  impl.taskHandles.clear();
  impl.consumedTasks.clear();
  impl.channelHandles.clear();
  impl.channelParams.clear();

  const Ty ret = impl.fnSig.count(f.name) ? impl.fnSig[f.name].ret : Ty(Ty::Unit);
  // 规则二（逃逸）：能力不能作为返回值 —— 否则调用者持有了一个签名没说从哪来的
  // 授权，而它已经离开了自己被交给的那个作用域。
  //
  // 只查签名就够：函数体的每条分支都要和 `ret` 相容（`resultCompatible` 已经
  // 强制），所以一个能返回能力的函数体免不了要写 `ret` 是能力的签名。
  if (f.hasRet && ret.isCapability()) {
    throw impl.err(DiagCode::CapabilityEscapes,
                   "函数 " + f.name + " 不能返回能力 " + ret.displayName(), f.line)
        .withHint("能力只能往下传：在拿到它的函数里用完，不要把能力交出去；"
                  "若想交出「做了什么」的结果，就返回那个数据");
  }
  // 规则二（资源，6.2）：句柄不能作为返回值 —— 包括 `Result` / `Option` 的成功负载。
  // 为什么比能力更严：能力背后是授权，句柄背后是**内核对象**，它的寿命必须等于
  // 一个函数（specs/net-design.md §1）。`net_*` 的 `Result<Listener, …>` 是唯一
  // 例外，而那是内建签名，不经过这里。
  if (f.hasRet && containsResourceType(ret)) {
    // 提示里要写出「用什么关句柄」：网络句柄是 `net_close`，文件句柄是
    // `fs_close`，指错函数名比不给提示更糟。
    const std::string shown = ret.displayName();
    const bool fileHandle =
        shown.find("FileReader") != std::string::npos || shown.find("FileWriter") != std::string::npos;
    throw impl.err(DiagCode::ResourceEscapes,
                   "函数 " + f.name + " 不能返回资源句柄 " + ret.displayName(), f.line)
        .withHint(fileHandle ? "句柄只能出现在 let、形参、实参和 match 绑定位置：在这一层把它用完"
                               "（fs_read_chunk / fs_read_line / fs_write_bytes / fs_close），"
                               "或者把读到的内容、写出的结果这类普通数据值交出去"
                             : "句柄只能出现在 let、形参、实参和 match 绑定位置：在这一层把它用完"
                               "（net_accept / net_recv / net_send / net_close），或者把端口号、"
                               "服务结果这类普通数据值交出去");
  }
  // 6.1 规则十：任务句柄是资源，寿命必须等于创建它的函数 —— 返回它就活过了签名。
  if (containsTaskResource(ret)) {
    throw impl.err(DiagCode::ResourceEscapes,
                   "函数 " + f.name + " 不能返回任务句柄 " + ret.displayName(), f.line)
        .withHint("任务句柄只能在创建它的函数里 join：在函数体里 join 出结果，"
                  "返回那个值；要并行，就把工作放进这个函数自己的 spawn");
  }
  // specs/foreign-handle-design.md 规则二：签名里出现 C 句柄（形参或返回类型）的
  // 函数必须带 `Foreign` 形参。句柄背后是一个外部对象，碰它就是在碰外部世界；
  // 签名上没有 `Foreign` 就等于「纯函数偷偷操作了 C 侧状态」。
  // 允许多个句柄形参；`Foreign` 本身只要求出现一次。
  bool mentionsHandle = containsForeignHandle(ret);
  for (const Param &p : f.params) {
    const Ty parameterType = impl.resolve(p.ty);
    mentionsHandle = mentionsHandle || containsForeignHandle(parameterType);
  }
  if (mentionsHandle && !fnHasCapability(f, "Foreign")) {
    throw impl.err(DiagCode::ForeignHandleNeedsForeign,
                   "函数 " + f.name + " 的签名里有 C 句柄 ForeignHandle，但没有 `Foreign` 形参",
                   f.line)
        .withHint("加一个 `Foreign` 形参（惯例叫 `ffi`）并往下传："
                  "`fn " + f.name + "(ffi: Foreign, …)`；句柄只能从拿到 `Foreign` 的地方来");
  }
  // 形参允许**裸露的**句柄（`fn serve_once(net: Net, conn: Connection)` 是正写法），
  // 但不允许把它装进 `Result` / `Option` / 列表再递进来 —— 那已经是容器逃逸。
  for (const Param &p : f.params) {
    const Ty parameterType = impl.resolve(p.ty);
    if (containsResourceType(parameterType) && !parameterType.isResource()) {
      throw impl.err(DiagCode::ResourceEscapes,
                     "形参 " + p.name + " 把资源句柄装进了 " + parameterType.displayName(),
                     p.line)
          .withHint("句柄形参要裸露地写：`" + p.name + ": Listener` 或 "
                    "`" + p.name + ": Connection`");
    }
    if (containsForeignHandle(parameterType) && !parameterType.isForeignHandle()) {
      throw impl.err(DiagCode::ForeignHandleMisplaced,
                     "形参 " + p.name + " 把 C 句柄装进了 " + parameterType.displayName(),
                     p.line)
          .withHint("句柄形参要裸露地写：`" + p.name + ": ForeignHandle`；"
                    "容器里的句柄没有唯一的释放点");
    }
  }
  checkEntrySignature(impl, f, ret);
  // 参数作用域。先铺顶层常量,再让形参和局部覆盖 —— 这就是「内层优先」:
  // 同一个名字,近的那个赢。不靠控制流判断,只看缩进深度。
  Scope scope = impl.globals;
  impl.localNames.clear();
  for (Param &p : f.params) {
    // 形参和顶层常量同名：合法（内层优先），但提醒一句。
    if (impl.globals.count(p.name)) impl.warnShadow(p.name, p.line);
    impl.localNames.insert(p.name);
    scope[p.name] = impl.resolve(p.ty);
    // 并发 B 期切片：通道形参是**借来的**，被调方不负责关闭（规则九）。
    if (scope[p.name].isChannel()) impl.channelParams.insert(p.name);
  }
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

  // Every expectation is checked against this concrete call's return type.
  for (Example &ex : f.examples) checkExample(impl, f, ex);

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

  // 6.1 规则五：每个 `spawn` 绑出来的名字至少要被 `join` / `join_until` 一次，
  // 或者作为实参传下去。漏了不会出错，只会把结果默默丢掉 —— 那是静默错误。
  for (const auto &entry : impl.taskHandles) {
    if (impl.consumedTasks.count(entry.first)) continue;
    const std::string name = entry.first;
    throw impl.err(DiagCode::TaskNotConsumed,
                   "任务句柄 " + name + " 绑了但没人用", entry.second)
        .withHint("在函数返回前用 `join(" + name + ")` 取结果，或者把 " + name +
                  " 作为实参传给别的函数");
  }
  impl.taskHandles.clear();
  impl.consumedTasks.clear();
}

void Impl::checkFn(FnDecl &f) {
  validateCollectionUpdates(*this, f);
  // resolve() can encounter a forward enum key before its fields are registered.
  // At function checking time every declared enum shape is available.
  validateCollectionInputs(*this);
  implCheckFn(*this, f);
}

/// `extern fn` 的签名检查（4.1 调 C 库，specs/ffi-design.md §2 规则一、二）。
///
/// 规则一：第一个形参必须是 `Foreign`——调 C 库是「什么都可能发生」的口子，
/// 签名上要看得见。规则二：第二个形参起、以及返回类型，只能落在跨界白名单
/// `Int` / `Float` / `Bool` / `Bytes` / `Text` 里；其余类型没有无歧义的 C 表示。
///
/// 在签名注册那一步跑，而不是在函数体检查时跑：外部函数没有函数体，
/// 它唯一的「体检」就是这条签名。
void checkExternalSignature(Impl &impl, const ExternalDecl &ext, size_t /*index*/) {
  const FnDecl &f = ext.fn;
  if (f.params.empty() || f.params.front().ty.name != "Foreign" ||
      !f.params.front().ty.args.empty()) {
    const std::string shown = f.params.empty() ? "（没有形参）" : f.params.front().ty.name;
    throw impl.err(DiagCode::ForeignFirstParam,
                   "外部函数 " + f.name + " 的第一个形参必须是 `Foreign`，这里是 " + shown,
                   f.line)
        .withHint("在参数表最前面加一个 `Foreign` 形参（惯例叫 `ffi`），调用它时把它往下传；"
                  "`main` 的形参里写 `Foreign` 就能拿到真的授权");
  }
  const auto whitelisted = [](const Ty &t) {
    return t.kind == Ty::Int || t.kind == Ty::Float || t.kind == Ty::Bool ||
           t.kind == Ty::Bytes || t.kind == Ty::Text ||
           // specs/foreign-handle-design.md：不透明指针也是唯一、无歧义的 C 表示
           // （`void*`），所以它进白名单。它只能裸露出现，容器形态在 resolve 就拒了。
           t.kind == Ty::ForeignHandle;
  };
  for (size_t i = 1; i < f.params.size(); ++i) {
    const Ty t = impl.resolve(f.params[i].ty);
    if (!whitelisted(t)) {
      throw impl.err(DiagCode::ForeignTypeNotAllowed,
                     "外部函数 " + f.name + " 的第 " + std::to_string(i + 1) + " 个形参是 " +
                         t.displayName() + "，不能跨到 C 侧",
                     f.params[i].line)
          .withHint("跨界类型只有 `Int`、`Float`、`Bool`、`Bytes`、`Text`、"
                    "`ForeignHandle`；要传结构化数据，"
                    "先在 thesis 侧拆成这几种的组合，或改用只收这几种的包装函数");
    }
  }
  if (f.hasRet) {
    const Ty ret = impl.resolve(f.ret);
    // `-> Unit` 映射到 C 的 `void`：释放函数（`free` / `destroy`）没有返回值，
    // 而句柄的释放点必须是签名的一部分，所以这里放行 Unit（仅返回位置）。
    if (!ret.isUnit() && !whitelisted(ret)) {
      throw impl.err(DiagCode::ForeignTypeNotAllowed,
                     "外部函数 " + f.name + " 的返回类型是 " + ret.displayName() +
                         "，不能跨到 C 侧",
                     f.line)
          .withHint("跨界类型只有 `Int`、`Float`、`Bool`、`Bytes`、`Text`、"
                    "`ForeignHandle`（返回位置还允许 `Unit`，对应 C 的 `void`）；"
                    "要返回结构化数据，先在 C 侧把它拆成这几种的组合");
    }
  }
}

}  // namespace thesis::types_detail
