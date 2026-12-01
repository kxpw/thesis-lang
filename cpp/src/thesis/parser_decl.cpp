// 声明与类型的解析（`fn` / `enum` / `import` / `const` / `extern fn` / 类型表达式）。
//
// 从 `parser.cpp` 搬出来的：那个文件超出 1000 行的预算，而这一半是**自成一类**的
// ——它们只依赖 `Parser` 的成员（`peek` / `nextTok` / `expect`），和语句、表达式
// 的解析没有交叠。
#include "thesis/parser.h"
#include "thesis/float.h"
#include "thesis/parser_internal.h"

#include <utility>

namespace thesis {

ImportDecl Parser::parseImport() {
  ImportDecl im;
  im.line = expect(TokenKind::Kw, "import").line;

  // 路径段：名字，或者 `..`（向上走一层）。`..` 只写到语法层为止 —— 能不能真的
  // 越过当前目录由导入层按「工作区根」判定（见 imports.cpp）。
  const auto segment = [&]() -> std::string {
    if (atOp("..")) {
      nextTok();
      return "..";
    }
    return expect(TokenKind::Ident, nullptr).text();
  };
  im.path = segment();
  // 路径的后续段:`/` 后接名字,可以是 `lib/math/helpers`、`../shared/lib` 这种多层。
  while (atOp("/")) {
    nextTok();
    im.path += "/";
    if (at(TokenKind::Ident, nullptr) || atOp("..")) {
      im.path += segment();
    } else {
      throw failAt(DiagCode::TokenExpected,
                   "import 的路径里应该还有一个名字，但读到了" + describe(peek(0)),
                   "例如 import lib/math；向上引用写 import ../shared/lib", peek(0));
    }
  }

  if (atOp("(")) {
    nextTok();
    if (atOp(")")) {
      throw failAt(DiagCode::TokenExpected, "import 的括号里至少要有一个名字",
                   "import 模块(名字, 名字) 里列的是要导入的名字", peek(0));
    }
    while (true) {
      im.names.push_back(expect(TokenKind::Ident, nullptr).text());
      if (atOp(",")) {
        nextTok();
        continue;
      }
      break;
    }
    expect(TokenKind::Op, ")");
  }

  if (atKw("as")) {
    nextTok();
    im.alias = expect(TokenKind::Ident, nullptr).text();
  }

  expect(TokenKind::Newline, nullptr);
  return im;
}


ConstDecl Parser::parseConst() {
  ConstDecl c;
  c.line = expect(TokenKind::Kw, "const").line;
  c.name = expect(TokenKind::Ident, nullptr).text();
  // 注解可选:推断才是权威,注解只是写给读者的(`const-design.md` §7)。
  if (atOp(":")) {
    nextTok();
    c.hasAnno = true;
    c.anno = parseType();
  }
  expect(TokenKind::Op, "=");
  c.value = parseExpr(1);
  expect(TokenKind::Newline, nullptr);
  return c;
}


ExternalDecl Parser::parseExternal() {
  ExternalDecl e;
  e.line = expect(TokenKind::Kw, "extern").line;
  e.fn.line = expect(TokenKind::Kw, "fn").line;
  e.fn.name = expect(TokenKind::Ident, nullptr).text();
  e.fn.typeParams = parseTypeParameters();
  expect(TokenKind::Op, "(");
  e.fn.params = parseParams();
  // 返回类型必填（1.10），外部函数也一样：漏写时读者分不清「没有结果」和「忘了写」。
  if (!atOp("->")) {
    Token where;
    where.line = e.line;
    where.col = 1;
    throw failAt(DiagCode::MissingReturnType, "外部函数 " + e.fn.name + " 没有写返回类型",
                 "在参数表后面补 `-> 类型`；没有返回值就写 `-> Unit`", where);
  }
  nextTok();
  e.fn.hasRet = true;
  e.fn.ret = parseType();

  expect(TokenKind::Newline, nullptr);
  // `library` / `symbol` 子句写在缩进块里；没有子句时（`extern fn f(...) -> R`）
  // 下一行就是另一个顶层声明，词法层不会产生 INDENT，所以这里先看有没有缩进。
  if (!at(TokenKind::Indent, nullptr)) return e;
  expect(TokenKind::Indent, nullptr);
  skipNewlines();
  while (!at(TokenKind::Dedent, nullptr)) {
    if (atKw("library")) {
      nextTok();
      const Token s = expect(TokenKind::Str, nullptr);
      if (!e.library.empty())
        throw failAt(DiagCode::TokenExpected, "extern fn 的 library 子句只能写一次",
                     "删掉重复的那一条", s);
      e.library = s.text();
    } else if (atKw("symbol")) {
      nextTok();
      const Token s = expect(TokenKind::Str, nullptr);
      if (!e.symbol.empty())
        throw failAt(DiagCode::TokenExpected, "extern fn 的 symbol 子句只能写一次",
                     "删掉重复的那一条", s);
      e.symbol = s.text();
    } else {
      throw failAt(DiagCode::DeclExpected,
                   "extern fn 的缩进块里只能写 library 或 symbol，但读到了" + describe(peek(0)),
                   "外部函数没有函数体，它的子句只有 `library \"库名\"` 和 `symbol \"符号名\"`",
                   peek(0));
    }
    expect(TokenKind::Newline, nullptr);
    skipNewlines();
  }
  expect(TokenKind::Dedent, nullptr);
  return e;
}


FnDecl Parser::parseFn() {
  FnDecl f;
  f.line = expect(TokenKind::Kw, "fn").line;
  f.name = expect(TokenKind::Ident, nullptr).text();
  f.typeParams = parseTypeParameters();
  expect(TokenKind::Op, "(");
  f.params = parseParams();
  // 返回类型必填（1.10）：漏写时读者分不清「没有结果」和「忘了写」，
  // 所以 `-> Unit` 也要写出来。
  if (!atOp("->")) {
    Token where;
    where.line = f.line;
    where.col = 1;
    throw failAt(DiagCode::MissingReturnType, "函数 " + f.name + " 没有写返回类型",
                 "在参数表后面补 `-> 类型`；没有返回值就写 `-> Unit`", where);
  }
  nextTok();
  f.hasRet = true;
  f.ret = parseType();

  expect(TokenKind::Newline, nullptr);
  expect(TokenKind::Indent, nullptr);

  if (atKw("intent")) {
    nextTok();
    const Token s = expect(TokenKind::Str, nullptr);
    f.hasIntent = true;
    // 源码行随声明一起带走:渲染要它,而渲染期可能已经不在这个文件了(模块导入)。
    f.intent = Intent{s.text(), s.line, src_.lineText(s.line)};
    expect(TokenKind::Newline, nullptr);
  }

  while (atKw("example")) {
    nextTok();
    Example ex;
    ex.call = parseExpr(1);
    ex.line = ex.call.line;
    expect(TokenKind::Op, "=>");
    ex.expected = parseExpr(1);
    expect(TokenKind::Newline, nullptr);
    f.examples.push_back(std::move(ex));
  }

  // 分支之前的语句:`let` / `const` / 循环 / 赋值,可以交错。
  //
  // 为什么允许交错而不是「let 全部写完后才能赋值」:赋值改的是一条已经存在的绑定,
  // 而 `let a = 1` 之后 `a = 2` 是最自然的一对。强制分成两段反而要多解释一条
  // 「为什么不能交错」,而读者本来就能从上往下读。
  //
  // 循环也是这一串里的一「条」。它不产生值,但会推进名字 ——
  // 所以「函数体 = 一张表」要读成「先把值算出来,再交给那张表」。
  f.prelude = parseStmts();

  while (atKw("when") || atKw("otherwise")) {
    Clause c;
    if (atKw("when")) {
      c.kind = Clause::When;
      c.line = nextTok().line;
      c.cond = parseExpr(1);
      expectBranchArrow();
      c.body = parseExpr(1);
    } else {
      c.kind = Clause::Otherwise;
      c.line = nextTok().line;
      expectBranchArrow();
      c.body = parseExpr(1);
    }
    // 体是一个 `match` 时,它的缩进块已经把行收完了(理由和 prelude 那条一样)。
    if (c.body.kind != ExprKind::Match) expect(TokenKind::Newline, nullptr);
    f.clauses.push_back(std::move(c));
  }

  // 分支之后写 `const`:位置错了,但要让读者知道错在哪。
  // 直接报「这里应该是 DEDENT」等于没说 —— 名字明明是对的,只是放错了地方。
  if (atKw("const")) {
    throw failAt(DiagCode::ConstMisplaced, "const 只能写在分支之前",
                 "分支是一张表，每条分支要看到同样的名字；写在分支后面的常量，"
                 "后面的分支看不见它",
                 peek(0));
  }

  expect(TokenKind::Dedent, nullptr);
  return f;
}


EnumDecl Parser::parseEnum() {
  EnumDecl e;
  e.line = expect(TokenKind::Kw, "enum").line;
  e.name = expect(TokenKind::Ident, nullptr).text();
  e.typeParams = parseTypeParameters();
  // `derive Eq, Show` 写在声明行末尾（类型参数之后、换行之前）：
  // `derive` 后面只可能是派生的名字，不存在第二种解释。
  if (atKw("derive")) {
    const Token keyword = nextTok();
    while (true) {
      const Token name = expect(TokenKind::Ident, nullptr);
      e.derives.push_back({name.text(), keyword.line});
      if (!atOp(",")) break;
      nextTok();
    }
  }
  expect(TokenKind::Newline, nullptr);
  expect(TokenKind::Indent, nullptr);

  while (!at(TokenKind::Dedent, nullptr)) {
    if (atKw("derive"))
      throw fail(DiagCode::DeriveUnsupported,
                 "derive 要写在 enum 声明那一行的末尾",
                 "写成 `enum 名字 derive Eq, Show`；缩进块里只列变体");
    const Token v = expect(TokenKind::Ident, nullptr);
    VariantDecl var;
    var.name = v.text();
    var.line = v.line;
    if (atOp("(")) {
      nextTok();
      var.params = parseParams();
    }
    expect(TokenKind::Newline, nullptr);
    e.variants.push_back(std::move(var));
  }
  expect(TokenKind::Dedent, nullptr);
  return e;
}


std::vector<Param> Parser::parseParams() {
  std::vector<Param> params;
  if (!atOp(")")) {
    while (true) {
      const Token name = expect(TokenKind::Ident, nullptr);
      Param p;
      p.name = name.text();
      p.line = name.line;
      expect(TokenKind::Op, ":");
      p.ty = parseType();
      if (atOp("=")) {
        nextTok();
        p.hasDefault = true;
        p.defaultExpr = parseExpr(1);
      }
      params.push_back(std::move(p));
      if (atOp(",")) {
        nextTok();
        continue;
      }
      break;
    }
  }
  expect(TokenKind::Op, ")");
  return params;
}


std::vector<TypeParameter> Parser::parseTypeParameters() {
  std::vector<TypeParameter> params;
  if (!atOp("<")) return params;
  nextTok();
  do {
    if (!params.empty()) expect(TokenKind::Op, ",");
    params.push_back({expect(TokenKind::Ident, nullptr).text(), {}});
    if (atOp(":")) {
      nextTok();
      params.back().constraints.push_back(parseType());
      while (atOp("+")) { nextTok(); params.back().constraints.push_back(parseType()); }
    }
  } while (atOp(","));
  expect(TokenKind::Op, ">");
  return params;
}


TypeRef Parser::parseType() {
  // `A<A<A<…>>>` 是直接递归：泛型实参没有别的层数保护，
  // 一段构造出来的类型就能在默认栈上溢出（1.11 标准⑥）。
  const Nesting guard(*this, peek(0));
  // `(A, B)` 是元组类型；`(A)` 只是括号；`()` 是 Unit。
  if (atOp("(")) {
    const Token open = nextTok();
    TypeRef tuple;
    tuple.line = open.line;
    tuple.name = "Tuple";
    if (!atOp(")")) {
      tuple.args.push_back(parseType());
      while (atOp(",")) {
        nextTok();
        if (atOp(")")) break;
        tuple.args.push_back(parseType());
      }
    }
    expect(TokenKind::Op, ")");
    if (tuple.args.empty()) { TypeRef unit; unit.name = "Unit"; unit.line = open.line; return unit; }
    if (tuple.args.size() == 1) return tuple.args.front();
    return tuple;
  }
  const Token name = expect(TokenKind::Ident, nullptr);
  if (name.text() == "dyn")
    throw failAt(DiagCode::UnknownType, "不支持动态 trait 对象",
                 "trait 只做静态分发：写 fn f<T: Trait>(x: T)，或者直接用实现类型", name);
  TypeRef t;
  t.name = name.text();
  while (atOp(".")) {
    nextTok();
    t.name += "." + expect(TokenKind::Ident, nullptr).text();
  }
  t.line = name.line;
  if (atOp("<")) {
    nextTok();
    // `Fn<>`:空参数表。这里不判错 —— 语法上「零个参数」和「漏写」分不开,
    // 那条规矩属于类型层(见 FnTypeArity),parser 只负责把 `<>` 读进来。
    if (atOp(">")) {
      nextTok();
    } else {
      t.args.push_back(parseType());
      while (atOp(",")) {
        nextTok();
        t.args.push_back(parseType());
      }
      expect(TokenKind::Op, ">");
    }
  }
  // `Fn<A, B> -> R`:函数类型。`->` 只在这个位置有意义,别处写了就是语法错误 ——
  // 否则 `Int -> Bool` 会被静默读成「Int 加一个没人要的箭头」。
  if (atOp("->")) {
    if (t.name != "Fn") {
      throw failAt(DiagCode::TokenExpected,
                   "只有 Fn<…> 后面能写「->」，这里是 " + t.name + " 的箭头", "", peek(0));
    }
    nextTok();
    t.ret.push_back(parseType());
  }
  return t;
}


}  // namespace thesis
