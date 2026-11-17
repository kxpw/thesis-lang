// 语法分析:token 流 → AST。
//
// 语法(v0.6):
//
// ```text
// program   := (import | decl)*
// import    := 'import' importPath ('(' name (',' name)* ')')? ('as' IDENT)? NEWLINE
// decl      := fnDecl | enumDecl | constDecl
// constDecl := 'const' IDENT ('=' | ':' type '=') expr NEWLINE
// fnDecl    := 'fn' IDENT '(' params ')' ('->' type)? NEWLINE INDENT body DEDENT
// body      := intent example* stmt* clause+
// intent    := 'intent' STRING NEWLINE
// example   := 'example' expr '=>' expr NEWLINE
// stmt      := letStmt | constStmt
//            | 'while' expr NEWLINE INDENT stmt* DEDENT
//            | 'for' IDENT 'in' expr ('..' expr)? NEWLINE INDENT stmt* DEDENT
//            | 'break' NEWLINE | 'continue' NEWLINE
//            | expr NEWLINE                                     （赋值或裸表达式）
// letStmt   := 'let' IDENT (':' type)? '=' expr NEWLINE
// constStmt := 'const' IDENT ('=' | ':' type '=') expr NEWLINE
// clause    := 'when' expr '→' expr NEWLINE
//            | 'otherwise' '→' expr NEWLINE
// enumDecl  := 'enum' IDENT NEWLINE INDENT variant+ DEDENT
// variant   := IDENT ('(' params ')')? NEWLINE
// type      := IDENT ('<' type (',' type)* '>')? ('->' type)?
// closure   := '|' (IDENT ':' type (',' IDENT ':' type)*)? '|' '→' expr
// match     := 'match' expr NEWLINE INDENT ('when' arm | 'otherwise' '→' expr)* DEDENT
// arm       := pattern '→' expr NEWLINE
// pattern   := path ('(' (IDENT | '_') (',' …)* ')')?
// whenExpr  := 'when' expr '→' expr ('when' expr '→' expr)* 'otherwise' '→' expr
// ```
//
// 表达式:一元 `-` / `not`、二元 `+ - * / % == != < <= > >= and or`、调用、字段访问、
// 字段投影、字面量(整数 / 文本 / true / false / 列表 / `()`)、闭包、`match`、
// `when` 表达式、范围 `a..b`(只在 `for` 的头部出现)。
//
// 注意 `body` 的四段顺序是写死的:intent 在最前面,example 在语句之前,语句在分支之前。
// 这不是排版偏好,是语法 —— 顺序错了直接语法错误。
//
// **循环是语句,不是表达式**。`while` / `for` 不能出现在 `→` 右边或者 `let` 右边:
// 它们不产生值,只推着 `let` 建立的名字往前走。函数体的读法因此是
// 「先把值算出来(`stmt*`),再交给那张表(`clause+`)」—— 表本身没有变。
//
// 循环体是**同一套 `stmt`**,所以嵌套是天然的:`while` 里面可以再写 `for`,
// 里面可以再写 `break` / `continue`。`break` / `continue` 只管最近的一层循环。
//
// `Fn<A, B> -> R` 是函数类型的写法,`->` 只跟 `Fn` 一起出现(别的类型加 `->` 是语法错误)。
//
// **跨行表达式**:`(` 和 `[` 里的换行被词法层吞掉,所以调用、列表、括号分组
// 都可以写多行。缩进在续行里不产生块 —— 这一点由 lexer 负责。
#pragma once

#include <string>
#include <vector>

#include "thesis/ast.h"
#include "thesis/error.h"
#include "thesis/lexer.h"

namespace thesis {

/// 一步到位:源码 → AST。
Program parse(const std::string &source, const std::string &file);

struct Parser {
  Parser(std::vector<Token> toks, Source src);

  Program parseProgram();

