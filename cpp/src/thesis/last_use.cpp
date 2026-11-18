#include "thesis/last_use.h"

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "thesis/collections.h"

namespace thesis {
namespace {

/// 「这个类型要不要引用计数」——与 `Emitter::needsRc`（`emit_ownership.cpp`）
/// 同向但更粗：带字段的变体一律按托管处理。粗一点只会多出几处不可转移的读
/// （少优化），不会把一个不计数的值当成可转移的。
bool maybeRc(const Ty &type) {
  switch (type.kind) {
    case Ty::Unit: case Ty::Int: case Ty::Float: case Ty::Bool: return false;
    case Ty::Capability: return false;
    // 资源句柄不参与引用计数：`net_close` 才是它的释放点，转移分析这里
    // 保守地「不转移」只会少优化，不会提前释放 —— 和能力的理由一样。
    case Ty::Resource: return false;
    // C 句柄同样不参与引用计数：释放点是传回 extern fn，转移分析不能把它
    // 当成可提前处理的可转移值。
    case Ty::ForeignHandle: return false;
    default: return true;
  }
}

/// 一棵子树里出现过的名字（读、写、定义、闭包捕获、循环变量都算）。
///
/// 用于两件事：循环/闭包子树整体「此后还会碰它」的保守判定，以及分支汇合点
/// 的状态合并。多收集是安全的（少判），漏收集会提前释放。
void collectNames(const Expr &e, std::set<std::string> &out) {
  switch (e.kind) {
    case ExprKind::Ident:
      out.insert(e.text);
      break;
    case ExprKind::Assign:
    case ExprKind::Bind:
      out.insert(e.text);
      break;
    case ExprKind::For:
      if (e.text != "_") out.insert(e.text);
      if (!e.forValueName.empty() && e.forValueName != "_") out.insert(e.forValueName);
      break;
    case ExprKind::Closure:
      // 捕获在创建闭包的那一行被读；闭包体里的读发生在「以后的某次调用」。
      // 两者都算「这个名字之后还会被碰」，所以都收集。
      for (const std::string &capture : e.captures) out.insert(capture);
      break;
    case ExprKind::Match:
      // 分支绑定的字段名是新局部；名字相同的外层绑定不该被当成「之后还读」，
      // 但名字判据分不出来，按同名处理（保守）。
      for (const MatchArm &arm : e.matchArms)
        for (const std::string &binder : arm.binders)
          if (binder != "_") out.insert(binder);
      break;
    default:
      break;
  }
  for (const Expr &child : e.children) collectNames(child, out);
}

/// 在**一条路径**上反向走一遍，挑出「此后不再读、也不再写」的那些 `Ident`。
///
/// 反向是这套分析的全部窍门：正向要给每个名字预测「后面还有没有读」，那需要先
/// 知道整条路径；反向只需要维护一个 `seen_`（「这个名字在更靠后的位置出现过
/// 吗」），每遇到一个读就问一次。
///
/// 反向顺序必须严格等于**求值顺序的逆序**：`f(x, x)` 里只有第二个 `x` 是最后
/// 一次读，所以实参要从右往左扫；`x = f(x)` 里写发生在右值之后，所以反向要
/// 先记写、再扫右值。
class Scanner {
 public:
  /// 先把「这条路径之后必然/可能发生的读」记成已用（子句条件、闭包捕获、
  /// 分支汇合之后的名字）。多塞安全，少塞不安全。
  void preMark(const std::set<std::string> &names) { seen_.insert(names.begin(), names.end()); }

  void scanStatements(const std::vector<Stmt> &statements) {
    for (size_t i = statements.size(); i-- > 0;) statement(statements[i]);
  }

  void scanExpression(const Expr &e) { visit(e); }

  std::set<const Expr *> take() { return std::move(movable_); }

 private:
  bool canMove(const Expr &e) const {
    if (e.text.empty()) return false;
    // 类型来自推断层写在节点上的 `ty`，不是查名字表——形参没有槽，但也有类型。
    if (!e.hasTy || !maybeRc(e.ty)) return false;
    return true;
  }

  void statement(const Stmt &s) {
    switch (s.kind) {
      case Stmt::Plain:
        visit(s.expr);
        return;
      case Stmt::Let:
      case Stmt::Const:
        // `let x = v`：反向看，写 `x` 发生在初值之后，所以先记写再看初值。
        seen_.insert(s.name);
        visit(s.expr);
        return;
      case Stmt::Loop: {
        // 循环的轮次不受控：体里的读一律不转移。循环**之后**的状态同样保守：
        // 循环里可能读过/写过任何名字，往后（反向：往前）都按已用处理。
        std::set<std::string> names;
        collectNames(s.expr, names);
        seen_.insert(names.begin(), names.end());
        return;
      }
    }
  }

