#include "thesis/ast.h"

namespace thesis {

const char *exprKindName(ExprKind k) {
  switch (k) {
    case ExprKind::Int: return "int";
    case ExprKind::Float: return "float";
    case ExprKind::Text: return "text";
    case ExprKind::Bool: return "bool";
    case ExprKind::Unit: return "unit";
    case ExprKind::Tuple: return "tuple";
    case ExprKind::List: return "list";
    case ExprKind::Ident: return "ident";
    case ExprKind::Unary: return "unary";
    case ExprKind::Binary: return "binary";
    case ExprKind::Call: return "call";
    case ExprKind::Field: return "field";
    case ExprKind::Closure: return "closure";
    case ExprKind::Assign: return "assign";
    case ExprKind::Template: return "template";
    case ExprKind::Proj: return "proj";
    case ExprKind::When: return "when";
    case ExprKind::Match: return "match";
    case ExprKind::While: return "while";
    case ExprKind::For: return "for";
    case ExprKind::Break: return "break";
    case ExprKind::Continue: return "continue";
    case ExprKind::Block: return "block";
    case ExprKind::Bind: return "bind";
    case ExprKind::Spawn: return "spawn";
  }
  return "unit";
}

Expr mkInt(long long value, size_t line) {
  Expr e;
  e.kind = ExprKind::Int;
  e.line = line;
  e.intValue = value;
  return e;
}

Expr mkFloat(double value, size_t line) {
  Expr e;
  e.kind = ExprKind::Float;
  e.line = line;
  e.floatValue = value;
  return e;
}

Expr mkText(std::string value, size_t line) {
  Expr e;
  e.kind = ExprKind::Text;
  e.line = line;
  e.text = std::move(value);
  return e;
}

Expr mkBool(bool value, size_t line) {
  Expr e;
  e.kind = ExprKind::Bool;
  e.line = line;
  e.boolValue = value;
  return e;
}

Expr mkUnit(size_t line) {
  Expr e;
  e.kind = ExprKind::Unit;
  e.line = line;
  return e;
}

Expr mkList(std::vector<Expr> items, size_t line) {
  Expr e;
  e.kind = ExprKind::List;
  e.line = line;
  e.children = std::move(items);
  return e;
}

Expr mkIdent(std::string name, size_t line) {
  Expr e;
  e.kind = ExprKind::Ident;
  e.line = line;
  e.text = std::move(name);
  return e;
}

Expr mkAssign(std::string name, Expr value, size_t line) {
  Expr e;
  e.kind = ExprKind::Assign;
  e.line = line;
  // 名字放 `text`,被赋的表达式是唯一子节点。赋值本身是 Unit ——
  // 把它当值用会立刻在类型层报错,这和别的语句级构造一致。
  e.text = std::move(name);
  e.children.push_back(std::move(value));
  return e;
}

Expr mkUnary(std::string op, Expr inner, size_t line) {
  Expr e;
  e.kind = ExprKind::Unary;
  e.line = line;
  e.text = std::move(op);
  e.children.push_back(std::move(inner));
  return e;
}

Expr mkBinary(std::string op, Expr left, Expr right, size_t line) {
  Expr e;
  e.kind = ExprKind::Binary;
  e.line = line;
  e.text = std::move(op);
  e.children.push_back(std::move(left));
  e.children.push_back(std::move(right));
  return e;
}

Expr mkCall(Expr callee, std::vector<Expr> args, size_t line) {
  Expr e;
  e.kind = ExprKind::Call;
  e.line = line;
  e.children.push_back(std::move(callee));
  for (Expr &a : args) e.children.push_back(std::move(a));
  return e;
}

Expr mkField(Expr target, std::string name, size_t line) {
  Expr e;
  e.kind = ExprKind::Field;
  e.line = line;
  e.text = std::move(name);
  e.children.push_back(std::move(target));
  return e;
}

Expr mkProj(Expr target, std::string field, size_t line) {
  Expr e;
  e.kind = ExprKind::Proj;
  e.line = line;
  e.text = std::move(field);
  e.children.push_back(std::move(target));
  return e;
}

Expr mkMatch(Expr subject, std::vector<MatchArm> arms, size_t line) {
  Expr e;
  e.kind = ExprKind::Match;
  e.line = line;
  // 被匹配的值固定在 `children[0]`;各分支的体在 `matchArms` 里,
  // 不塞进 `children` —— 分支带绑定名,那是一个比「子表达式」更宽的结构。
  e.children.push_back(std::move(subject));
  e.matchArms = std::move(arms);
  return e;
}

Expr mkWhile(Expr cond, std::vector<Expr> body, size_t line) {
  Expr e;
  e.kind = ExprKind::While;
  e.line = line;
  // 条件和体放在同一个 `children` 里,而且体是**紧跟在条件后面**的:
  // 下标 0 永远是条件,1 往后是体。循环是「条件 + 一串语句」,
  // 两者共用一个数组就不会出现「体和条件在哪一份里」这个问题。
  e.children.push_back(std::move(cond));
  for (Expr &b : body) e.children.push_back(std::move(b));
  return e;
}

Expr mkSpawn(Expr call, size_t line) {
  Expr e;
  e.kind = ExprKind::Spawn;
  e.line = line;
  e.children.push_back(std::move(call));
  return e;
}

Expr mkFor(std::string name, Expr from, Expr to, std::vector<Expr> body, size_t line) {
  Expr e;
  e.kind = ExprKind::For;
  e.line = line;
  // 循环变量名放 `text`:它是个名字,不是子表达式(理由同 `Assign`)。
  e.text = std::move(name);
  e.children.push_back(std::move(from));
  e.children.push_back(std::move(to));
  for (Expr &b : body) e.children.push_back(std::move(b));
  return e;
}

Expr mkBreak(size_t line) {
  Expr e;
  e.kind = ExprKind::Break;
  e.line = line;
  return e;
}

Expr mkContinue(size_t line) {
  Expr e;
  e.kind = ExprKind::Continue;
  e.line = line;
  return e;
}

Expr mkBlock(std::vector<Expr> items, size_t line) {
  Expr e;
  e.kind = ExprKind::Block;
  e.line = line;
  e.children = std::move(items);
  return e;
}

/// 循环体里的一条语句 → 一个 `Expr`。
///
/// 这里**不能**像函数体的分支前那样把 `let` 摊平成「初值」:循环体里 `let`
/// 的名字是那一轮才有的,而把它降级成裸初值会让 `let x = 5` 变成一条没人接的
/// 死表达式,后面 `x` 就找不到了。所以块内统一用**赋值节点 + `text` 记名字**
/// 的形状表达绑定 —— 发射层对这两者的 IR 形状本来就是同一条
/// `store 到那个名字的槽`(见 `emitBlock`)。
///
/// `let` 和 `const` 的区别只在**能不能被再赋值**,而那是类型层的事:
/// `stmtToExpr` 不认识可写性,所以这里把两者都发成赋值,可写性由 `Stmt::Kind`
/// 在类型层记着(见 `checkLoopBody`)。
Expr stmtToExpr(Stmt s, bool inBlock) {
  switch (s.kind) {
    case Stmt::Loop:
      return std::move(s.expr);
    case Stmt::Let:
    case Stmt::Const: {
      // 函数体那一层:不留绑定,语义是「原地改那个名字」,由类型层展开。
      if (!inBlock) return std::move(s.expr);
      // 循环体那一层:发成「给这个名字绑定一个值」,名字留在 `text` 上。
      Expr bind;
      bind.kind = ExprKind::Bind;
      bind.line = s.line;
      bind.text = s.name;
      // `boolValue` 在 Bind 上表示「这条绑定是 const」—— 这个字段原本只给
      // Bool 字面量用,而 Bind 永远不会有字面量值,所以借它是安全的。
      bind.boolValue = (s.kind == Stmt::Const);
      bind.children.push_back(std::move(s.expr));
      return bind;
    }
    case Stmt::Plain:
      return std::move(s.expr);
  }
  return mkUnit(s.line);
}

Expr bodyToBlock(std::vector<Stmt> &stmts, size_t line) {
  std::vector<Expr> items;
  items.reserve(stmts.size());
  for (Stmt &s : stmts) items.push_back(stmtToExpr(std::move(s), /*inBlock=*/true));
  return mkBlock(std::move(items), line);
}

bool isLoopExpr(ExprKind k) { return k == ExprKind::While || k == ExprKind::For; }

bool isTerminatorExpr(ExprKind k) { return k == ExprKind::Break || k == ExprKind::Continue; }

bool isStmtExpr(const Expr &e) {
  return isLoopExpr(e.kind) || isTerminatorExpr(e.kind) || e.kind == ExprKind::Assign ||
         e.kind == ExprKind::Block;
}

}  // namespace thesis