 private:
  std::vector<Token> toks_;
  size_t i_ = 0;
  Source src_;
  /// 写成 `->` 的分支箭头的行/列，最终交给 `Program::branchArrows`。
  std::vector<ArrowMark> branchArrows_;
  /// 当前的前缀深度。
  ///
  /// `parseUnary` 的 `-` / `not` / 括号 / 列表全是**直接递归**,不经过
  /// `parseExpr`:
  /// `parseExpr(1)` 只在解析二元运算时才往下递归,而一串前缀不会碰到它。
  /// 以前没上限,`-----…x` 这种输入带着一行就足够把栈打爆。
  /// 这个数目比任何真实代码深得多(人写的嵌套表达式很少过 20 层)。
  static constexpr size_t kMaxNesting = 256;
  size_t nesting_ = 0;

  const Token &peek(size_t n) const;
  Token nextTok();
  bool at(TokenKind kind, const char *value) const;
  bool atKw(const char *kw) const;
  bool atOp(const char *op) const;
  void skipNewlines();

  ThesisError failAt(DiagCode code, const std::string &message, const std::string &hint,
                     const Token &tok) const;
  ThesisError fail(DiagCode code, const std::string &message, const std::string &hint) const;
  Token expect(TokenKind kind, const char *value);
  /// 分支箭头：`→` 与 `->` 都接受；写成 `->` 时记下位置，交给格式化器统一成 `→`。
  Token expectBranchArrow();

  /// 插值字符串:走到 `parsePrimary` 见到 `STR_START` 时调用。
  Expr parseTemplate();
  /// `match 值` 之后的缩进块。`match` 关键字已经被吃掉。
  Expr parseMatch(size_t line);
  /// `when 条件 → 值 … otherwise → 值`,返回 When 节点。
  Expr parseWhenExpr(size_t line);
  /// 列表 `[a, b, …]`;`[` 已经被吃掉。
  Expr parseList(size_t line);
  /// 括号分组 `( … )`;`(` 已经被吃掉。空括号返回 Unit。
  Expr parseParen(size_t line);

  ImportDecl parseImport();
  FnDecl parseFn();
  /// `extern fn` 声明（4.1）：签名照 `fn`，另外读 `library` / `symbol` 子句。
  ExternalDecl parseExternal();
  EnumDecl parseEnum();
  ConstDecl parseConst();
  bool startsPreludeLine() const;
  /// 解析**一串语句**,直到 `Dedent`。调用方已经吃掉了 `Indent`(或者本来
  /// 就不需要:函数体的第一条语句和 `intent` 同宽)。
  ///
  /// 循环体也走这里 —— 这正是「循环体就是函数体去掉分支表」那句话的实现:
  /// 两者是同一个函数,只是收尾的 token 不同(函数体后面还有 `clause*`)。
  std::vector<Stmt> parseStmts();
  /// 一条语句。`let` / `const` / `while` / `for` / `break` / `continue` /
  /// 普通表达式行都在这里分流。
  Stmt parseStmt();
  /// 循环体:``NEWLINE INDENT stmt*``。调用方已经吃掉了头部(条件或 `..` 的两端)。
  /// `what` 是 `while` / `for`,只用来写诊断文字。
  std::vector<Stmt> parseLoopBody(const char *what);
  std::vector<Param> parseParams();
  TypeRef parseType();
  std::vector<TypeParameter> parseTypeParameters();
  Expr parseExpr(size_t minPrec);
  Expr parseUnary();
  Expr parsePostfix();
  Expr parsePrimary();
  Expr parseClosure();

  /// 递归深度的 RAII 计数。超限时抛语法错误,而不是让进程撞上栈溢位 ——
  /// 那是没法给用户看的失败方式(`thesis check` 直接崩,没有任何诊断)。
  class Nesting {
   public:
    Nesting(Parser &p, const Token &tok) : p_(p) {
      if (++p_.nesting_ > kMaxNesting) {
        --p_.nesting_;
        throw p_.failAt(DiagCode::StatementNotValue,
                        "嵌套太深（超过 " + std::to_string(kMaxNesting) + " 层）",
                        "把这一层拆开：嵌套不是写作风格，而是阅读成本的直接来源", tok);
      }
    }
    ~Nesting() { --p_.nesting_; }
    Nesting(const Nesting &) = delete;
    Nesting &operator=(const Nesting &) = delete;

   private:
    Parser &p_;
  };
};

}  // namespace thesis