  void visit(const Expr &e) {
    switch (e.kind) {
      case ExprKind::Ident: {
        // 值位置的一次读。`seen_` 里没有它才是「最后一次读」。
        if (!seen_.insert(e.text).second) return;
        if (canMove(e)) movable_.insert(&e);
        return;
      }

      case ExprKind::Assign:
      case ExprKind::Bind:
        // 写发生在右值求值**之后**。反向必须先记写，否则 `x = f(x)` 里那次读
        // 会被误判成最后一次读——转移之后 `emitAssign` 的 `dropValue(old)`
        // 就是双重释放。多挡一种形状（`x` 的初值里读 `x`）只是少优化。
        seen_.insert(e.text);
        if (!e.children.empty()) visit(e.childAt(0));
        return;

      case ExprKind::Call:
        // 被调用者不是值位置（规则一）；实参从左到右求值，反向从右到左。
        // 左边那次读如果可转移，右边一定没再读过它——反之则会被 `seen_` 挡住。
        for (size_t i = e.argCount(); i-- > 0;) visit(e.argAt(i));
        return;

      case ExprKind::Field:
        // `E.V`：左边是类型名，不是读。
        return;

      case ExprKind::Proj:
        // `x.f`：`f` 是字段名不是名字，只有 `x` 是读。
        visit(e.childAt(0));
        return;

      case ExprKind::Closure: {
        // 闭包整体不判（它可能在任意时刻被调用任意多次）：体里的读与捕获的读
        // 都对「此前的最后一次读」构成威胁。
        std::set<std::string> names;
        collectNames(e, names);
        seen_.insert(names.begin(), names.end());
        return;
      }

      case ExprKind::While:
      case ExprKind::For: {
        std::set<std::string> names;
        collectNames(e, names);
        seen_.insert(names.begin(), names.end());
        return;
      }

      case ExprKind::When:
        when(e);
        return;

      case ExprKind::Match:
        match(e);
        return;

      case ExprKind::Block:
      case ExprKind::List:
      case ExprKind::Binary:
      case ExprKind::Unary:
      case ExprKind::Template:
      default:
        // 子节点按源码顺序求值；反向扫。
        for (size_t i = e.children.size(); i-- > 0;) visit(e.childAt(i));
        return;
    }
  }

  /// 值位置的 `when`：每个分支体是一条独立路径，分支之间互斥。
  ///
  /// `after` 是「整个 when 之后」的状态——分支体之后控制流会汇合，所以每条
  /// 路径一开始就带着它。条件按「发生在这条路径更早的位置」处理：保守地把
  /// 所有条件里的名字预置进每条路径（条件读与体读不会共享一次转移）。
  /// 汇合点的状态 = 之后的状态 ∪ 各分支体扫完后的状态 ∪ 条件名字——往前
  /// （源位置上更早）的读必须对所有路径都不成立。
  void when(const Expr &e) {
    const std::set<std::string> after = seen_;
    std::set<std::string> conditions;
    for (size_t i = 0; i < e.whenArms.size(); ++i)
      if (!e.whenArms[i].isOtherwise) collectNames(e.childAt(2 * i), conditions);

    std::set<std::string> joins = after;
    for (size_t i = 0; i < e.whenArms.size(); ++i) {
      seen_ = after;
      seen_.insert(conditions.begin(), conditions.end());
      visit(e.childAt(2 * i + 1));
      joins.insert(seen_.begin(), seen_.end());
    }
    seen_ = joins;
    seen_.insert(conditions.begin(), conditions.end());
  }

  /// 值位置的 `match`：被匹配值在所有路径之前求值，分支体互斥。
  ///
  /// 被匹配值只按「更早」处理（不判它自己的最后一次读），分支绑定被
  /// `collectNames` 收进各分支状态；汇合点再并上被匹配值的名字。
  void match(const Expr &e) {
    const std::set<std::string> after = seen_;
    std::set<std::string> subject;
    collectNames(e.childAt(0), subject);

    std::set<std::string> joins = after;
    for (size_t i = 0; i < e.matchArms.size(); ++i) {
      seen_ = after;
      visit(e.childAt(1 + i));
      joins.insert(seen_.begin(), seen_.end());
    }
    seen_ = joins;
    seen_.insert(subject.begin(), subject.end());
  }

