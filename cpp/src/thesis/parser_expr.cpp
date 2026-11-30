// 表达式解析：模板字符串、括号/列表、match、when 表达式、闭包。
// 从 parser.cpp 拆出，让每个源文件保持在 CI 的 1000 行上限以内。
#include "thesis/parser.h"
#include "thesis/parser_internal.h"

namespace thesis {

/// `"a{x}b{y}c"` → Template 节点。
///
/// 词法层已经把它切成 `STR_START <expr tokens> STR_MID <expr tokens> STR_END`。
/// 这里只负责把交替的段收进 `parts`,并把表达式段交给 `parseExpr`。
Expr Parser::parseTemplate() {
  const Token open = expect(TokenKind::StrStart, nullptr);
  Expr e;
  e.kind = ExprKind::Template;
  e.line = open.line;

  auto addText = [&](const std::string &text, size_t ln) {
    // 相邻文本段合并(`{}` 中间没有文本时会出现空段,但空段本身没意义)。
    if (!e.parts.empty() && !e.parts.back().isExpr) {
      e.parts.back().text += text;
      return;
    }
    TemplatePart p;
    p.isExpr = false;
    p.text = text;
    p.line = ln;
    e.parts.push_back(std::move(p));
  };
  addText(open.text(), open.line);

  while (true) {
    if (at(TokenKind::StrMid, nullptr) || at(TokenKind::StrEnd, nullptr)) {
      const Token t = nextTok();
      // 空文本段只在**开头**有意义(`"{x}"` 的 STR_START 是空的,必须保留,
      // 否则整个模板会退化成「一个表达式」)。中间的空的直接丢。
      if (!t.text().empty() || (e.parts.size() == 1 && !e.parts[0].isExpr)) {
        if (!t.text().empty()) addText(t.text(), t.line);
      }
      if (t.kind == TokenKind::StrEnd) break;
      continue;
    }
    // 表达式段
    TemplatePart p;
    p.isExpr = true;
    p.line = peek(0).line;
    e.parts.push_back(std::move(p));
    e.children.push_back(parseExpr(1));
    if (at(TokenKind::StrMid, nullptr) || at(TokenKind::StrEnd, nullptr)) {
      const Token t = nextTok();
      if (!t.text().empty()) addText(t.text(), t.line);
      if (t.kind == TokenKind::StrEnd) break;
      continue;
    }
    throw failAt(DiagCode::TokenExpected,
                 "插值这里应该收尾了，但读到了" + describe(peek(0)),
                 "模板插值要成对：`{` 后面是表达式，写完后接 `}` 或文本", peek(0));
  }
  return e;
}

/// `( … )`:括号分组。跨行的 `(` 在词法层已经把换行吞掉了。
Expr Parser::parseParen(size_t line) {
  // `((((…))))` 也是直接递归:括号里的 `parseExpr(1)` 不经过上面的深度计量。
  const Nesting guard(*this, peek(0));
  if (atOp(")")) {
    nextTok();
    return mkUnit(line);
  }
  Expr first = parseExpr(1);
  // `(a, b)` 是元组；`(a)` 只是括号。这个区分在语法层就能定，不需要看类型。
  if (!atOp(",")) {
    expect(TokenKind::Op, ")");
    return first;
  }
  std::vector<Expr> items;
  items.push_back(std::move(first));
  while (atOp(",")) {
    nextTok();
    if (atOp(")")) break;  // 允许尾逗号：跨行写元组时它会自然出现
    items.push_back(parseExpr(1));
  }
  expect(TokenKind::Op, ")");
  Expr tuple;
  tuple.kind = ExprKind::Tuple;
  tuple.line = line;
  tuple.children = std::move(items);
  return tuple;
}

/// `[a, b, c]`,允许尾逗号和跨行。
Expr Parser::parseList(size_t line) {
  // `[[[[…]]]]` 同理。
  const Nesting guard(*this, peek(0));
  std::vector<Expr> items;
  if (!atOp("]")) {
    while (true) {
      items.push_back(parseExpr(1));
      if (atOp(",")) {
        nextTok();
        if (atOp("]")) break;  // 尾逗号
        continue;
      }
      break;
    }
  }
  expect(TokenKind::Op, "]");
  return mkList(std::move(items), line);
}

/// `match 值` 后面跟一个缩进块,每条分支一行:
///
/// ```text
/// match r
///   Request.Get(p) → p
///   Request.Put(p) → p
///   otherwise      → "/"
/// ```
///
/// 分支的缩进**必须**比 `match` 那一行深,而且所有分支同宽 —— 这是
/// INDENT / DEDENT 的既有规则,不需要额外判断;只是这里要把块收起来。
Expr Parser::parseMatch(size_t line) {
  Expr subject = parseExpr(1);
  expect(TokenKind::Newline, nullptr);
  if (!at(TokenKind::Indent, nullptr)) {
    throw failAt(DiagCode::TokenExpected,
                 "match 后面要缩进一块分支，这里读到了" + describe(peek(0)),
                 "每条分支写成 变体(字段…) → 表达式 或者 otherwise → 表达式", peek(0));
  }
  nextTok();

  std::vector<MatchArm> arms;
  std::vector<Expr> armBodies;  // 和 `arms` 一一对应,最终并进 children
  while (!at(TokenKind::Dedent, nullptr) && !at(TokenKind::Eof, nullptr)) {
    if (at(TokenKind::Newline, nullptr)) {
      nextTok();
      continue;
    }
    MatchArm arm;
    arm.line = peek(0).line;
    if (atKw("otherwise")) {
      nextTok();
      arm.isOtherwise = true;
      expectBranchArrow();
      armBodies.push_back(parseExpr(1));
    } else {
      // `枚举.变体` 或者裸变体名(在 match 里裸名靠被匹配的值的类型确定,
      // 但「靠上下文猜名字」是这门语言不做的事,所以要求写全路径)。
      const Token first = expect(TokenKind::Ident, nullptr);
      if (!atOp(".")) {
        throw failAt(DiagCode::VariantPathExpected,
                     "match 分支左边要写成「枚举.变体」，这里是 " + first.text(),
                     "例如 Request.Get(path)", first);
      }
      nextTok();
      const Token var = expect(TokenKind::Ident, nullptr);
      arm.enumName = first.text();
      arm.variant = var.text();
      while (atOp(".")) {
        nextTok();
        arm.enumName += "." + arm.variant;
        arm.variant = expect(TokenKind::Ident, nullptr).text();
      }
      arm.line = first.line;
      if (atOp("(")) {
        nextTok();
        if (!atOp(")")) {
          while (true) {
            // `_` 是一个真实的标识符(词法层不特殊对待它),这里只把它当成
            // 「这一位我不要名字」的写法 —— 后面类型层会给它建一个不可见的绑定。
            arm.binders.push_back(expect(TokenKind::Ident, nullptr).text());
            if (atOp(",")) {
              nextTok();
              continue;
            }
            break;
          }
        }
        expect(TokenKind::Op, ")");
      }
      expectBranchArrow();
      armBodies.push_back(parseExpr(1));
    }
    // 分支体本身是 `match` 时,它的缩进块已经把行尾和 DEDENT 都吃掉了 ——
    // 和函数体分支 `otherwise → match …` 是同一种情况。没有这一条,match 就不能嵌套,
    // 而「两步都可能失败」正是靠嵌套写出来的(ROADMAP.md §2.2)。
    if (armBodies.back().kind != ExprKind::Match) expect(TokenKind::Newline, nullptr);
    arms.push_back(std::move(arm));
  }
  expect(TokenKind::Dedent, nullptr);
  // 分支体并进 children:`children[0]` 是被匹配的值,后面依次是各条体。
  Expr e = mkMatch(std::move(subject), std::move(arms), line);
  for (Expr &body : armBodies) e.children.push_back(std::move(body));
  return e;
}

/// `when c1 → v1 when c2 → v2 otherwise → v3`
///
/// 和函数体的分支表是**同一个形状**,但它是表达式:所以每个分支都要产出一个值,
/// 而且必须用 `otherwise` 收尾(`T0439`)。
///
/// 子节点布局见 `Expr::WhenArm`:条件、体交替,`otherwise` 的条件位置放
/// 一个 Unit 占位,保持步长固定。
Expr Parser::parseWhenExpr(size_t line) {
  Expr e;
  e.kind = ExprKind::When;
  e.line = line;
  while (atKw("when")) {
    const Token w = nextTok();
    Expr::WhenArm arm;
    arm.line = w.line;
    e.whenArms.push_back(arm);
    e.children.push_back(parseExpr(1));  // 条件
    expectBranchArrow();
    e.children.push_back(parseExpr(1));  // 体
  }
  if (atKw("otherwise")) {
    const Token o = nextTok();
    Expr::WhenArm arm;
    arm.isOtherwise = true;
    arm.line = o.line;
    e.whenArms.push_back(arm);
    e.children.push_back(mkUnit(o.line));  // 条件位置的占位
    expectBranchArrow();
    e.children.push_back(parseExpr(1));
  }
  return e;
}

/// `|a: Int, b: Int| → 表达式`
///
/// 闭包是**表达式**,所以参数表里不接受默认值(`fn` 那种 `= 值` 的写法在这里是语法错误):
/// 默认值属于签名,而匿名函数没有签名。
Expr Parser::parseClosure() {
  const Token open = expect(TokenKind::Op, "|");
  Expr e;
  e.kind = ExprKind::Closure;
  e.line = open.line;

  if (!atOp("|")) {
    while (true) {
      ParamLite p;
      const Token nameTok = expect(TokenKind::Ident, nullptr);
      p.name = nameTok.text();
      p.line = nameTok.line;
      if (!atOp(":")) {
        throw failAt(DiagCode::TokenExpected,
                     "闭包的参数要写类型：这里应该是「:」，但读到了" + describe(peek(0)),
                     "闭包的参数没有上下文可推，所以类型必须写出来", peek(0));
      }
      nextTok();
      p.ty = parseType();
      if (atOp("=")) {
        throw failAt(DiagCode::ClosureParamDefault,
                     "闭包的参数不能有默认值：" + p.name + " 后面直接写了「=」",
                     "默认值写在函数参数上；闭包的参数调用时全部都要给", peek(0));
      }
      e.closureParams.push_back(std::move(p));
      if (atOp(",")) {
        nextTok();
        continue;
      }
      break;
    }
  }
  expect(TokenKind::Op, "|");
  expect(TokenKind::Op, "→");
  e.children.push_back(parseExpr(1));
  return e;
}

Program parse(const std::string &source, const std::string &file) {  Source src(file, splitLines(source));
  std::vector<Token> tokens = tokenize(source, src);
  Parser parser(std::move(tokens), std::move(src));
  return parser.parseProgram();
}
}  // namespace thesis
