#include "thesis/parser.h"
#include "thesis/float.h"

#include <utility>

namespace thesis {

namespace {

/// 二元运算符的优先级,数字越大越紧。
long long binaryPrec(const std::string &op) {
  if (op == "or") return 1;
  if (op == "and") return 2;
  if (op == "==" || op == "!=") return 3;
  if (op == "<" || op == "<=" || op == ">" || op == ">=") return 4;
  if (op == "+" || op == "-") return 5;
  if (op == "*" || op == "/" || op == "%") return 6;
  return 0;  // 不是二元运算符
}

std::string describe(const Token &tok) {
  switch (tok.kind) {
    case TokenKind::Eof: return "文件结尾";
    case TokenKind::Newline: return "换行";
    case TokenKind::Indent: return "缩进";
    case TokenKind::Dedent: return "取消缩进";
    case TokenKind::Number: return "数字 " + std::to_string(tok.intValue);
    case TokenKind::Float: return "浮点数 " + tok.text();
    case TokenKind::Str: return "一段文本";
    case TokenKind::Ident: return "名字 " + tok.text();
    case TokenKind::Kw: return "关键字 " + tok.symbol();
    case TokenKind::Op: return "符号 " + tok.symbol();
  }
  return "文件结尾";
}

}  // namespace

Parser::Parser(std::vector<Token> toks, Source src)
    : toks_(std::move(toks)), src_(std::move(src)) {}

const Token &Parser::peek(size_t n) const {
  size_t idx = i_ + n;
  if (idx >= toks_.size()) idx = toks_.size() - 1;
  return toks_[idx];
}

Token Parser::nextTok() {
  const Token t = toks_[i_ < toks_.size() ? i_ : toks_.size() - 1];
  if (i_ + 1 < toks_.size()) ++i_;
  return t;
}

bool Parser::at(TokenKind kind, const char *value) const {
  const Token &tk = peek(0);
  if (tk.kind != kind) return false;
  if (value == nullptr) return true;
  return tk.vk == ValueKind::Symbol && tk.symbol() == value;
}

bool Parser::atKw(const char *kw) const { return at(TokenKind::Kw, kw); }
bool Parser::atOp(const char *op) const { return at(TokenKind::Op, op); }

void Parser::skipNewlines() {
  while (at(TokenKind::Newline, nullptr)) nextTok();
}

ThesisError Parser::failAt(DiagCode code, const std::string &message, const std::string &hint,
                           const Token &tok) const {
  return ThesisError(message).withCode(code).withFile(src_.file).at(tok.line, tok.col)
      .withHint(hint)
      .withSourceLine(src_.lineText(tok.line));
}

ThesisError Parser::fail(DiagCode code, const std::string &message, const std::string &hint) const {
  return failAt(code, message, hint, peek(0));
}

Token Parser::expect(TokenKind kind, const char *value) {
  if (!at(kind, value)) {
    const std::string want =
        value != nullptr ? "「" + std::string(value) + "」" : std::string(tokenKindName(kind));
    throw failAt(DiagCode::TokenExpected, "这里应该是 " + want + "，但读到了" + describe(peek(0)),
                 "", peek(0));
  }
  return nextTok();
}

Program Parser::parseProgram() {
  Program program;
  program.file = src_.file;
  skipNewlines();
  while (!at(TokenKind::Eof, nullptr)) {
    Decl d;
    if (atKw("pub")) {
      nextTok();
      d.isPublic = true;
      if (!atKw("fn") && !atKw("enum") && !atKw("const") && !atKw("trait") && !atKw("impl"))
        throw fail(DiagCode::DeclExpected, "pub 后面只能声明 fn、enum 或 const", "");
    }
    if (atKw("trait")) {
      d.kind = Decl::Trait;
      d.tr.line = nextTok().line;
      d.tr.name = expect(TokenKind::Ident, nullptr).text();
      if (atOp("<")) throw fail(DiagCode::ArgTypeMismatch, "generic traits are not supported", "");
      expect(TokenKind::Newline, nullptr);
      expect(TokenKind::Indent, nullptr);
      skipNewlines();
      while (!at(TokenKind::Dedent, nullptr)) {
        if (at(TokenKind::Ident, nullptr) && peek(0).text() == "type")
          throw fail(DiagCode::ArgTypeMismatch, "associated types are not supported", "");
        FnDecl method;
        method.line = expect(TokenKind::Kw, "fn").line;
        method.name = expect(TokenKind::Ident, nullptr).text();
        expect(TokenKind::Op, "(");
        method.params = parseParams();
        expect(TokenKind::Op, "->");
        method.hasRet = true;
        method.ret = parseType();
        expect(TokenKind::Newline, nullptr);
        d.tr.methods.push_back(std::move(method));
        skipNewlines();
      }
      expect(TokenKind::Dedent, nullptr);
    } else if (atKw("impl")) {
      d.kind = Decl::Implementation;
      auto &im = d.implementation;
      im.line = nextTok().line;
      if (atOp("<")) throw fail(DiagCode::ArgTypeMismatch, "generic or blanket impls are not supported", "");
      im.trait = parseType();
      expect(TokenKind::Kw, "for");
      im.target = parseType();
      im.name = "$impl$" + std::to_string(im.line);
      expect(TokenKind::Newline, nullptr);
      expect(TokenKind::Indent, nullptr);
      skipNewlines();
      while (!at(TokenKind::Dedent, nullptr)) {
        im.methods.push_back(parseFn());
        skipNewlines();
      }
      expect(TokenKind::Dedent, nullptr);
    } else if (atKw("import")) {
      d.kind = Decl::Import;
      d.im = parseImport();
    } else if (atKw("fn")) {
      d.kind = Decl::Fn;
      d.fn = parseFn();
    } else if (atKw("enum")) {
      d.kind = Decl::Enum;
      d.en = parseEnum();
    } else if (atKw("const")) {
      d.kind = Decl::Const;
      d.co = parseConst();
    } else {
      throw fail(DiagCode::DeclExpected,
                 "文件里只能有 import、fn、enum 或 const，但读到了" + describe(peek(0)), "");
    }
    program.decls.push_back(std::move(d));
    skipNewlines();
  }
  return program;
}

/// `import math` / `import lib/math (gcd)` / `import math as m`
///
/// 路径是**字面路径**(用 `/` 分隔,不带 `.ths`),不是字符串字面量:
/// 它属于语法,不是值 —— 写成 `"math"` 反而会让人以为可以算出路径。
/// 词法层会把 `/` 切成单独的 OP,所以这里自己拼回去。
ImportDecl Parser::parseImport() {
  ImportDecl im;
  im.line = expect(TokenKind::Kw, "import").line;

  const Token first = expect(TokenKind::Ident, nullptr);
  im.path = first.text();
  // 路径的后续段:`/` 后接名字,可以是 `lib/math/helpers` 这种多层。
  while (atOp("/")) {
    nextTok();
    im.path += "/";
    if (at(TokenKind::Ident, nullptr)) {
      im.path += nextTok().text();
    } else {
      throw failAt(DiagCode::TokenExpected,
                   "import 的路径里应该还有一个名字，但读到了" + describe(peek(0)),
                   "例如 import lib/math", peek(0));
    }
  }

  if (atOp("(")) {
    nextTok();
    if (atOp(")")) {
      throw failAt(DiagCode::TokenExpected, "import 的括号里至少要有一个名字", "", peek(0));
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

FnDecl Parser::parseFn() {
  FnDecl f;
  f.line = expect(TokenKind::Kw, "fn").line;
  f.name = expect(TokenKind::Ident, nullptr).text();
  f.typeParams = parseTypeParameters();
  expect(TokenKind::Op, "(");
  f.params = parseParams();
  if (atOp("->")) {
    nextTok();
    f.hasRet = true;
    f.ret = parseType();
  }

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
      expect(TokenKind::Op, "→");
      c.body = parseExpr(1);
    } else {
      c.kind = Clause::Otherwise;
      c.line = nextTok().line;
      expect(TokenKind::Op, "→");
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

/// 一串语句,直到 `Dedent`。
///
/// `when` / `otherwise` 不在这里:**它们开头的行是分支**,归函数体那个子句循环管。
/// 把它们算进来会让函数体的每条分支都被当成一个 `when` 表达式,
/// 「分支表」和「一个值」就再也分不开了。
///
/// 结束条件只有两个:`Dedent`(块写完了),或者别的不是语句的东西 ——
/// 后者留给调用方去报(比如函数体里的 `when`)。
std::vector<Stmt> Parser::parseStmts() {
  std::vector<Stmt> out;
  while (!at(TokenKind::Dedent, nullptr) && !at(TokenKind::Eof, nullptr)) {
    if (atKw("when") || atKw("otherwise")) break;
    out.push_back(parseStmt());
  }
  return out;
}

Stmt Parser::parseStmt() {
  Stmt s;
  s.line = peek(0).line;

  if (atKw("let") || atKw("const")) {
    s.kind = atKw("let") ? Stmt::Let : Stmt::Const;
    s.line = nextTok().line;
    s.name = expect(TokenKind::Ident, nullptr).text();
    // 注解可选:推断才是权威,注解只是写给读者的(`const-design.md` §7)。
    if (atOp(":")) {
      nextTok();
      s.hasAnno = true;
      s.anno = parseType();
    }
    expect(TokenKind::Op, "=");
    s.expr = parseExpr(1);
    // 右值是 `match` 时,它的缩进块已经把行尾和 DEDENT 都吃掉了 —— 和分支体同例。
    if (s.expr.kind != ExprKind::Match) expect(TokenKind::Newline, nullptr);
    return s;
  }

  // 两种循环。头部读完就交给 `parseLoopBody` 收那一块缩进,
  // 块本身也是一串 `Stmt` —— 嵌套是这么来的,不需要第二套语法。
  //
  // 体被压成一个 Block 节点,并且**追加在头部各段之后**:
  // 所以 `while` 的 children 是「条件 + Block」,`for` 是「起点、终点 + Block」,
  // 形状固定 —— `Expr::loopBody()` 就靠「最后一个子节点是体」这一条。
  if (atKw("while")) {
    s.kind = Stmt::Loop;
    const size_t line = nextTok().line;
    Expr cond = parseExpr(1);
    std::vector<Stmt> body = parseLoopBody("while");
    Expr loop = mkWhile(std::move(cond), {}, line);
    loop.children.push_back(bodyToBlock(body, line));
    s.expr = std::move(loop);
    return s;
  }
  if (atKw("for")) {
    s.kind = Stmt::Loop;
    const size_t line = nextTok().line;
    const std::string name = expect(TokenKind::Ident, nullptr).text();
    std::string valueName;
    if (atOp(",")) { nextTok(); valueName = expect(TokenKind::Ident, nullptr).text(); }
    expect(TokenKind::Kw, "in");
    Expr from = parseExpr(1);
    Expr to;
    const bool listLoop = !atOp("..");
    if (listLoop) {
      to = mkUnit(line);
    } else {
      nextTok();
      to = parseExpr(1);
    }
    std::vector<Stmt> body = parseLoopBody("for");
    Expr loop = mkFor(name, std::move(from), std::move(to), {}, line);
    loop.boolValue = listLoop;
    loop.forValueName = valueName;
    loop.children.push_back(bodyToBlock(body, line));
    s.expr = std::move(loop);
    return s;
  }

  if (atKw("break") || atKw("continue")) {
    const bool isBreak = atKw("break");
    s.kind = Stmt::Plain;
    s.line = nextTok().line;
    s.expr = isBreak ? mkBreak(s.line) : mkContinue(s.line);
    expect(TokenKind::Newline, nullptr);
    return s;
  }

  // 剩下的都是表达式行:赋值,或者没人用的表达式(后者由 `T0428` 在类型层报)。
  s.kind = Stmt::Plain;
  const bool multiLine = atKw("match");
  s.expr = parseExpr(1);
  // `match` 自己带着一块缩进,块收完就已经在一行结束了 —— 再要一个 NEWLINE
  // 会把下一条分支或者 DEDENT 当成「多出来的符号」。
  if (!multiLine) expect(TokenKind::Newline, nullptr);
  return s;
}

/// 循环体:头部之后必须换行并缩进,`stmt*`,再回到上一层。
///
/// `break` / `continue` 写在最外层(没有循环包着)时,这里不报 ——
/// 它们是**语法合法、语义非法**的,交给类型层报 `T0447`,
/// 因为那时才知道「在不在循环里」,而且报错时能说清是哪一个。
std::vector<Stmt> Parser::parseLoopBody(const char *what) {
  if (!at(TokenKind::Newline, nullptr)) {
    throw failAt(DiagCode::TokenExpected,
                 std::string(what) + " 后面要换行，循环体写在下一层缩进里",
                 "thesis 的块由缩进决定：" + std::string(what) + " 的条件和它的体不能挤在一行",
                 peek(0));
  }
  nextTok();
  if (!at(TokenKind::Indent, nullptr)) {
    throw failAt(DiagCode::TokenExpected,
                 std::string(what) + " 的循环体是空的",
                 "至少要写一条语句；想表达「什么也不做」的话，把条件写成一次判断就够了",
                 peek(0));
  }
  nextTok();
  std::vector<Stmt> body = parseStmts();
  if (!at(TokenKind::Dedent, nullptr)) {
    throw failAt(DiagCode::TokenExpected, "循环体里这里应该是 Dedent，但读到了 " +
                                              describe(peek(0)),
                 "", peek(0));
  }
  nextTok();
  return body;
}

EnumDecl Parser::parseEnum() {
  EnumDecl e;
  e.line = expect(TokenKind::Kw, "enum").line;
  e.name = expect(TokenKind::Ident, nullptr).text();
  e.typeParams = parseTypeParameters();
  expect(TokenKind::Newline, nullptr);
  expect(TokenKind::Indent, nullptr);

  while (!at(TokenKind::Dedent, nullptr)) {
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
  const Token name = expect(TokenKind::Ident, nullptr);
  if (name.text() == "dyn") throw failAt(DiagCode::UnknownType, "dynamic trait objects are not supported", "", name);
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

Expr Parser::parseExpr(size_t minPrec) {
  Expr left = parseUnary();

  while (true) {
    const Token tk = peek(0);
    if (tk.vk != ValueKind::Symbol || (tk.kind != TokenKind::Op && tk.kind != TokenKind::Kw)) {
      break;
    }
    // 赋值是**最低**优先级、右结合,所以它不进 binaryPrec 那张表:
    // `x = a + b` 必须读成 `x = (a + b)`。`minPrec` 为 0 时才是「这一层的开头」,
    // 所以只在最外层接受它 —— 括号里的 `(x = 1)` 也走 parseExpr(1),那就写不出来了。
    if (minPrec <= 1 && tk.kind == TokenKind::Op && tk.symbol() == "=") {
      // 左边不是名字:走到这里说明是在分支体或括号里写赋值(`when x → y = 1`)。
      // 语法层直接说清楚 —— 这条路径上「给表达式赋值」和「语句写错地方」是同一件事。
      if (left.kind != ExprKind::Ident) {
        throw failAt(DiagCode::AssignToUndefined,
                     "赋值左边要是一个名字，这里是" + std::string(exprKindName(left.kind)),
                     "赋值只能改一个已经存在的名字", tk);
      }
      nextTok();
      // 右结合:`a = b = 1` 读成 `a = (b = 1)`,递归时用同一优先级。
      Expr right = parseExpr(1);
      left = mkAssign(left.text, std::move(right), tk.line);
      continue;
    }
    const long long prec = binaryPrec(tk.symbol());
    if (prec == 0 || prec < static_cast<long long>(minPrec)) break;
    nextTok();
    Expr right = parseExpr(static_cast<size_t>(prec) + 1);
    left = mkBinary(tk.symbol(), std::move(left), std::move(right), tk.line);
  }

  return left;
}

Expr Parser::parseUnary() {
  const Nesting guard(*this, peek(0));
  if (atOp("-")) {
    const Token t = nextTok();
    return mkUnary("-", parseUnary(), t.line);
  }
  // `not` 是前缀、优先级最高: `not a == b` 读成 `(not a) == b`。
  // 想表达「都不等于」要写括号 —— 和 `-` 的规矩一样,不额外发明。
  if (atKw("not")) {
    const Token t = nextTok();
    return mkUnary("not", parseUnary(), t.line);
  }
  return parsePostfix();
}

Expr Parser::parsePostfix() {
  Expr e = parsePrimary();

  while (true) {
    if (atOp(":") && peek(1).isOp(":")) {
      nextTok(); nextTok();
      expect(TokenKind::Op, "<");
      e.typeArgs.push_back(parseType());
      while (atOp(",")) { nextTok(); e.typeArgs.push_back(parseType()); }
      expect(TokenKind::Op, ">");
    } else if (atOp("(")) {
      nextTok();
      std::vector<Expr> args;
      if (!atOp(")")) {
        while (true) {
          args.push_back(parseExpr(1));
          if (atOp(",")) {
            nextTok();
            continue;
          }
          break;
        }
      }
      expect(TokenKind::Op, ")");
      const size_t line = e.line;
      e = mkCall(std::move(e), std::move(args), line);
    } else if (atOp("?")) {
      // 语言没有 `?`(ROADMAP.md §2):它从表达式中间返回,把一条失败出口藏在一个字符里。
      // 词法层还认这个字符,只是为了在这里给一句能照着改的话,而不是「看不懂的字符」。
      throw failAt(DiagCode::TokenExpected,
                   "thesis 没有 ? 运算符：失败怎么传，要在 match 里写成一支",
                   "写成 match 值 / Result.Err(e) → Err(e) / Result.Ok(x) → …（Option 用 Option.None / Option.Some）",
                   peek(0));
    } else if (atOp(".")) {
      nextTok();
      const Token field = expect(TokenKind::Ident, nullptr);
      // `E.V` 和 `x.f` 在语法上是同一个形状。分给谁由**左边是什么**决定:
      // 左边是一个指向类型名的 Ident(`Request`),这一跳是变体路径;
      // 否则是字段投影。语法层不做类型判断,只看形状,所以规则只有一条:
      // 「左边是裸名字」→ Field,「左边是任何别的表达式」→ Proj。
      // 那条 `x.f` 里 x 恰好也叫 `Request` 的歧义不存在:x 不是类型名,
      // 类型层会按 Field 报「没有定义的类型名」。
      if (e.kind == ExprKind::Ident) {
        e = mkField(std::move(e), field.text(), field.line);
      } else {
        e = mkProj(std::move(e), field.text(), field.line);
      }
    } else {
      break;
    }
  }

  return e;
}

Expr Parser::parsePrimary() {
  const Token tk = peek(0);

  switch (tk.kind) {
    case TokenKind::Number:
      nextTok();
      return mkInt(tk.intValue, tk.line);
    case TokenKind::Float: {
      nextTok();
      double value = 0.0;
      if (!parseFloatText(tk.text(), value) || !std::isfinite(value))
        throw failAt(DiagCode::FloatOutOfRange, "浮点字面量超出可解析的有限 Float 范围：" + tk.text(),
            "使用可表示的有限 binary64 数值；过大及舍入到零的范围错误都不会隐式转换", tk);
      return mkFloat(value, tk.line);
    }
    case TokenKind::Str:
      nextTok();
      return mkText(tk.text(), tk.line);
    case TokenKind::StrStart:
      return parseTemplate();
    case TokenKind::Ident:
      nextTok();
      return mkIdent(tk.text(), tk.line);
    case TokenKind::Kw:
      if (tk.isKw("true") || tk.isKw("false")) {
        nextTok();
        return mkBool(tk.isKw("true"), tk.line);
      }
      if (tk.isKw("match")) {
        nextTok();
        return parseMatch(tk.line);
      }
      if (tk.isKw("when")) {
        // 不在这里吃掉 `when` —— `parseWhenExpr` 的循环以 `when` 开头判断支数,
        // 先吃一个就等于把第一支吞了,后面整串分支会全部错位。
        return parseWhenExpr(tk.line);
      }
      // 循环是**语句**,不能出现在值的位置。直接说清楚,而不是让它掉到
      // 「这里应该是一个表达式」—— 那句话对读者没有任何信息量。
      if (tk.isKw("while") || tk.isKw("for")) {
        throw failAt(DiagCode::StatementNotValue, describe(tk) + " 是语句，不能放在这里",
                     "循环不产生值：它只把名字往前推。把循环写在分支之前，"
                     "让它在 `let` 建立的名字上做功，再在分支里读结果",
                     tk);
      }
      if (tk.isKw("break") || tk.isKw("continue")) {
        throw failAt(DiagCode::StatementNotValue, describe(tk) + " 是语句，不能放在这里",
                     "break / continue 各自占一行，写在循环体里", tk);
      }
      break;
    case TokenKind::Op:
      if (tk.symbol() == "(") {
        nextTok();
        return parseParen(tk.line);
      }
      if (tk.symbol() == "[") {
        nextTok();
        return parseList(tk.line);
      }
      if (tk.symbol() == "|") return parseClosure();
      break;
    default:
      break;
  }

  // 读到缩进却在要一个表达式:多缩进了一层。读者真正做错的是**这一层**的边界,
  // 所以说「这里应该是 DEDENT」,而不是「缺一个表达式」——
  // 后一句会让人去找一个根本不缺的表达式。
  if (tk.kind == TokenKind::Indent) {
    throw failAt(DiagCode::TokenExpected,
                 "这里应该是 DEDENT，但读到了" + describe(tk),
                 "缩进决定块：这一层写完了就该退回上一层，不能比上一层更深", tk);
  }

  throw failAt(DiagCode::ExpressionExpected, "这里应该是一个表达式，但读到了" + describe(tk), "",
               tk);
}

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
                 "插值这里应该收尾了，但读到了" + describe(peek(0)), "", peek(0));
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
  Expr inner = parseExpr(1);
  expect(TokenKind::Op, ")");
  return inner;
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
      expect(TokenKind::Op, "→");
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
      expect(TokenKind::Op, "→");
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
    expect(TokenKind::Op, "→");
    e.children.push_back(parseExpr(1));  // 体
  }
  if (atKw("otherwise")) {
    const Token o = nextTok();
    Expr::WhenArm arm;
    arm.isOtherwise = true;
    arm.line = o.line;
    e.whenArms.push_back(arm);
    e.children.push_back(mkUnit(o.line));  // 条件位置的占位
    expect(TokenKind::Op, "→");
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
                     "", peek(0));
      }
      nextTok();
      p.ty = parseType();
      if (atOp("=")) {
        throw failAt(DiagCode::ClosureParamDefault,
                     "闭包的参数不能有默认值：" + p.name + " 后面直接写了「=」", "", peek(0));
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