  std::set<std::string> seen_;
  std::set<const Expr *> movable_;
};

/// 收集一棵子树里所有 `Call` 节点（不动 `seen_`，只给不动点用）。
void collectCalls(const Expr &e, std::vector<const Expr *> &out) {
  if (e.kind == ExprKind::Call) out.push_back(&e);
  for (const Expr &child : e.children) collectCalls(child, out);
}

/// 这个调用会消费哪些实参位置的所有权。
///
/// 只列发射器真的会接线的两处（`takeUpdateSource` / `handOverArgument`）。
/// 别的消费点（`Ok(x)`、`[x]`、变体构造器……）今天仍然 retain，所以不在这里。
void claimIndices(const Expr &call, const std::set<std::string> &userFunctions,
                  const std::set<std::pair<std::string, size_t>> &owned,
                  std::vector<size_t> &indices) {
  indices.clear();
  if (call.kind != ExprKind::Call || call.callee().kind != ExprKind::Ident) return;
  const std::string &name = call.callee().text;
  if (!userFunctions.count(name)) {
    if (name == "list_append" || name == "list_set" || isCollectionUpdate(name)) {
      if (call.argCount() > 0) indices.push_back(0);
    }
    return;
  }
  for (size_t i = 0; i < call.argCount(); ++i)
    if (owned.count({name, i})) indices.push_back(i);
}

}  // namespace

std::set<const Expr *> movableReads(const FnDecl &fn) {
  // 这里**不**判断「有没有栈槽」。有槽与否是发射器的事（`donorRoot`）：形参
  // 也有可出让的一份（来自形参收养）；闭包捕获没有，发射器会退回避让。
  //
  // 子句条件与子句体里读到过哪些名字：prelude 里的转移会影响所有路径。
  std::set<std::string> conditionNames;
  std::set<std::string> bodyNames;
  for (const Clause &clause : fn.clauses) {
    collectNames(clause.cond, conditionNames);
    collectNames(clause.body, bodyNames);
  }

  std::set<const Expr *> out;

  // 路径一：prelude。它之后还有每一条子句的条件与体。
  {
    Scanner prelude;
    prelude.preMark(conditionNames);
    prelude.preMark(bodyNames);
    prelude.scanStatements(fn.prelude);
    for (const Expr *node : prelude.take()) out.insert(node);
  }

  // 其余路径：每条子句体各判各的。子句体是函数的返回值，后面没有代码；
  // 条件在体之前求值，所以只把条件名字预置进去（保守，不影响 `json.ths`）。
  for (const Clause &clause : fn.clauses) {
    Scanner body;
    body.preMark(conditionNames);
    body.scanExpression(clause.body);
    for (const Expr *node : body.take()) out.insert(node);
  }

  return out;
}

std::set<std::pair<std::string, size_t>> ownedParams(const Program &program) {
  std::set<std::string> userFunctions;
  for (const Decl &d : program.decls)
    if (d.kind == Decl::Fn && d.fn.typeParams.empty()) userFunctions.insert(d.fn.name);

  // 每个被发射的函数：可转移读 + 所有调用点。
  std::map<const FnDecl *, std::set<const Expr *>> movable;
  std::map<const FnDecl *, std::vector<const Expr *>> calls;
  std::vector<const FnDecl *> functions;
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Fn || !d.fn.typeParams.empty()) continue;
    functions.push_back(&d.fn);
    movable[&d.fn] = movableReads(d.fn);
    std::vector<const Expr *> &out = calls[&d.fn];
    for (const Stmt &s : d.fn.prelude) collectCalls(s.expr, out);
    for (const Clause &clause : d.fn.clauses) {
      collectCalls(clause.cond, out);
      collectCalls(clause.body, out);
    }
  }

  // 单调不动点：每发现一处「可转移的形参读落在消费位置」，就收养那个形参；
  // 收养会把它自己的调用点变成消费位置，于是链式传播到上一层。
  std::set<std::pair<std::string, size_t>> owned;
  std::vector<size_t> indices;
  bool changed = true;
  while (changed) {
    changed = false;
    for (const FnDecl *fn : functions) {
      for (const Expr *call : calls.at(fn)) {
        claimIndices(*call, userFunctions, owned, indices);
        for (size_t index : indices) {
          const Expr &argument = call->argAt(index);
          if (argument.kind != ExprKind::Ident) continue;
          if (!movable.at(fn).count(&argument)) continue;
          for (size_t i = 0; i < fn->params.size(); ++i) {
            if (fn->params[i].name != argument.text) continue;
            if (owned.insert({fn->name, i}).second) changed = true;
            break;
          }
        }
      }
    }
  }
  return owned;
}

}  // namespace thesis
