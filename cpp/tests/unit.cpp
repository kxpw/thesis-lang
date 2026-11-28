// 单元测试:前端每一段的内部契约。
//
// 断言的是**函数级**行为,不涉及命令行、退出码、颜色那些(那批在 tests/cli.cpp),
// 也不涉及诊断文本的逐字节形状(那批在 tests/golden.cpp 的快照里)。
//
// 例外是码表那几条:它断言的是契约本身——形状、唯一性、反查,
// 以及「加码不会改动人读的诊断文本」。

#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "thesis/ast_json.h"
#include "thesis/checker.h"
#include "thesis/codes.h"
#include "thesis/error.h"
#include "thesis/format.h"
#include "thesis/float.h"
#include "thesis/source_format.h"
#include "thesis/lexer.h"
#include "thesis/parser.h"
#include "thesis/run.h"
#include "thesis/types.h"
#include "thesis/utf8.h"

namespace {

using namespace thesis;

int g_failures = 0;
const char *g_case = "";

void report(const char *file, int line, const std::string &what) {
  ++g_failures;
  std::printf("  FAIL %s  %s:%d\n    %s\n", g_case, file, line, what.c_str());
}

#define REQUIRE(cond)                                              \
  do {                                                             \
    if (!(cond)) report(__FILE__, __LINE__, "期望为真:" #cond);    \
  } while (false)

#define REQUIRE_EQ(a, b)                                                    \
  do {                                                                      \
    if (!((a) == (b))) {                                                    \
      report(__FILE__, __LINE__,                                           \
             std::string("不等: ") + #a + " == " + #b);                     \
    }                                                                       \
  } while (false)

/// 抛出的诊断。没抛就是 `threw == false`,断言能区分「没错」和「错在别处」。
struct Caught {
  bool threw = false;
  std::string message;
  size_t line = 0;
  DiagCode code = DiagCode::None;
};

template <class F>
Caught captureError(F &&f) {
  try {
    f();
  } catch (const ThesisError &e) {
    return Caught{true, e.message, e.line, e.code};
  } catch (const std::exception &e) {
    return Caught{true, std::string("非诊断异常:") + e.what(), 0, DiagCode::None};
  }
  return Caught{};
}

Source srcFor(const std::string &text, const std::string &file) {
  return Source(file, splitLines(text));
}

std::vector<Token> lex(const std::string &src) {
  return tokenize(src, srcFor(src, "test.ths"));
}

std::vector<std::string> kinds(const std::string &src) {
  std::vector<std::string> out;
  for (const Token &t : lex(src)) out.push_back(t.kindName());
  return out;
}

std::string joined(const std::vector<std::string> &parts) {
  std::string out;
  for (const std::string &p : parts) {
    if (!out.empty()) out += " ";
    out += p;
  }
  return out;
}

Program p(const std::string &src) { return parse(src, "test.ths"); }

/// 在一棵推断过的 AST 里找第一个闭包节点。测试要检查 `captures`,
/// 而它藏在其中一条 `let` 里,没别的入口能拿到。
const Expr *findClosureIn(const Expr &e) {
  if (e.kind == ExprKind::Closure) return &e;
  for (const Expr &c : e.children) {
    if (const Expr *hit = findClosureIn(c)) return hit;
  }
  return nullptr;
}

/// 从整个程序里找闭包(遍历所有函数体)。
const Expr *findClosure(const Program &prog) {
  for (const Decl &d : prog.decls) {
    if (d.kind != Decl::Fn) continue;
    for (const Stmt &s : d.fn.prelude) {
      if (const Expr *hit = findClosureIn(s.expr)) return hit;
    }
    for (const Clause &c : d.fn.clauses) {
      if (const Expr *hit = findClosureIn(c.body)) return hit;
      if (const Expr *hit = findClosureIn(c.cond)) return hit;
    }
  }
  return nullptr;
}

/* ---------- lexer ---------- */

void lexes_a_function() {
  g_case = "lexer: lexes_a_function";
  std::vector<std::string> want = {"KW",   "IDENT", "OP",    "IDENT", "OP",    "IDENT",
                                   "OP",   "OP",    "IDENT", "NEWLINE", "INDENT", "KW",
                                   "STRING", "NEWLINE", "DEDENT", "EOF"};
  REQUIRE_EQ(joined(kinds("fn greet(name: Text) -> Text\n  intent \"hi\"\n")),
             joined(want));
}

void longest_operator_wins() {
  g_case = "lexer: longest_operator_wins";
  bool found = false;
  for (const Token &t : lex("example f(1) => 2\n")) {
    if (t.isOp("=>")) found = t.kind == TokenKind::Op;
  }
  REQUIRE(found);
}

void tab_indent_is_rejected() {
  g_case = "lexer: tab_indent_is_rejected";
  Caught c = captureError([] { lex("fn f()\n\tsomething\n"); });
  REQUIRE(c.threw);
  REQUIRE(c.message.find("制表符") != std::string::npos);
  REQUIRE_EQ(c.line, size_t(2));
}

void blank_lines_and_comments_do_not_end_a_block() {
  g_case = "lexer: blank_lines_and_comments_do_not_end_a_block";
  size_t dedents = 0;
  for (const Token &t : lex("fn f()\n  intent \"hi\"\n\n  # 注释\n  otherwise → 1\n")) {
    if (t.kind == TokenKind::Dedent) ++dedents;
  }
  REQUIRE_EQ(dedents, size_t(1));
}

void dedent_matches_javascript() {
  g_case = "lexer: dedent_matches_javascript";
  REQUIRE_EQ(dedent("\n    第一行，\n    第二行。\n  "), std::string("第一行，\n第二行。"));
  // 相对缩进保留
  REQUIRE_EQ(dedent("\n    a\n        b\n  "), std::string("a\n    b"));
  // 和 JS 的 `/\n[ ]*$/` 一样：只有「换行 + 空格」结尾才会被砍掉。
  REQUIRE_EQ(dedent("\n    a\n      b\n"), std::string("a\n  b\n"));
}

void unicode_columns_are_char_based() {
  g_case = "lexer: unicode_columns_are_char_based";
  size_t col = 0;
  for (const Token &t : lex("  otherwise → x\n")) {
    if (t.vk == ValueKind::Text && t.strValue == "x") col = t.col;
  }
  REQUIRE_EQ(col, size_t(15));
}

void unterminated_things_are_errors_not_panics() {
  g_case = "lexer: unterminated_things_are_errors_not_panics";
  REQUIRE(captureError([] { lex("fn f()\n  intent \"oops\n"); }).threw);
  REQUIRE(captureError([] { lex("fn f()\n  intent \"\"\"oops\n"); }).threw);
  REQUIRE(captureError([] { lex("fn f() @\n"); }).threw);
}

void integer_overflow_is_reported() {
  g_case = "lexer: integer_overflow_is_reported";
  Caught c = captureError([] { lex("99999999999999999999\n"); });
  REQUIRE(c.threw);
  REQUIRE(c.message.find("超出范围") != std::string::npos);
}

/* ---------- parser ---------- */

void parses_a_full_function() {
  g_case = "parser: parses_a_full_function";
  const std::string src = "fn sign(n: Int) -> Text\n"
                          "\n"
                          "  intent \"符号。\"\n"
                          "  example sign(-3) => \"negative\"\n"
                          "\n"
                          "  when n < 0 → \"negative\"\n"
                          "  when n == 0 → \"zero\"\n"
                          "  otherwise → \"positive\"\n";
  Program prog = p(src);
  REQUIRE_EQ(prog.decls.size(), size_t(1));
  const Decl &d = prog.decls[0];
  REQUIRE(d.kind == Decl::Fn);
  REQUIRE_EQ(d.fn.name, std::string("sign"));
  REQUIRE_EQ(d.fn.params.size(), size_t(1));
  REQUIRE(d.fn.hasRet);
  REQUIRE_EQ(d.fn.ret.name, std::string("Text"));
  REQUIRE(d.fn.hasIntent);
  REQUIRE_EQ(d.fn.intent.text, std::string("符号。"));
  REQUIRE_EQ(d.fn.examples.size(), size_t(1));
  REQUIRE_EQ(d.fn.clauses.size(), size_t(3));
  REQUIRE(std::string(d.fn.clauses[2].kindName()) == "otherwise");
}

void pratt_precedence_matches_js() {
  g_case = "parser: pratt_precedence_matches_js";
  Program prog = p("fn f() -> Int\n  intent \"p\"\n  otherwise → 1 + 2 * 3 == 7 and true\n");
  const Clause &clause = prog.decls[0].fn.clauses[0];
  REQUIRE(clause.kind == Clause::Otherwise);
  REQUIRE(clause.body.kind == ExprKind::Binary);
  REQUIRE_EQ(clause.body.text, std::string("and"));
}

void parses_generic_types_and_defaults() {
  g_case = "parser: parses_generic_types_and_defaults";
  Program prog =
      p("fn f(a: Result<Int, Text>, b: Int = 3) -> Unit\n  intent \"g\"\n  otherwise → ()\n");
  const FnDecl &f = prog.decls[0].fn;
  REQUIRE_EQ(f.params[0].ty.name, std::string("Result"));
  REQUIRE_EQ(f.params[0].ty.args.size(), size_t(2));
  REQUIRE(f.params[1].hasDefault);
}

void parses_enum_with_variants() {
  g_case = "parser: parses_enum_with_variants";
  Program prog = p("enum E\n  A\n  B(x: Int)\n");
  REQUIRE(prog.decls[0].kind == Decl::Enum);
  REQUIRE_EQ(prog.decls[0].en.variants.size(), size_t(2));
  REQUIRE_EQ(prog.decls[0].en.variants[1].params.size(), size_t(1));
}

void body_order_is_part_of_the_grammar() {
  g_case = "parser: body_order_is_part_of_the_grammar";
  // otherwise 在前、intent 在后 → 语法错误
  REQUIRE(captureError([] { parse("fn f() -> Int\n  otherwise → 1\n  intent \"晚到的意图\"\n",
                                  "t.ths"); })
              .threw);
}

void reports_what_was_expected() {
  g_case = "parser: reports_what_was_expected";
  // 一个没关上的括号:词法层的延续规则会把后面的行都吞进括号里,
  // 所以错误落在文件末尾的「括号没有关上」,而不是某一行「这里应该是 NEWLINE」。
  // 要点不变:消息必须说清**期待什么**、在哪。
  Caught c = captureError([] { parse("fn f(\n", "t.ths"); });
  REQUIRE(c.threw);
  REQUIRE(c.message.find("括号") != std::string::npos);
  REQUIRE(c.code == DiagCode::UnclosedParen);
}

/* ---------- checker ---------- */

Caught checkOf(const std::string &src) {
  return captureError([&] {
    Program prog = parse(src, "test.ths");
    check(prog, srcFor(src, "test.ths"));
  });
}

void missing_intent_is_an_error() {
  g_case = "checker: missing_intent_is_an_error";
  Caught c = checkOf("fn add(a: Int, b: Int) -> Int\n"
                     "  example add(1, 2) => 3\n"
                     "  otherwise → a + b\n");
  REQUIRE(c.threw);
  REQUIRE(c.message.find("没有 intent") != std::string::npos);
  REQUIRE_EQ(c.line, size_t(1));
}

void chain_must_end_with_otherwise() {
  g_case = "checker: chain_must_end_with_otherwise";
  Caught c = checkOf("fn f(n: Int) -> Int\n"
                     "  intent \"测试。\"\n"
                     "  example f(0) => 1\n"
                     "  when n < 10 → 1\n");
  REQUIRE(c.threw);
  REQUIRE(c.message.find("最后一个分支不是 otherwise") != std::string::npos);
}

void example_arity_is_checked() {
  g_case = "checker: example_arity_is_checked";
  Caught c = checkOf("fn add(a: Int, b: Int) -> Int\n"
                     "  intent \"相加。\"\n"
                     "  example add(1) => 1\n"
                     "  otherwise → a + b\n");
  REQUIRE(c.threw);
  REQUIRE(c.message.find("需要 2–2 个参数") != std::string::npos);
}

void duplicate_names_are_rejected() {
  g_case = "checker: duplicate_names_are_rejected";
  Caught c = checkOf("fn f() -> Int\n"
                     "  intent \"一。\"\n"
                     "  otherwise → 1\n"
                     "\n"
                     "fn f() -> Int\n"
                     "  intent \"二。\"\n"
                     "  otherwise → 2\n");
  REQUIRE(c.threw);
  REQUIRE(c.message.find("重复定义") != std::string::npos);
}

void duplicate_variants_are_rejected() {
  g_case = "checker: duplicate_variants_are_rejected";
  Caught c = checkOf("enum E\n  A\n  A\n");
  REQUIRE(c.threw);
  REQUIRE(c.message.find("重复了") != std::string::npos);
}

void missing_example_is_only_a_warning() {
  g_case = "checker: missing_example_is_only_a_warning";
  const std::string src = "fn f() -> Int\n  intent \"x。\"\n  otherwise → 1\n";
  Program prog = p(src);
  Checked checked = check(prog, srcFor(src, "test.ths"));
  REQUIRE_EQ(checked.warnings.size(), size_t(1));
}

/* ---------- error ---------- */

void formats_location_source_line_caret_and_hint() {
  g_case = "error: formats_location_source_line_caret_and_hint";
  ThesisError err("没有定义的名字 x");
  err.withFile("a.ths").at(3, 5).withSourceLine("  otherwise → x").withHint("检查拼写");

  std::vector<std::string> lines;
  std::string text = err.format();
  size_t row = 0;
  while (true) {
    size_t nl = text.find('\n', row);
    if (nl == std::string::npos) {
      lines.push_back(text.substr(row, nl));
      break;
    }
    lines.push_back(text.substr(row, nl - row));
    row = nl + 1;
  }
  REQUIRE_EQ(lines.size(), size_t(4));
  if (lines.size() == 4) {
    REQUIRE_EQ(lines[0], std::string("a.ths:3:5: 没有定义的名字 x"));
    REQUIRE_EQ(lines[1], std::string("    otherwise → x"));
    REQUIRE_EQ(lines[2], std::string("      ^"));
    REQUIRE_EQ(lines[3], std::string("  hint: 检查拼写"));
  }
}

void omits_unknown_location_and_empty_hint() {
  g_case = "error: omits_unknown_location_and_empty_hint";
  ThesisError err("boom");
  err.withFile("a.ths");
  REQUIRE_EQ(err.format(), std::string("a.ths: boom"));
}

/* ---------- format ---------- */

void quotes_text_like_source_literals() {
  g_case = "format: quotes_text_like_source_literals";
  REQUIRE_EQ(quote("hi"), std::string("\"hi\""));
  REQUIRE_EQ(quote("a\nb"), std::string("\"a\\nb\""));
}

void json_escaping_matches_stringify() {
  g_case = "format: json_escaping_matches_stringify";
  // JSON.stringify 不转义 DEL / U+2028 / `<`
  REQUIRE_EQ(jsonQuote("\x7f"), std::string("\"").append(1, '\x7f').append(1, '"'));
  REQUIRE_EQ(jsonQuote("<&>"), std::string("\"<&>\""));
  REQUIRE_EQ(jsonQuote("\x01"), std::string("\"\\u0001\""));
}

/* ---------- ast_json ---------- */

void empty_program_serializes_like_js() {
  g_case = "ast_json: empty_program_serializes_like_js";
  Program prog;
  prog.file = "t.ths";
  REQUIRE_EQ(programToJson(prog),
             std::string("{\n  \"kind\": \"program\",\n  \"decls\": [],\n  \"file\": \"t.ths\"\n}"));
}

void fn_with_null_intent_and_ret() {
  g_case = "ast_json: fn_with_null_intent_and_ret";
  // 返回类型必填（1.10）之后，AST JSON 里不再可能出现 ret=null；
  // 这里改验证显式 `-> Unit` 的形状，以及同名规则本身。
  std::string json = programToJson(p("fn f() -> Unit\n  intent \"x\"\n  otherwise → ()\n"));
  REQUIRE(json.find("\"kind\": \"unit\"") != std::string::npos);
  REQUIRE(json.find("\"params\": []") != std::string::npos);
  Caught missing = captureError([&] { parse("fn f()\n  intent \"x\"\n  otherwise → 1\n", "t.ths"); });
  REQUIRE(missing.threw);
  REQUIRE_EQ(missing.code, DiagCode::MissingReturnType);
}

void param_default_serializes_as_null() {
  g_case = "ast_json: param_default_serializes_as_null";
  std::string json = programToJson(p("fn f(a: Int) -> Int\n  intent \"x\"\n  otherwise → a\n"));
  REQUIRE(json.find("\"def\": null") != std::string::npos);
}

/* ---------- types ---------- */

Caught inferOf(const std::string &src) {
  return captureError([&] {
    Program prog = parse(src, "t.ths");
    inferTypes(prog);
  });
}

void infers_arithmetic_and_text() {
  g_case = "types: infers_arithmetic_and_text";
  REQUIRE(!inferOf("fn f(n: Int) -> Int\n  intent \"x\"\n  otherwise → n * 2 + 1\n").threw);
}

void rejects_int_plus_text() {
  g_case = "types: rejects_int_plus_text";
  Caught c = inferOf("fn f(s: Text) -> Int\n  intent \"x\"\n  otherwise → s + 1\n");
  REQUIRE(c.threw);
  REQUIRE(c.message.find("不能用在") != std::string::npos);
}

void rejects_when_condition_that_is_not_bool() {
  g_case = "types: rejects_when_condition_that_is_not_bool";
  Caught c =
      inferOf("fn f(n: Int) -> Int\n  intent \"x\"\n  when n → 1\n  otherwise → 2\n");
  REQUIRE(c.threw);
  REQUIRE(c.message.find("必须是 Bool") != std::string::npos);
}

void rejects_unknown_name() {
  g_case = "types: rejects_unknown_name";
  Caught c = inferOf("fn f(n: Int) -> Int\n  intent \"x\"\n  otherwise → n + m\n");
  REQUIRE(c.threw);
  REQUIRE(c.message.find("没有定义的名字 m") != std::string::npos);
}

void assigns_distinct_variant_numbers() {
  g_case = "types: assigns_distinct_variant_numbers";
  Program prog = p("enum S\n  A\n  B\n\nfn f(n: Int) -> S\n  intent \"x\"\n  otherwise → S.A\n");
  Typed typed = inferTypes(prog);
  REQUIRE_EQ(typed.variants.all().size(), size_t(2));
  std::optional<long long> a = typed.variants.indexOf("S", "A");
  std::optional<long long> b = typed.variants.indexOf("S", "B");
  REQUIRE(a.has_value() && *a == 0);
  REQUIRE(b.has_value() && *b == 1);
}

/* ---------- Result 是独立类型 ---------- */

/* ---------- 1.10 一种写法 ---------- */

void none_has_a_single_spelling() {
  g_case = "types: none_has_a_single_spelling";
  // 表达式里只留 `None`；`none`、`None()`、`Option.None` 各报一条改法明确的诊断。
  for (const char *spelling : {"none", "None()", "Option.None"}) {
    Caught c = inferOf(std::string("fn f() -> Option<Int>\n  intent \"x\"\n  otherwise → ") +
                       spelling + "\n");
    REQUIRE(c.threw);
    REQUIRE_EQ(c.code, DiagCode::NoneSpelling);
  }
  // `match` 的模式里仍然写全名；裸 `None` 仍然是唯一写法。
  REQUIRE(!inferOf("fn f(x: Option<Int>) -> Int\n  intent \"x\"\n  otherwise → match x\n    Option.Some(v) → v\n    Option.None → 0\n").threw);
  REQUIRE(!inferOf("fn f() -> Option<Int>\n  intent \"x\"\n  otherwise → None\n").threw);
}

void foreign_habit_keywords_get_their_own_message() {
  g_case = "parser: foreign_habit_keywords_get_their_own_message";
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"if", "没有 if"},       {"else", "没有 if"},      {"return", "没有 return"},
      {"null", "没有空值"},     {"nil", "没有空值"},      {"try", "没有异常"},
      {"catch", "没有异常"},    {"throw", "没有异常"},    {"var", "没有 var"},
      {"mut", "没有 mut"},      {"class", "没有 class"},  {"struct", "没有 struct"},
      {"async", "不分同步和异步"}, {"await", "不分同步和异步"},
  };
  for (const auto &c : cases) {
    Caught captured = captureError([&] {
      parse("fn f() -> Int\n  intent \"x\"\n  otherwise → " + c.first + " 1\n", "t.ths");
    });
    REQUIRE(captured.threw);
    REQUIRE_EQ(captured.code, DiagCode::ForeignKeyword);
    REQUIRE(captured.message.find(c.second) != std::string::npos);
  }
}

void reserved_words_are_rejected_as_names() {
  g_case = "parser: reserved_words_are_rejected_as_names";
  // `extern` 在 4.1、`derive` 在 6.4、`spawn` 在 6.1 都已落地成真关键字，不再是保留词。
  for (const char *word : {"select", "type", "where"}) {
    Caught c = captureError([&] {
      parse(std::string("fn ") + word + "() -> Int\n  intent \"x\"\n  otherwise → 1\n",
            "t.ths");
    });
    REQUIRE(c.threw);
    REQUIRE_EQ(c.code, DiagCode::ReservedWord);
  }
  // `derive` 当名字用：报的是「读到了一个关键字」，不是「保留给将来」。
  Caught c = captureError([&] {
    parse("fn derive() -> Int\n  intent \"x\"\n  otherwise → 1\n", "t.ths");
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::TokenExpected);
  REQUIRE(c.message.find("关键字 derive") != std::string::npos);
}

void redundant_annotation_warns_with_a_fix() {
  g_case = "types: redundant_annotation_warns_with_a_fix";
  const std::string source =
      "fn f(n: Int) -> Int\n  intent \"x\"\n  let x: Int = n + 1\n  otherwise → x\n";
  Program prog = parse(source, "t.ths");
  Source src = srcFor(source, "t.ths");
  Typed typed = inferTypes(prog, false, {}, &src);
  REQUIRE_EQ(typed.warnings.size(), size_t(1));
  const Warning &w = typed.warnings[0];
  REQUIRE_EQ(w.line, size_t(3));
  REQUIRE_EQ(w.fixLine, size_t(3));
  REQUIRE(w.fixEndCol > w.fixCol);
  REQUIRE(w.fixReplacement == " ");
  // JSON 里带结构化的修复：位置 + 替换文本。
  REQUIRE(w.formatJson().find("\"level\":\"warning\"") != std::string::npos);
  REQUIRE(w.formatJson().find("\"fix\":{\"line\":3") != std::string::npos);
  REQUIRE(w.formatJson().find("\"replacement\":\" \"") != std::string::npos);
  // 应用修复（删掉 `: Int`）之后再推一遍，不再有这条警告。
  const std::vector<std::string> lines = splitLines(source);
  std::string fixed = lines[2];
  fixed.erase(w.fixCol - 1, w.fixEndCol - w.fixCol);
  fixed.insert(w.fixCol - 1, w.fixReplacement);
  const std::string patched = lines[0] + "\n" + lines[1] + "\n" + fixed + "\n" + lines[3] + "\n";
  Program prog2 = parse(patched, "t.ths");
  Source src2 = srcFor(patched, "t.ths");
  REQUIRE(inferTypes(prog2, false, {}, &src2).warnings.empty());
  // 上下文必需的标注（空列表、None）不是「多余的」。
  const std::string needsContext =
      "fn f() -> List<Int>\n  intent \"x\"\n  let xs: List<Int> = []\n  otherwise → xs\n";
  Program prog3 = parse(needsContext, "t.ths");
  Source src3 = srcFor(needsContext, "t.ths");
  REQUIRE(inferTypes(prog3, false, {}, &src3).warnings.empty());
}

void shadowing_a_top_level_const_warns_in_three_places() {
  g_case = "types: shadowing_a_top_level_const_warns_in_three_places";
  const std::string head = "const MAX = 10\n\nfn f() -> Int\n";
  // let / const 写在函数体里（第 5 行），形参写在签名里（第 3 行）。
  for (const auto &c : std::vector<std::pair<std::string, size_t>>{
           {"  let MAX = 1\n", 5}, {"  const MAX = 1\n", 5}}) {
    const std::string source = head + "  intent \"x\"\n" + c.first + "  otherwise → MAX\n";
    Program prog = parse(source, "t.ths");
    Source src = srcFor(source, "t.ths");
    Typed typed = inferTypes(prog, false, {}, &src);
    REQUIRE_EQ(typed.warnings.size(), size_t(1));
    REQUIRE_EQ(typed.warnings[0].line, c.second);
    REQUIRE(typed.warnings[0].message.find("第 " + std::to_string(c.second) + " 行") !=
            std::string::npos);
    REQUIRE(typed.warnings[0].message.find("第 1 行") != std::string::npos);
  }
  const std::string paramSource =
      "const MAX = 10\n\nfn f(MAX: Int) -> Int\n  intent \"x\"\n  otherwise → MAX\n";
  Program prog = parse(paramSource, "t.ths");
  Source src = srcFor(paramSource, "t.ths");
  Typed typed = inferTypes(prog, false, {}, &src);
  REQUIRE_EQ(typed.warnings.size(), size_t(1));
  REQUIRE_EQ(typed.warnings[0].line, size_t(3));
  REQUIRE(typed.warnings[0].message.find("第 3 行") != std::string::npos);
}

void language_diagnostics_always_carry_a_line() {
  g_case = "types: language diagnostics always carry a line";
  // 标准 ⑤：语言诊断必须带行号。这里挑的是一批曾经抛在 line 0 的路径
  // （泛型嵌套/实例化上限、类型实参、未绑定类型、泛型枚举实参数目、
  //  None 元素类型、只写一支的 Result、未满足的约束）；具体码不重要，
  // 要钉的是「码非空且 line > 0」。这里走的路径和 `thesis check` 相同
  // （compileFrontend 的规则检查 + inferTypes 的推断）。
  const auto checkOf = [](const std::string &src) {
    return captureError([&] {
      Compiled c = compileFrontend(src, "t.ths");
      Source s = srcFor(src, "t.ths");
      inferTypes(c.program, /*requireExhaustive=*/true, {}, &s);
    });
  };
  const std::vector<std::string> programs = {
      "fn grow<T>(x: T) -> Int\n  intent \"x\"\n  otherwise → grow([x])\nfn value() -> Int\n  intent \"x\"\n  otherwise → grow(1)\n",
      "fn first<T>(a: T, b: T) -> T\n  intent \"x\"\n  otherwise → a\nfn value() -> Int\n  intent \"x\"\n  otherwise → first(1, \"bad\")\n",
      "fn make<T>() -> T\n  intent \"x\"\n  otherwise → make::<T>()\nfn value() -> Int\n  intent \"x\"\n  otherwise → make()\n",
      "enum Box<T>\n  Value(value: T)\nfn bad(x: Box<Int, Text>) -> Int\n  intent \"x\"\n  otherwise → 1\n",
      "fn f() -> Int\n  intent \"x\"\n  let o = None\n  otherwise → 1\n",
      "enum E\n  Bad\nfn f(n: Int) -> Int\n  intent \"x\"\n  let r = Ok(n)\n  otherwise → n\n",
      "trait Measure\n  fn measure(self: Self) -> Int\nfn value<T: Measure>(x: T) -> Int\n  intent \"x\"\n  otherwise → Measure.measure(x)\nfn v() -> Int\n  intent \"x\"\n  otherwise → value(true)\n",
  };
  for (const std::string &src : programs) {
    Caught c = checkOf(src);
    REQUIRE(c.threw);
    REQUIRE(c.code != DiagCode::None);
    REQUIRE(c.line > 0);
  }
}

void option_inference_and_typed_payloads() {
  g_case = "types: option_inference_and_typed_payloads";
  auto prog = p(R"(fn keep(value: Option<Text>) -> Option<Text>
  intent "identity"
  otherwise → value
fn build() -> Option<Text>
  intent "context"
  let empty: Option<Text> = None
  let mixed = when true → None otherwise → Some("text")
  let copied = keep(None)
  otherwise → mixed
)");
  inferTypes(prog);
  const auto &prelude = prog.decls[1].fn.prelude;
  REQUIRE_EQ(prelude[0].expr.ty, Ty::option(Ty(Ty::Text)));
  REQUIRE_EQ(prelude[1].expr.ty, Ty::option(Ty(Ty::Text)));
  REQUIRE_EQ(prelude[1].expr.childAt(1).ty, Ty::option(Ty(Ty::Text)));
  REQUIRE_EQ(prelude[2].expr.argAt(0).ty, Ty::option(Ty(Ty::Text)));
  Compiled c = compileFrontend(R"(fn build() -> Option<List<Int>>
  intent "nonliteral payload"
  let items = [1, 2]
  otherwise → Option.Some(items)
)", "option.ths");
  const std::string ir = compileIR(c);
  REQUIRE(ir.find("{ i8, ptr }") != std::string::npos);
  REQUIRE(ir.find("call ptr @thesis_list_alloc(") != std::string::npos);
}

void option_and_result_match_diagnostics() {
  g_case = "types: option_and_result_match_diagnostics";
  const std::vector<std::pair<std::string, DiagCode>> cases = {
    {"fn f() -> Option<Missing>\n  otherwise → None\n", DiagCode::UnknownType},
    {"fn f() -> Option<Int, Text>\n  otherwise → None\n", DiagCode::ArgTypeMismatch},
    {"fn f() -> Int\n  let absent = None\n  otherwise → 1\n", DiagCode::UnknownType},
    {"fn f() -> Option<Int>\n  otherwise → Some(\"bad\")\n", DiagCode::ArgTypeMismatch},
    {"fn f() -> Int\n  otherwise → Unknown.Some(1)\n", DiagCode::UnknownTypeName},
    // 语言没有 `?`(ROADMAP.md §2):写了就是语法错,而且报在那个字符上。
    {"fn f(x: Option<Int>) -> Option<Int>\n  otherwise → Some(x?)\n", DiagCode::TokenExpected},
    {"enum E\n  Bad\nfn f(x: Result<Int, E>) -> Result<Int, E>\n  let v = x?\n  otherwise → Ok(v)\n", DiagCode::TokenExpected},
    // `Result` 只有一个出口:match,两支都要写。
    {"enum E\n  Bad\nfn f(x: Result<Int, E>) -> Int\n  otherwise → match x\n    Result.Ok(v) → v\n", DiagCode::MatchNotExhaustive},
    {"enum E\n  Bad\nfn f(x: Result<Int, E>) -> Int\n  otherwise → match x\n    Result.Ok(v) → v\n    Result.Err → 0\n", DiagCode::MatchBinderArity},
    {"enum E\n  Bad\nfn f(x: Result<Int, E>) -> Int\n  otherwise → match x\n    Result.Ok(v) → v\n    Result.Some(e) → 0\n", DiagCode::UnknownVariant},
    {"enum E\n  Bad\nfn f(x: Result<Int, E>) -> Int\n  otherwise → match x\n    Result.Ok(v) → v\n    Option.None → 0\n", DiagCode::MatchVariantMismatch},
    {"enum E\n  Bad\nfn f(x: Result<Int, E>) -> Int\n  otherwise → match x\n    Result.Ok(v) → v\n    Result.Err(e) → e\n", DiagCode::BranchTypeMismatch},
    {"fn f(x: Option<Int>) -> Int\n  otherwise → match x\n    Option.Some(v) → v\n", DiagCode::MatchNotExhaustive},
    {"fn f(x: Option<Int>) -> Int\n  otherwise → match x\n    Option.Some → 1\n    Option.None → 0\n", DiagCode::MatchBinderArity},
    {"fn f(x: Option<Int>) -> Int\n  otherwise → match x\n    Option.Some(v) → v\n    Option.None(v) → v\n", DiagCode::MatchBinderArity},
    {"fn f(x: Option<Int>) -> Int\n  otherwise → match x\n    Option.Some(v) → v\n    Option.Some(w) → w\n    Option.None → 0\n", DiagCode::MatchRepeatedVariant},
    {"fn f(x: Option<Int>) -> Int\n  otherwise → match x\n    Other.Some(v) → v\n    Option.None → 0\n", DiagCode::MatchVariantMismatch},
    // 错误类型必须是具名类型(LANGUAGE.md §1.4);成功那一支可以是任何类型。
    {"fn f() -> Result<List<Int>, Bool>\n  otherwise → Ok([1, 2])\n", DiagCode::ResultBranchMismatch},
    {"fn f() -> Result<Int, Int>\n  otherwise → Ok(1)\n", DiagCode::ResultBranchMismatch},
    {"fn f() -> Result<Text, Text>\n  otherwise → Ok(\"a\")\n", DiagCode::ResultBranchMismatch},
    // 只写了一支、上下文又没说另一支是什么:没有运行期表示,不能放过去。
    {"enum E\n  Bad\nfn f(n: Int) -> Int\n  let r = Ok(n)\n  otherwise → n\n", DiagCode::UnknownType},
    {"enum E\n  Bad\nfn f(n: Int) -> Result<Text, E>\n  otherwise → Ok(n)\n", DiagCode::ArgTypeMismatch},
    {"fn f(x: Option<Fn<Int> -> Int>) -> Bool\n  otherwise → x == x\n", DiagCode::BinaryNotApplicable}
  };
  for (const auto &test : cases) {
    Caught got = captureError([&] { auto prog = p(test.first); inferTypes(prog); });
    REQUIRE(got.threw);
    REQUIRE_EQ(got.code, test.second);
    if (got.code != test.second) report(__FILE__, __LINE__, test.first + got.message);
  }
}

void unsupported_option_output_has_a_diagnostic() {
  g_case = "emit: unsupported_option_output_has_a_diagnostic";
  for (const std::string &source : {
      "fn main(out: Console) -> Unit\n  intent \"unsupported closure output\"\n  otherwise → println(out, Some(|x: Int| → x))\n",
      "fn main(out: Console) -> Unit\n  intent \"unsupported nested output\"\n  otherwise → println(out, Some([|x: Int| → x]))\n",
      "const VALUES: Option<List<Int>> = Some([1, 2])\n"}) {
    Caught got = captureError([&] { auto c = compileFrontend(source, "unsupported.ths"); compileIR(c); });
    REQUIRE(got.threw);
    REQUIRE_EQ(got.code, DiagCode::ArgTypeMismatch);
    REQUIRE(got.message.find("后端 bug") == std::string::npos);
  }
}

void nested_result_match_keeps_cfg_valid() {
  g_case = "emit: nested_result_match_keeps_cfg_valid";
  // 两步都可能失败:第二步在第一步的成功支里拆开。没有 `?`,所以 IR 里
  // 只有 match 的分支块,没有从表达式中间返回的 `try.fail`。
  Compiled c = compileFrontend(R"(enum E
  Bad
fn f(x: Result<Int, E>, y: Result<Bool, E>) -> Result<Int, E>
  intent "nested control flow"
  otherwise → match x
    Result.Err(e) → Err(e)
    Result.Ok(a) → match y
      Result.Err(e2) → Err(e2)
      Result.Ok(b) → when b → Ok(a) otherwise → Ok(0)
)", "result.ths");
  const std::string ir = compileIR(c);
  REQUIRE(ir.find("match.arm") != std::string::npos);
  REQUIRE(ir.find("extractvalue { i8, i1,") != std::string::npos);
  checkBackend(c, {});
  // 两支各有自己带类型的位置:`Result<Bool, E>` 的成功值就是一个 i1,不再挤进 i64。
  REQUIRE(ir.find("{ i8, i1, { i64, { i64 } } }") != std::string::npos);
  REQUIRE(ir.find("try.fail") == std::string::npos);
}

void result_keeps_both_branches() {
  g_case = "types: result_keeps_both_branches";
  // v0.1 之前 resolve() 会把 Result<Int, E> 融化成「分支 A」,
  // 分支类型在检查层就丢了。现在它是独立类型,两支都还看得见。
  Program prog =
      p("enum D\n  Odd\n\nfn half(n: Int) -> Result<Int, D>\n  intent \"x\"\n"
        "  when n % 2 == 0 → Ok(n / 2)\n  otherwise → Err(D.Odd)\n");
  Typed typed = inferTypes(prog);
  const Ty &ret = typed.fnRet.at(1);  // decls[0] 是 enum,函数在 1
  REQUIRE_EQ(static_cast<int>(ret.kind), static_cast<int>(Ty::Result));
  REQUIRE(ret.ok != nullptr && ret.err != nullptr);
  REQUIRE_EQ(static_cast<int>(ret.ok->kind), static_cast<int>(Ty::Int));
  REQUIRE_EQ(static_cast<int>(ret.err->kind), static_cast<int>(Ty::Variant));
  REQUIRE(!ret.isPlaceholderResult());  // 两支不同 → 运行期需要一个 tag
}

void ok_and_err_reach_a_result_returning_signature() {
  g_case = "types: ok_and_err_reach_a_result_returning_signature";
  REQUIRE(!inferOf("enum D\n  Bad\n\nfn f(n: Int) -> Result<Int, D>\n  intent \"x\"\n"
                   "  when n > 0 → Ok(n)\n  otherwise → Err(D.Bad)\n")
               .threw);
}

void result_is_not_an_int() {
  g_case = "types: result_is_not_an_int";
  // Result 不再冒充 Int:把它当数字用要报错,而不是悄悄比较 tag 的位。
  const std::string src =
      "enum D\n  Bad\n\nfn f(n: Int) -> Result<Int, D>\n  intent \"x\"\n  otherwise → Ok(n)\n"
      "\nfn g(n: Int) -> Int\n  intent \"x\"\n  otherwise → n + f(n)\n";
  Caught c = inferOf(src);
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::BinaryNotApplicable);
  REQUIRE(c.message.find("Result<Int, D.>") != std::string::npos);
}

void missing_result_branch_is_only_checked_on_demand() {
  g_case = "types: missing_result_branch_is_only_checked_on_demand";
  const std::string src =
      "enum D\n  Bad\n\nfn f(n: Int) -> Result<Int, D>\n  intent \"x\"\n  otherwise → Ok(n)\n";
  // 默认(发射路径)放过:现有样例把 Result 当成一个整数在写,不能顺手判红。
  REQUIRE(!inferOf(src).threw);
  // check 路径上要求两支都有出路:以 otherwise 收尾是不报的(它就是兜底出口),
  // 没有 otherwise、又只写了 Ok 那一边,才证明「失败被忘掉了」。
  const std::string missing =
      "enum D\n  Bad\n\nfn f(n: Int) -> Result<Int, D>\n  intent \"x\"\n"
      "  when n > 0 → Ok(n)\n  when n < 0 → Ok(-n)\n  when n == 0 → Ok(0)\n";
  Caught c = captureError([&] {
    Program prog = parse(missing, "t.ths");
    inferTypes(prog, /*requireExhaustive=*/true);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::MissingResultBranch);

  // 两支都写了就不报。
  const std::string both =
      "enum D\n  Bad\n\nfn f(n: Int) -> Result<Int, D>\n  intent \"x\"\n"
      "  when n > 0 → Ok(n)\n  when n < 0 → Err(D.Bad)\n  when n == 0 → Ok(0)\n";
  REQUIRE(!captureError([&] {
             Program prog = parse(both, "t.ths");
             inferTypes(prog, /*requireExhaustive=*/true);
           }).threw);
}

/* ---------- 带字段的变体 ---------- */

void parses_and_types_a_variant_with_fields() {
  g_case = "types: parses_and_types_a_variant_with_fields";
  Program prog =
      p("enum R\n  Ok(code: Int)\n  Empty\n\nfn f() -> R\n  intent \"x\"\n  otherwise → R.Ok(0)\n");
  Typed typed = inferTypes(prog);
  REQUIRE_EQ(typed.variants.all().size(), size_t(2));
  REQUIRE(typed.variants.indexOf("R", "Ok").has_value());
  REQUIRE(typed.variants.indexOf("R", "Empty").has_value());
}

void a_fielded_variant_is_a_payload_type() {
  g_case = "types: a_fielded_variant_is_a_payload_type";
  // 这是语言里第一个需要内存布局的类型:编号 + 字段,不再是单个 i64。
  Program prog = p("enum R\n  Ok(code: Int)\n\nfn f() -> R\n  intent \"x\"\n  otherwise → R.Ok(0)\n");
  Typed typed = inferTypes(prog);
  const Ty &ret = typed.fnRet.at(1);  // decls[0] 是 enum,函数在 1
  REQUIRE_EQ(static_cast<int>(ret.kind), static_cast<int>(Ty::Variant));
  const Decl &d = prog.decls[0];
  REQUIRE_EQ(d.en.variants[0].params.size(), size_t(1));
  const Expr &body = prog.decls[1].fn.clauses[0].body;
  REQUIRE_EQ(static_cast<int>(body.ty.kind), static_cast<int>(Ty::Payload));
  REQUIRE_EQ(body.ty.fields.size(), size_t(1));
  REQUIRE_EQ(static_cast<int>(body.ty.fields[0].kind), static_cast<int>(Ty::Int));
}

void a_fielded_variant_must_be_called() {
  g_case = "types: a_fielded_variant_must_be_called";
  // `R.Ok` 是构造函数而不是值:当值用要说清楚,而不是发一个缺字段的聚合。
  Caught c = inferOf("enum R\n  Ok(code: Int)\n\nfn f(n: Int) -> R\n  intent \"x\"\n  otherwise → R.Ok\n");
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::VariantNeedsArgs);
}

/* ---------- let 与作用域 ---------- */

void parses_a_local_binding() {
  g_case = "let: parses_a_local_binding";
  // body 的顺序是语法:intent → example* → let* → clause+。
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  example f(3) => 6\n"
      "  let double = n * 2\n"
      "  otherwise → double\n");
  const FnDecl &f = prog.decls[0].fn;
  REQUIRE_EQ(f.prelude.size(), size_t(1));
  REQUIRE(f.prelude[0].kind == Stmt::Let);
  REQUIRE_EQ(f.prelude[0].name, std::string("double"));
  REQUIRE_EQ(f.clauses.size(), size_t(1));
}

void a_binding_is_visible_to_later_bindings_and_clauses() {
  g_case = "let: a_binding_is_visible_to_later_bindings_and_clauses";
  // 后一条 let 和每一条分支都看得见前面的名字。
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  let a = n + 1\n"
      "  let b = a * 2\n"
      "  when b > 10 → b\n"
      "  otherwise → a\n");
  REQUIRE(!captureError([&] { inferTypes(prog); }).threw);
}

void a_binding_carries_its_inferred_type() {
  g_case = "let: a_binding_carries_its_inferred_type";
  Program prog = p(
      "fn f(n: Int) -> Text\n"
      "  intent \"x\"\n"
      "  let s = \"hi\" + \"!\"\n"
      "  otherwise → s\n");
  REQUIRE(!captureError([&] { inferTypes(prog); }).threw);
  // 名字不是魔法:把 s 当 Int 用就应当报类型错,说明它真的拿到了 Text。
  Program bad = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  let s = \"hi\"\n"
      "  otherwise → s + 1\n");
  Caught c = captureError([&] { inferTypes(bad); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::BinaryNotApplicable);
}

void a_binding_cannot_reuse_a_live_name() {
  g_case = "let: a_binding_cannot_reuse_a_live_name";
  // 形参和上一条 let 都在同一个作用域里:重名会让「这个名字指什么」没有唯一答案。
  Caught c = captureError([&] {
    Program prog = p(
        "fn f(n: Int) -> Int\n"
        "  intent \"x\"\n"
        "  let n = 1\n"
        "  otherwise → n\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::DuplicateName);

  Caught c2 = captureError([&] {
    Program prog = p(
        "fn f() -> Int\n"
        "  intent \"x\"\n"
        "  let a = 1\n"
        "  let a = 2\n"
        "  otherwise → a\n");
    inferTypes(prog);
  });
  REQUIRE(c2.threw);
  REQUIRE_EQ(c2.code, DiagCode::DuplicateName);
}

void a_binding_cannot_hold_unit() {
  g_case = "let: a_binding_cannot_hold_unit";
  // 绑一个「没有值」的东西不会在后面自己冒出来,只会在用到时给一条看不懂的错。
  Caught c = captureError([&] {
    Program prog = p(
        "fn g(out: Console) -> Unit\n  intent \"x\"\n  otherwise → println(out, 1)\n\n"
        "fn f(out: Console) -> Int\n"
        "  intent \"x\"\n"
        "  let u = g(out)\n"
        "  otherwise → 1\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::LetValueIsUnit);
}

void a_binding_becomes_an_alloca_and_a_load() {
  g_case = "run: a_binding_becomes_an_alloca_and_a_load";
  // 这是 v0.1 里第一个需要栈上地址的构造:alloca 放在入口块,
  // 读名字走 load。`thesis emit` 看到的是优化之前的形状。
  Compiled c = compileFrontend(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  let double = n * 2\n"
      "  otherwise → double\n",
      "t.ths");
  std::string ir = compileIR(c);
  REQUIRE(ir.find("alloca i64") != std::string::npos);
  REQUIRE(ir.find("store i64") != std::string::npos);
  REQUIRE(ir.find("load i64") != std::string::npos);
  // 名字必须真的落进 IR 的符号里,否则调试的人没法把 IR 和源码对起来。
  REQUIRE(ir.find("%double") != std::string::npos);
}

/* ---------- 闭包 ---------- */

void a_closure_is_a_function_pointer_and_an_environment() {
  g_case = "run: a_closure_is_a_function_pointer_and_an_environment";
  // 闭包值就是两个机器字:`{ 函数指针, 环境指针 }`。
  // 钉住形状,是因为调用点的三条指令(`extractvalue` ×2 + `call`)全靠它。
  Compiled c = compileFrontend(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  let add = |a: Int| → a + n\n"
      "  otherwise → add(4)\n",
      "t.ths");
  std::string ir = compileIR(c);
  REQUIRE(ir.find("alloca { ptr, ptr }") != std::string::npos);
  // thunk 的签名必须带环境指针,而且是第一位。
  REQUIRE(ir.find("define internal i64 @__thesis_closure_0(ptr ") != std::string::npos);
  REQUIRE(ir.find("extractvalue { ptr, ptr }") != std::string::npos);
}

void a_closure_captures_by_value() {
  g_case = "run: a_closure_captures_by_value";
  // 捕获是**此刻**的值拷进环境结构体:环境里出现 `{ i64 }`(只有一个 n),
  // 而且 thunk 从环境里 load 它。
  // 环境在**堆**上:闭包是可以返回的值,放在造它的函数的栈上会在返回后悬垂
  // (ROADMAP.md §6)。1.4用统一thesis_alloc与只读heap类型表分配环境，不在栈上造环境。
  Compiled c = compileFrontend(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  let add = |a: Int| → a + n\n"
      "  otherwise → add(4)\n",
      "t.ths");
  std::string ir = compileIR(c);
  REQUIRE(ir.find("call ptr @thesis_alloc(") != std::string::npos);
  REQUIRE(ir.find("alloca { i64 }") == std::string::npos);
  REQUIRE(ir.find("getelementptr inbounds nuw { i64 }") != std::string::npos);
  REQUIRE(ir.find("%n = load i64") != std::string::npos);
  const Expr *capture = findClosure(c.program);
  REQUIRE(capture != nullptr);
  if (capture) REQUIRE_EQ(capture->captures, std::vector<std::string>{"n"});
  checkBackend(c, {});
}

void the_capture_list_is_sorted_and_excludes_parameters() {
  g_case = "types: the_capture_list_is_sorted_and_excludes_parameters";
  // 捕获清单是推断算出来的,发射器照着它建环境结构体。
  // 它必须是确定的(排序)并且不含自己的参数 —— 参数是调用时给的,不是捡来的。
  Program prog = p(
      "fn f(x: Int, y: Int) -> Int\n"
      "  intent \"x\"\n"
      "  let g = |a: Int| → a + y + x\n"
      "  otherwise → g(1)\n");
  inferTypes(prog);
  const Expr *closure = findClosure(prog);
  REQUIRE(closure != nullptr);
  // a 是参数,不进清单;x、y 是捡来的,按名字排序。
  REQUIRE_EQ(closure->captures.size(), 2u);
  REQUIRE_EQ(closure->captures[0], std::string("x"));
  REQUIRE_EQ(closure->captures[1], std::string("y"));

  Program unused = p("fn f(unused: Map<Text, Fn<Int> -> Int>) -> Fn<Int> -> Int\n"
                     "  intent \"Do not retain unused outer values.\"\n"
                     "  otherwise → |n: Int| → n + 3\n");
  inferTypes(unused);
  const Expr *none = findClosure(unused);
  REQUIRE(none != nullptr);
  if (none) REQUIRE(none->captures.empty());

  Program nested = p("fn f(x: Int, unused: Text) -> Fn<Int> -> Fn<Int> -> Int\n"
                     "  intent \"Nested closures propagate only true free variables.\"\n"
                     "  otherwise → |left: Int| → |right: Int| → x + left + right\n");
  inferTypes(nested);
  const Expr *outer = findClosure(nested);
  REQUIRE(outer != nullptr);
  if (outer) {
    REQUIRE_EQ(outer->captures, std::vector<std::string>{"x"});
    const Expr &inner = outer->childAt(0);
    REQUIRE_EQ(inner.kind, ExprKind::Closure);
    REQUIRE_EQ(inner.captures, (std::vector<std::string>{"left", "x"}));
  }

  Program callback = p("fn f(callback: Fn<Int> -> Int, unused: Text) -> Fn<Int> -> Int\n"
                       "  intent \"A called local function value is a free variable.\"\n"
                       "  otherwise → |n: Int| → callback(n)\n");
  inferTypes(callback);
  const Expr *called = findClosure(callback);
  REQUIRE(called != nullptr);
  if (called) REQUIRE_EQ(called->captures, std::vector<std::string>{"callback"});

  Program matched = p("enum Shape\n  Value(value: Int)\n"
                      "fn f(shape: Shape, unused: Text) -> Fn<Int> -> Int\n"
                      "  intent \"A returned closure captures its branch binder, not unrelated outer values.\"\n"
                      "  otherwise → match shape\n"
                      "    Shape.Value(value) → |n: Int| → value + n\n");
  inferTypes(matched);
  const Expr *pattern = findClosure(matched);
  REQUIRE(pattern != nullptr);
  if (pattern) REQUIRE_EQ(pattern->captures, std::vector<std::string>{"value"});
}

void a_closure_parameter_may_not_shadow_an_outer_name() {
  g_case = "types: a_closure_parameter_may_not_shadow_an_outer_name";
  // 遮蔽会让「这个 a 是哪个 a」变成要看嵌套深度才知道的事,和 let 不许重名同理。
  Caught c = captureError([&] {
    Program prog = p(
        "fn f(n: Int) -> Int\n"
        "  intent \"x\"\n"
        "  let g = |n: Int| → n\n"
        "  otherwise → g(1)\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::DuplicateName);
}

void a_closure_argument_must_match_its_type() {
  g_case = "types: a_closure_argument_must_match_its_type";
  Caught c = captureError([&] {
    Program prog = p(
        "fn f() -> Int\n"
        "  intent \"x\"\n"
        "  let g = |a: Int| → a\n"
        "  otherwise → g(\"hi\")\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::ArgTypeMismatch);
}

void a_closure_argument_count_is_checked() {
  g_case = "types: a_closure_argument_count_is_checked";
  Caught c = captureError([&] {
    Program prog = p(
        "fn f() -> Int\n"
        "  intent \"x\"\n"
        "  let g = |a: Int| → a\n"
        "  otherwise → g(1, 2)\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::WrongArgCount);
}

void a_closure_parameter_may_not_have_a_default() {
  g_case = "parse: a_closure_parameter_may_not_have_a_default";
  // 默认值属于签名,而匿名函数没有签名。
  Caught c = captureError([&] { Program prog = p(
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  let g = |a: Int = 1| → a\n"
      "  otherwise → g(1)\n"); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::ClosureParamDefault);
}

void a_closure_type_needs_parameters_and_a_return() {
  g_case = "types: a_closure_type_needs_parameters_and_a_return";
  // `Fn<>` 是「零个参数」还是「漏写」在语法上分不开,所以要求写全。
  Caught c = captureError([&] {
    Program prog = p(
        "fn f(g: Fn<> -> Int) -> Int\n"
        "  intent \"x\"\n"
        "  otherwise → 1\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::FnTypeArity);
}

/* ---------- 赋值 ---------- */

void assignment_reloads_the_slot_on_every_read() {
  g_case = "run: assignment_reloads_the_slot_on_every_read";
  // 可写名字的权威值只在栈槽里:声明处那条 store 之后,每读一次都要发一条
  // 新的 load。否则赋值改了栈槽,读到的还是旧值 —— 那是「能编但算错」,
  // 比编不过难查得多。
  Compiled c = compileFrontend(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  let x = 0\n"
      "  x = n\n"
      "  otherwise → x\n",
      "t.ths");
  std::string ir = compileIR(c);
  // 至少两条 load:一条给赋值右边的 n,一条给分支里的 x。
  REQUIRE(ir.find("load i64") != std::string::npos);
  // 赋值的 store 必须落在 x 的槽上。
  REQUIRE(ir.find("store i64") != std::string::npos);
}

void assignment_may_chain_on_the_same_name() {
  g_case = "types: assignment_may_chain_on_the_same_name";
  // `let x = 0` 之后的 `x = 1` 看得见 x,而 `x = 2` 也看得见前面的赋值 ——
  // prelude 是一条按书写顺序执行的行序列,不是「先所有 let 再所有赋值」。
  Program prog = p(
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  let x = 0\n"
      "  x = 1\n"
      "  x = 2\n"
      "  otherwise → x\n");
  inferTypes(prog);  // 不抛就说明三条都推过了
  REQUIRE_EQ(prog.decls[0].fn.prelude.size(), size_t(3));
  REQUIRE(prog.decls[0].fn.prelude[0].kind == Stmt::Let);
  REQUIRE(prog.decls[0].fn.prelude[1].kind == Stmt::Plain);
  REQUIRE(prog.decls[0].fn.prelude[2].kind == Stmt::Plain);
}

void assignment_to_an_unknown_name_is_rejected() {
  g_case = "types: assignment_to_an_unknown_name_is_rejected";
  Caught c = captureError([&] {
    Program prog = p(
        "fn f() -> Int\n"
        "  intent \"x\"\n"
        "  let x = 0\n"
        "  y = 1\n"
        "  otherwise → x\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::AssignToUndefined);
}

void assignment_must_match_the_binding_type() {
  g_case = "types: assignment_must_match_the_binding_type";
  Caught c = captureError([&] {
    Program prog = p(
        "fn f() -> Int\n"
        "  intent \"x\"\n"
        "  let x = 0\n"
        "  x = \"hi\"\n"
        "  otherwise → x\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::AssignTypeMismatch);
}

void a_parameter_is_not_assignable() {
  g_case = "types: a_parameter_is_not_assignable";
  Caught c = captureError([&] {
    Program prog = p(
        "fn f(n: Int) -> Int\n"
        "  intent \"x\"\n"
        "  n = 5\n"
        "  otherwise → n\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::AssignImmutable);
}

void a_bare_expression_line_is_rejected() {
  g_case = "types: a_bare_expression_line_is_rejected";
  // 单独写一个表达式什么都不会发生;允许它等于允许一堆看起来有副作用、
  // 实际上被静默丢掉的行。
  Caught c = captureError([&] {
    Program prog = p(
        "fn f() -> Int\n"
        "  intent \"x\"\n"
        "  let x = 0\n"
        "  x + 1\n"
        "  otherwise → x\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::ExprNotAStatement);
}

void a_closure_captures_the_value_after_assignment() {
  g_case = "types: a_closure_captures_the_value_after_assignment";
  // 捕获在**闭包被创建的那一刻**取值。`n = 5` 之后建的闭包,环境里是 5,
  // 不是声明处的 1。这条在发射层踩过一次:thunk 里读可写名字时,
  // 曾经发出指向**外层函数**栈槽的 load,verifyModule 直接拒了整份 IR。
  Compiled c = compileFrontend(
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  let n = 1\n"
      "  n = 5\n"
      "  let g = |a: Int| → a + n\n"
      "  otherwise → g(15)\n",
      "t.ths");
  // 能编过、且 IR 合法,本身就是「没有跨函数引用」的证明。
  REQUIRE(!compileIR(c).empty());
}

/* ---------- const ---------- */

void a_const_cannot_be_assigned() {
  g_case = "types: a_const_cannot_be_assigned";
  // `const` 和形参都不可赋值,但原因不同,所以报的码也不同 ——
  // 读者需要知道卡住自己的到底是「写了 const」还是「那是别人给的」。
  Caught c = captureError([&] {
    Program prog = p(
        "fn f() -> Int\n"
        "  intent \"x\"\n"
        "  const cap = 10\n"
        "  cap = 20\n"
        "  otherwise → cap\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::ConstAssigned);
}

void a_const_defined_at_top_level_is_visible_in_functions() {
  g_case = "types: a_const_defined_at_top_level_is_visible_in_functions";
  Program prog = p(
      "const MAX: Int = 10\n"
      "const DOUBLE = MAX * 2\n"
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  otherwise → n + DOUBLE\n");
  inferTypes(prog);
  REQUIRE_EQ(prog.decls.size(), size_t(3));
  REQUIRE(prog.decls[0].kind == Decl::Const);
  REQUIRE_EQ(prog.decls[0].co.name, std::string("MAX"));
}

void a_const_after_clauses_is_rejected() {
  g_case = "parse: a_const_after_clauses_is_rejected";
  // 写在分支后面等于「前面的分支看不见它」,那这张表就不是一张表了。
  Caught c = captureError([&] {
    Program prog = p(
        "fn f() -> Int\n"
        "  intent \"x\"\n"
        "  when true → 1\n"
        "  const late = 2\n"
        "  otherwise → 3\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::ConstMisplaced);
}

void a_const_annotation_must_agree_with_the_value() {
  g_case = "types: a_const_annotation_must_agree_with_the_value";
  // 注解是写给读者的,推断才是权威 —— 但两者打架必须报,不能挑一个信。
  Caught c = captureError([&] {
    Program prog = p(
        "const MAX: Bool = 10\n"
        "fn f() -> Int\n"
        "  intent \"x\"\n"
        "  otherwise → 1\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::AssignTypeMismatch);
}

void a_local_const_is_visible_to_later_bindings() {
  g_case = "types: a_local_const_is_visible_to_later_bindings";
  // `const` 和 `let` 走同一条 prelude 序列,所以后者看得见前者。
  Program prog = p(
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  const cap = 10\n"
      "  let used = cap * 2\n"
      "  otherwise → used\n");
  inferTypes(prog);
  const FnDecl &f = prog.decls[0].fn;
  REQUIRE_EQ(f.prelude.size(), size_t(2));
  REQUIRE(f.prelude[0].kind == Stmt::Const);
  REQUIRE(f.prelude[1].kind == Stmt::Let);
}

/* ---------- v0.4:match / when / 插值 / 列表 / 导入 ---------- */

void a_list_literal_takes_its_element_type_from_the_first_item() {
  g_case = "types: a_list_literal_takes_its_element_type_from_the_first_item";
  // 元素类型由第一个元素定下来,而不是靠上下文 —— 否则 `[1, "a"]`
  // 会变成「看谁先被用到」。这里第一个是 Int,所以整个是 List<Int>。
  //
  // 查的是**函数体里那个字面量节点**的类型,不是 `fnRet`:`fnRet` 记的是
  // 签名上写的返回类型,和体内推出来的是两件事。
  Program prog = p(
      "fn f() -> List<Int>\n"
      "  intent \"x\"\n"
      "  otherwise → [1, 2, 3]\n");
  inferTypes(prog);
  const Expr &body = prog.decls[0].fn.clauses[0].body;
  REQUIRE_EQ(body.kind, ExprKind::List);
  REQUIRE(body.hasTy);
  REQUIRE_EQ(body.ty.kind, Ty::List);
  REQUIRE(body.ty.element != nullptr);
  REQUIRE_EQ(body.ty.element->kind, Ty::Int);
}

void an_empty_list_stays_polymorphic() {
  g_case = "types: an_empty_list_stays_polymorphic";
  // `[]` 没有元素可看,所以推断阶段不能自己编一个元素类型出来。
  // 它在签名是 `List<Int>` 的返回位置上当然会被统一成 `List<Int>`——
  // 这条用例钉住的是「统一之前它是空的」,也就是 `elementUnknown` 这个标记
  // 确实存在:它让 `[]` 能同时站在 `List<Int>` 和 `List<Text>` 的位置上。
  Program prog = p(
      "fn f() -> List<Int>\n"
      "  intent \"x\"\n"
      "  otherwise → []\n");
  inferTypes(prog);
  const Expr &body = prog.decls[0].fn.clauses[0].body;
  REQUIRE_EQ(body.kind, ExprKind::List);
  REQUIRE(body.children.empty());
  REQUIRE_EQ(body.ty.kind, Ty::List);
}

void heterogeneous_list_is_rejected() {
  g_case = "types: heterogeneous_list_is_rejected";
  Program prog = p(
      "fn f() -> List<Int>\n"
      "  intent \"x\"\n"
      "  otherwise → [1, \"a\"]\n");
  Caught c = captureError([&] { inferTypes(prog); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::ListElementMismatch);
}

void collection_builtins_check_types_and_arity() {
  g_case = "types: collection_builtins_check_types_and_arity";
  Program valid = p("fn f(m: Map<Text, Int>) -> Int\n  intent \"x\"\n  otherwise → match map_get(m, \"key\")\n    Option.Some(value) → value\n    Option.None → 0\n");
  inferTypes(valid);
  REQUIRE_EQ(valid.decls[0].fn.clauses[0].body.ty.kind, Ty::Int);
  const std::vector<std::string> invalid = {
      "fn f() -> Unit\n  intent \"x\"\n  otherwise → map_put(map_new(1, 2), \"bad\", 3)\n",
      "fn f() -> Int\n  intent \"x\"\n  otherwise → map_get(map_new(1, 2), \"bad\")\n",
      "fn f() -> Int\n  intent \"x\"\n  otherwise → list_get([1], false)\n",
      "fn f(m: Map<Int>) -> Int\n  intent \"x\"\n  otherwise → 0\n",
      "fn f() -> Int\n  intent \"x\"\n  let s = set_new([|x: Int| → x])\n  otherwise → len(s)\n",
      "fn f(out: Console) -> List<Unit>\n  intent \"x\"\n  otherwise → list_append([], println(out))\n"
  };
  for (const auto &source : invalid) {
    Program bad = p(source);
    REQUIRE(captureError([&] { inferTypes(bad); }).threw);
  }
  for (const std::string &source : {
      "fn f() -> Set<List<Int>>\n  intent \"x\"\n  otherwise → set_new([1])\n",
      "fn f() -> Map<Text, List<Int>>\n  intent \"x\"\n  otherwise → map_new(\"k\", [1])\n"}) {
    Program aggregate = p(source);
    inferTypes(aggregate);
    REQUIRE_EQ(aggregate.decls[0].fn.clauses[0].body.ty.kind, Ty::Collection);
  }
  Program optionEquality = p("fn f(x: Option<Int>) -> Bool\n  otherwise → x == x\n");
  inferTypes(optionEquality);
  REQUIRE_EQ(optionEquality.decls[0].fn.clauses[0].body.ty.kind, Ty::Bool);
  REQUIRE(Ty::collection("Set", {Ty(Ty::Int)}) != Ty::collection("Set", {Ty(Ty::Text)}));
}

void interpolation_only_takes_text() {
  g_case = "types: interpolation_only_takes_text";
  // 不做隐式 toString:枚举该打名字还是打编号是一个语义选择,
  // 藏在拼接里等于替读者做了这个选择。
  Program prog = p(
      "fn f(n: Int) -> Text\n"
      "  intent \"x\"\n"
      "  otherwise → \"n = {n}\"\n");
  Caught c = captureError([&] { inferTypes(prog); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::InterpNotText);
}

void a_when_expression_is_a_value() {
  g_case = "types: a_when_expression_is_a_value";
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  otherwise → when n > 0 → 1 otherwise → 2\n");
  inferTypes(prog);
  const Expr &body = prog.decls[0].fn.clauses[0].body;
  REQUIRE_EQ(body.kind, ExprKind::When);
  REQUIRE(body.hasTy);
  REQUIRE_EQ(body.ty.kind, Ty::Int);
}

void match_binds_the_fields_of_a_payload_variant() {
  g_case = "types: match_binds_the_fields_of_a_payload_variant";
  // 带字段的变体只能造不能猜,所以 `w` 和 `h` 只可能在 match 的分支里出现。
  Program prog = p(
      "enum Shape\n"
      "  Circle(radius: Int)\n"
      "  Rect(w: Int, h: Int)\n"
      "fn area(s: Shape) -> Int\n"
      "  intent \"x\"\n"
      "  otherwise → match s\n"
      "    Shape.Circle(r) → r * r * 3\n"
      "    Shape.Rect(w, h) → w * h\n");
  inferTypes(prog);
  const Expr &body = prog.decls[1].fn.clauses[0].body;
  REQUIRE_EQ(body.kind, ExprKind::Match);
  REQUIRE(body.hasTy);
  REQUIRE_EQ(body.ty.kind, Ty::Int);
  // 两支都要有体,而且各推成一个 Int —— 字段绑定没接通的话,
  // `w * h` 会先报「没有定义的名字 w」。
  REQUIRE_EQ(body.children.size(), size_t(3));
  REQUIRE_EQ(body.matchArms.size(), size_t(2));
  REQUIRE(body.children[1].hasTy);
  REQUIRE_EQ(body.children[1].ty.kind, Ty::Int);
  REQUIRE(body.children[2].hasTy);
  REQUIRE_EQ(body.children[2].ty.kind, Ty::Int);
}

void match_must_cover_every_variant_or_end_with_otherwise() {
  g_case = "types: match_must_cover_every_variant_or_end_with_otherwise";
  Program prog = p(
      "enum Shape\n"
      "  Circle(radius: Int)\n"
      "  Rect(w: Int, h: Int)\n"
      "fn area(s: Shape) -> Int\n"
      "  intent \"x\"\n"
      "  otherwise → match s\n"
      "    Shape.Circle(r) → r * r * 3\n");
  Caught c = captureError([&] { inferTypes(prog, /*requireExhaustive=*/true); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::MatchNotExhaustive);
}

void a_variant_field_cannot_be_read_outside_match() {
  g_case = "types: a_variant_field_cannot_be_read_outside_match";
  // A multi-variant enum is not a record, including a named enum parameter.
  // Projection must diagnose the enum shape instead of treating s as a type name.
  Program prog = p(
      "enum Shape\n"
      "  Circle(radius: Int)\n"
      "  Rect(w: Int, h: Int)\n"
      "fn f(s: Shape) -> Int\n"
      "  intent \"x\"\n"
      "  otherwise → s.radius\n");
  Caught c = captureError([&] { inferTypes(prog); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::ProjNotStruct);
  REQUIRE(c.message.find("这个枚举有 2 个变体") != std::string::npos);
}

void record_fields_accept_named_parameters_and_payloads() {
  g_case = "types: record_fields_accept_named_parameters_and_payloads";
  Program prog = p(R"ths(enum User
  User(name: Text, age: Int)
fn label(u: User) -> Text
  intent "名字后面跟上年龄。"
  example label(User.User("alice", 30)) => "alice (30)"
  otherwise → "{u.name} ({text_from_int(u.age)})"
fn age(u: User) -> Int
  intent "Read a named record parameter."
  otherwise → u.age
fn direct() -> Int
  intent "Read a concrete record constructor."
  otherwise → User.User("bob", 12).age
)ths");
  const Typed typed = inferTypes(prog, true);
  const Expr &named = prog.decls[2].fn.clauses[0].body;
  REQUIRE_EQ(named.kind, ExprKind::Proj);
  REQUIRE_EQ(named.ty.kind, Ty::Int);
  REQUIRE_EQ(named.intValue, 1LL);
  REQUIRE_EQ(named.childAt(0).ty.kind, Ty::Variant);
  REQUIRE_EQ(named.childAt(0).ty.variantName, std::string("User"));
  REQUIRE(typed.fnParams.at(2)[0].variantName.empty());  // Signature is not narrowed or rewritten.
  const Expr &concrete = prog.decls[3].fn.clauses[0].body;
  REQUIRE_EQ(concrete.childAt(0).ty.kind, Ty::Payload);
  REQUIRE_EQ(concrete.intValue, 1LL);
  inferTypes(prog, true);  // Annotation remains valid on repeated inference.
}

void record_nested_and_container_fields_keep_context() {
  g_case = "types: record_nested_and_container_fields_keep_context";
  Program prog = p(R"ths(enum User
  User(name: Text)
enum Order
  Order(buyer: User)
enum LookupError
  Missing
fn nested(order: Order) -> Text
  intent "Read a nested record."
  otherwise → order.buyer.name
fn list_name(users: List<User>) -> Text
  intent "List reads preserve the named record type."
  let selected = match list_get(users, 0)
    Option.Some(value) → value
    Option.None → User.User("fallback")
  otherwise → selected.name
fn map_name(users: Map<Text, User>) -> Text
  intent "Map reads preserve the named record type."
  let selected = match map_get(users, "me")
    Option.Some(value) → value
    Option.None → User.User("fallback")
  otherwise → selected.name
fn result_name(value: Result<User, LookupError>) -> Text
  intent "Result success payloads preserve the named record type."
  otherwise → match value
    Result.Ok(user) → user.name
    Result.Err(_) → "missing"
)ths");
  inferTypes(prog, true);
  const Expr &nested = prog.decls[3].fn.clauses[0].body;
  REQUIRE_EQ(nested.kind, ExprKind::Proj);
  REQUIRE_EQ(nested.childAt(0).kind, ExprKind::Proj);
  REQUIRE_EQ(nested.childAt(0).ty.variantName, std::string("User"));
  REQUIRE_EQ(nested.childAt(0).childAt(0).ty.variantName, std::string("Order"));
  for (size_t i = 3; i < prog.decls.size(); ++i)
    REQUIRE_EQ(prog.decls[i].fn.clauses[0].body.ty.kind, Ty::Text);
}

void record_generic_fields_and_constant_expectations() {
  g_case = "types: record_generic_fields_and_constant_expectations";
  Program prog = p(R"ths(enum Box<T>
  Value(value: T)
enum Person
  Person(name: Text)
fn unwrap<T>(box: Box<T>) -> T
  intent "Each specialization resolves the sole variant's field type."
  example unwrap(Box::<Int>.Value(7)) => 7
  example unwrap(Box::<Text>.Value("kept")) => "kept"
  otherwise → box.value
fn nested(box: Box<Person>) -> Text
  intent "Read through a generic record into a nested record."
  otherwise → box.value.name
fn expected_name() -> Text
  intent "Constant expectation projection uses the typed field index."
  example expected_name() => Box::<Person>.Value(Person.Person("constant")).value.name
  otherwise → "constant"
)ths");
  inferTypes(prog, true);
  REQUIRE_EQ(prog.decls[3].fn.clauses[0].body.ty.kind, Ty::Text);
  const Expr &expected = prog.decls[4].fn.examples[0].expected;
  REQUIRE_EQ(expected.kind, ExprKind::Proj);
  REQUIRE_EQ(expected.ty.kind, Ty::Text);
  REQUIRE_EQ(expected.childAt(0).ty.variantName, std::string("Person"));
  size_t specialized = 0;
  for (const auto &decl : prog.decls) if (decl.kind == Decl::Fn && decl.fn.genericOrigin == "unwrap") {
    ++specialized;
    const Expr &body = decl.fn.clauses[0].body;
    REQUIRE_EQ(body.kind, ExprKind::Proj);
    REQUIRE_EQ(body.childAt(0).ty.variantName, std::string("Value"));
    REQUIRE(body.ty.kind == Ty::Int || body.ty.kind == Ty::Text);
  }
  REQUIRE_EQ(specialized, size_t(2));
  inferTypes(prog, true);
}

void record_projection_rejects_multiple_variants_and_missing_fields() {
  g_case = "types: record_projection_rejects_multiple_variants_and_missing_fields";
  const std::string shape = "enum Shape\n  Circle(radius: Int)\n  Rect(width: Int)\n";
  for (const auto &source : {
      shape + "fn bad(s: Shape) -> Int\n  intent \"Named multi-variant value.\"\n  otherwise → s.radius\n",
      shape + "fn bad() -> Int\n  intent \"Known constructor is still not a record.\"\n  otherwise → Shape.Circle(1).radius\n",
      shape + "fn bad() -> Int\n  intent \"An expectation obeys the same projection rule.\"\n  example bad() => Shape.Circle(1).radius\n  otherwise → 1\n",
      std::string("enum Box<T>\n  Value(value: T)\n  Empty\nfn bad<T>(box: Box<T>) -> T\n  intent \"Even an uninstantiated generic knows its enum shape.\"\n  otherwise → box.value\n")}) {
    Caught error = captureError([&] { auto prog = p(source); inferTypes(prog); });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::ProjNotStruct);
    REQUIRE(error.message.find("这个枚举有 2 个变体") != std::string::npos);
  }
  for (const auto &source : {
      "enum User\n  User(name: Text)\nfn bad(u: User) -> Int\n  intent \"Missing named field.\"\n  otherwise → u.age\n",
      "enum User\n  User(name: Text)\nfn bad() -> Int\n  intent \"Missing concrete field.\"\n  otherwise → User.User(\"x\").age\n",
      "enum Box<T>\n  Value(value: T)\nfn bad<T>(box: Box<T>) -> T\n  intent \"A missing field is known before specialization.\"\n  otherwise → box.absent\n",
      "fn bad(value: Int) -> Int\n  intent \"Scalars are not records.\"\n  otherwise → value.field\n",
      "fn bad<T>(value: Int) -> Int\n  intent \"A known scalar stays invalid in an unused generic.\"\n  otherwise → value.field\n"}) {
    Caught error = captureError([&] { auto prog = p(source); inferTypes(prog); });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::ProjNotStruct);
  }
  Caught assignment = captureError([&] {
    auto prog = p("enum User\n  User(age: Int)\nfn bad() -> Int\n  intent \"Record fields cannot be assigned.\"\n  let u = User.User(1)\n  u.age = 2\n  otherwise → 0\n");
    inferTypes(prog);
  });
  REQUIRE(assignment.threw);
  REQUIRE_EQ(assignment.code, DiagCode::AssignToUndefined);
  REQUIRE_EQ(std::string(codeId(DiagCode::ProjNotStruct)), std::string("T0438"));
  REQUIRE(std::string(codeExplain(DiagCode::ProjNotStruct)).find("恰好一个变体") != std::string::npos);
}

std::set<size_t> boxedFieldIndices(const Typed &typed, const std::string &name,
                                   const std::string &variant) {
  const auto found = typed.boxedFields.find({name, variant});
  return found == typed.boxedFields.end() ? std::set<size_t>{} : found->second;
}

void recursive_enums_box_only_cyclic_inline_fields() {
  g_case = "types: recursive_enums_box_only_cyclic_inline_fields";
  Program prog = p(R"ths(enum Expr
  Num(value: Int)
  Add(left: Expr, right: Expr)
  Neg(inner: Expr)
fn eval(e: Expr) -> Int
  intent "Evaluate a finite recursive expression."
  example eval(Expr.Add(Expr.Num(1), Expr.Neg(Expr.Num(2)))) => -1
  otherwise → match e
    Expr.Num(value) → value
    Expr.Add(left, right) → eval(left) + eval(right)
    Expr.Neg(inner) → 0 - eval(inner)
fn same(a: Expr, b: Expr) -> Bool
  intent "Recursion alone does not prevent structural equality."
  otherwise → a == b
)ths");
  const Typed first = inferTypes(prog, true);
  REQUIRE_EQ(first.recursiveEnums, (std::set<std::string>{"Expr"}));
  REQUIRE_EQ(boxedFieldIndices(first, "Expr", "Add"), (std::set<size_t>{0, 1}));
  REQUIRE_EQ(boxedFieldIndices(first, "Expr", "Neg"), (std::set<size_t>{0}));
  REQUIRE(boxedFieldIndices(first, "Expr", "Num").empty());
  const Typed second = inferTypes(prog, true);
  REQUIRE_EQ(first.recursiveEnums, second.recursiveEnums);
  REQUIRE_EQ(first.boxedFields, second.boxedFields);
}

void mutual_recursion_shares_a_finite_constructor_base() {
  g_case = "types: mutual_recursion_shares_a_finite_constructor_base";
  Program prog = p(R"ths(enum A
  End(value: Int)
  Forward(value: B)
enum B
  Back(value: A)
)ths");
  const Typed typed = inferTypes(prog);
  REQUIRE_EQ(typed.recursiveEnums, (std::set<std::string>{"A", "B"}));
  REQUIRE_EQ(boxedFieldIndices(typed, "A", "Forward"), (std::set<size_t>{0}));
  REQUIRE_EQ(boxedFieldIndices(typed, "B", "Back"), (std::set<size_t>{0}));
  REQUIRE(boxedFieldIndices(typed, "A", "End").empty());
  // Declaration order must not confuse an acyclic forward dependency with recursion.
  Program forward = p("enum First\n  Value(value: Last)\nenum Last\n  End\n");
  const auto plain = inferTypes(forward);
  REQUIRE(plain.recursiveEnums.empty());
  REQUIRE(plain.boxedFields.empty());
}

void recursive_container_bases_and_function_signatures() {
  g_case = "types: recursive_container_bases_and_function_signatures";
  Program prog = p(R"ths(enum Stop
  End
enum Optional
  Link(next: Option<Optional>)
enum ResultNode
  Wrap(next: Result<ResultNode, Stop>)
enum Listed
  Node(children: List<Listed>)
enum Mapped
  Node(children: Map<Text, Mapped>)
enum Selected
  Node(children: Set<Selected>)
enum Function
  Value(callback: Fn<Int> -> Function)
)ths");
  const auto typed = inferTypes(prog);
  REQUIRE_EQ(typed.recursiveEnums,
      (std::set<std::string>{"Optional", "ResultNode", "Listed", "Mapped", "Selected"}));
  REQUIRE_EQ(boxedFieldIndices(typed, "Optional", "Link"), (std::set<size_t>{0}));
  REQUIRE_EQ(boxedFieldIndices(typed, "ResultNode", "Wrap"), (std::set<size_t>{0}));
  for (const auto &name : {"Listed", "Mapped", "Selected"})
    REQUIRE(boxedFieldIndices(typed, name, "Node").empty());
  REQUIRE(!typed.recursiveEnums.count("Function"));
  REQUIRE(boxedFieldIndices(typed, "Function", "Value").empty());
}

void recursive_generic_instances_complete_the_final_metadata() {
  g_case = "types: recursive_generic_instances_complete_the_final_metadata";
  Program prog = p(R"ths(enum GenericLink<T>
  Empty
  Item(value: T, next: GenericLink<T>)
fn late_instance() -> Bool
  intent "Instantiate Int only while checking the function body."
  let item = GenericLink::<Int>.Item(7, GenericLink::<Int>.Empty)
  otherwise → item == GenericLink::<Int>.Item(7, GenericLink::<Int>.Empty)
fn text_instance(value: GenericLink<Text>) -> GenericLink<Text>
  intent "Instantiate Text in the signature and contextualize a finite expected constructor."
  example text_instance(GenericLink::<Text>.Item("x", GenericLink::<Text>.Empty)) => GenericLink::<Text>.Item("x", GenericLink::<Text>.Empty)
  otherwise → value
)ths");
  const auto first = inferTypes(prog, true);
  size_t concrete = 0;
  for (const auto &decl : prog.decls) if (decl.kind == Decl::Enum && decl.en.genericOrigin == "GenericLink") {
    ++concrete;
    REQUIRE(first.recursiveEnums.count(decl.en.name));
    REQUIRE_EQ(boxedFieldIndices(first, decl.en.name, "Item"), (std::set<size_t>{1}));
    REQUIRE(boxedFieldIndices(first, decl.en.name, "Empty").empty());
  }
  REQUIRE_EQ(concrete, size_t(2));
  REQUIRE_EQ(first.recursiveEnums.size(), size_t(2));
  const auto second = inferTypes(prog, true);
  REQUIRE_EQ(first.recursiveEnums, second.recursiveEnums);
  REQUIRE_EQ(first.boxedFields, second.boxedFields);
}

void recursive_generic_wrappers_register_all_forward_shapes() {
  g_case = "types: recursive_generic_wrappers_register_all_forward_shapes";
  Program prog = p(R"ths(enum Wrapper<T>
  Value(item: T)
enum Node
  End
  Wrapped(value: Wrapper<Node>)
)ths");
  const auto typed = inferTypes(prog);
  REQUIRE(typed.recursiveEnums.count("Node"));
  REQUIRE_EQ(typed.recursiveEnums.size(), size_t(2));
  REQUIRE_EQ(boxedFieldIndices(typed, "Node", "Wrapped"), (std::set<size_t>{0}));
  size_t concrete = 0;
  for (const auto &decl : prog.decls) if (decl.kind == Decl::Enum && decl.en.genericOrigin == "Wrapper") {
    ++concrete;
    REQUIRE(typed.recursiveEnums.count(decl.en.name));
    REQUIRE_EQ(boxedFieldIndices(typed, decl.en.name, "Value"), (std::set<size_t>{0}));
  }
  REQUIRE_EQ(concrete, size_t(1));
}

void recursive_types_without_finite_bases_have_a_specific_diagnostic() {
  g_case = "types: recursive_types_without_finite_bases_have_a_specific_diagnostic";
  for (const auto &source : {
      "enum Never\n  Again(next: Never)\n",
      "enum Left\n  Again(next: Right)\nenum Right\n  Again(next: Left)\n",
      "enum First\n  Pair(finite: Last, infinite: First)\nenum Last\n  End\n",
      "enum Either\n  Wrap(next: Result<Either, Either>)\n",
      "enum Wrapper<T>\n  Value(item: T)\nenum Never\n  Wrap(value: Wrapper<Never>)\n",
      "enum Loop<T>\n  Again(next: Loop<T>)\nfn use(value: Loop<Int>) -> Int\n  intent \"Reject a concrete uninhabited specialization.\"\n  otherwise → 0\n"}) {
    const auto error = captureError([&] { auto prog = p(source); inferTypes(prog); });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::TypeHasNoBase);
    REQUIRE(error.message.find("没有有限构造基底") != std::string::npos);
  }
  REQUIRE_EQ(std::string(codeId(DiagCode::TypeHasNoBase)), std::string("T0457"));
  REQUIRE_EQ(codeFromId("T0457"), DiagCode::TypeHasNoBase);
  REQUIRE(std::string(codeExplain(DiagCode::TypeHasNoBase)).find("None") != std::string::npos);
}

void recursive_type_support_keeps_comparability_and_resource_guards() {
  g_case = "types: recursive_type_support_keeps_comparability_and_resource_guards";
  const auto hidden = captureError([&] {
    auto prog = p("enum Callback\n  End\n  Next(next: Callback)\n  Hidden(callback: Fn<Int> -> Int)\nfn same() -> Bool\n  intent \"All variants must remain comparable.\"\n  otherwise → Callback.End == Callback.End\n");
    inferTypes(prog);
  });
  REQUIRE(hidden.threw);
  REQUIRE_EQ(hidden.code, DiagCode::BinaryNotApplicable);
  REQUIRE(hidden.message.find("Fn") != std::string::npos);
  const auto growing = captureError([&] {
    auto prog = p("enum Growing<T>\n  End\n  Next(next: Growing<List<T>>)\nfn use(value: Growing<Int>) -> Int\n  intent \"Infinitely changing specializations remain bounded.\"\n  otherwise → 0\n");
    inferTypes(prog);
  });
  REQUIRE(growing.threw);
  REQUIRE_EQ(growing.code, DiagCode::ResourceLimit);
}

void float_tokens_ast_and_formatting_keep_numeric_identity() {
  g_case = "float: tokens_ast_and_formatting_keep_numeric_identity";
  const auto tokens = lex("1.5 1.0e3 0..n\n");
  REQUIRE_EQ(tokens[0].kind, TokenKind::Float);
  REQUIRE_EQ(tokens[0].vk, ValueKind::Text);
  REQUIRE_EQ(tokens[0].text(), std::string("1.5"));
  REQUIRE_EQ(tokens[1].text(), std::string("1.0e3"));
  REQUIRE_EQ(tokens[2].kind, TokenKind::Number);
  REQUIRE(tokens[3].isOp(".."));
  const std::string source = "fn value() -> Float\n  intent \"A decimal literal remains Float after formatting.\"\n  otherwise → 1.5e2\n";
  auto program = p(source);
  const Expr &body = program.decls[0].fn.clauses[0].body;
  REQUIRE_EQ(body.kind, ExprKind::Float);
  REQUIRE_EQ(body.floatValue, 150.0);
  REQUIRE_EQ(std::string(exprKindName(body.kind)), std::string("float"));
  REQUIRE_EQ(formatExpr(mkFloat(1.0, 1)), std::string("1.0"));
  REQUIRE_EQ(formatExpr(mkFloat(-0.0, 1)), std::string("-0.0"));
  REQUIRE(programToJson(program).find("\"kind\": \"float\"") != std::string::npos);
  REQUIRE(programToJson(program).find("\"value\": 150.0") != std::string::npos);
  REQUIRE_EQ(formatSource(source, "float.ths"), source);
  inferTypes(program);
  REQUIRE_EQ(program.decls[0].fn.clauses[0].body.ty.kind, Ty::Float);
  REQUIRE_EQ(std::string(Ty(Ty::Float).llvmName()), std::string("double"));
}

void float_literal_ranges_and_text_parsing_are_explicit() {
  g_case = "float: literal_ranges_and_text_parsing_are_explicit";
  for (const auto &literal : {"1.0e309", "1.0e-324"}) {
    const auto error = captureError([&] {
      auto program = p("fn value() -> Float\n  intent \"Reject out-of-range literals.\"\n  otherwise → " + std::string(literal) + "\n");
      inferTypes(program);
    });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::FloatOutOfRange);
  }
  for (const auto &literal : {"1.", ".5", "1.0e", "1.0e+"}) {
    const auto error = captureError([&] {
      p("fn value() -> Float\n  intent \"Reject incomplete decimals.\"\n  otherwise → " + std::string(literal) + "\n");
    });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::TokenExpected);
  }
  auto subnormal = p("fn value() -> Float\n  intent \"The smallest rounded subnormal is representable.\"\n  otherwise → 5.0e-324\n");
  inferTypes(subnormal);
  REQUIRE(subnormal.decls[0].fn.clauses[0].body.floatValue > 0.0);
  double number = 7.0;
  REQUIRE(parseFloatText("+1.5", number) && number == 1.5);
  REQUIRE(!parseFloatText("1,5", number) && number == 1.5);
  REQUIRE(!parseFloatText("1.0e999", number) && number == 1.5);
  REQUIRE(!parseFloatText(std::string("1.5\0tail", 8), number));
  REQUIRE_EQ(std::string(codeId(DiagCode::FloatOutOfRange)), std::string("T0458"));
}

void float_arithmetic_never_promotes_int_or_accepts_remainder() {
  g_case = "float: arithmetic_never_promotes_int_or_accepts_remainder";
  auto valid = p("fn value(x: Float) -> Float\n  intent \"Same-type arithmetic.\"\n  otherwise → -x + 2.0 * 3.0 / 4.0 - 0.5\n");
  inferTypes(valid);
  REQUIRE_EQ(valid.decls[0].fn.clauses[0].body.ty.kind, Ty::Float);
  for (const auto &expression : {"1 + 1.5", "1.5 * 1", "1.0 % 2.0", "1.0 < 1", "1.0 == 1"}) {
    const auto error = captureError([&] {
      auto program = p("fn value() -> Bool\n  intent \"Mixed numerics are not implicit conversions.\"\n  otherwise → " + std::string(expression) + "\n");
      inferTypes(program);
    });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::BinaryNotApplicable);
  }
  for (const auto &body : {"integer(1.0)", "float_from_int(1.0)", "int_from_float(1)",
       "text_from_float(1)", "text_to_float(1.0)"}) {
    const auto error = captureError([&] {
      auto program = p("fn integer(n: Int) -> Int\n  intent \"Strict Int input.\"\n  otherwise → n\nfn bad() -> Unit\n  intent \"Conversions are explicit and typed.\"\n  otherwise → " + std::string(body) + "\n");
      inferTypes(program);
    });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::ArgTypeMismatch);
  }
}

void float_constant_evaluation_uses_ieee_and_checked_conversions() {
  g_case = "float: constant_evaluation_uses_ieee_and_checked_conversions";
  // The unselected Int divide-by-zero is an evaluation oracle: any incorrect
  // Float comparison/conversion chooses it and must produce a frontend error.
  auto program = p(R"ths(fn constant_checks() -> Int
  intent "Constant IEEE values and conversion boundaries agree with runtime semantics."
  example constant_checks() => when (0.1 + 0.2 != 0.3 and 0.0 / 0.0 != 0.0 / 0.0
    and not (0.0 / 0.0 >= 1.0) and 1.0 / 0.0 > 1.0 and -1.0 / -0.0 > 1.0
    and 0.0 == -0.0 and float_from_int(3) == 3.0
    and int_from_float(3.9) == Some(3) and int_from_float(-3.9) == Some(-3)
    and int_from_float(9223372036854775808.0) == None
    and int_from_float(-9223372036854775808.0) == Some(-9223372036854775807 - 1)
    and int_from_float(0.0 / 0.0) == None
    and text_to_float("+1.5") == Some(1.5) and text_to_float(" 1.5") == None
    and text_to_float("1e999") == None and text_to_float("nan") != text_to_float("nan")
    and text_from_float(-0.0) == "-0" and text_from_float(1.0 / 0.0) == "inf"
    and text_from_float(0.0 / 0.0) == "nan") → 1 otherwise → 1 / 0
  otherwise → 1
)ths");
  inferTypes(program, true);
  inferTypes(program, true);
}

void float_collection_keys_reject_hidden_recursive_components() {
  g_case = "float: collection_keys_reject_hidden_recursive_components";
  for (const auto &source : {
      "fn bad() -> Int\n  intent \"Float cannot key a Map.\"\n  let m = map_new(1.0, 1)\n  otherwise → len(m)\n",
      "fn bad() -> Int\n  intent \"Float cannot inhabit a Set.\"\n  let s = set_new(1.0)\n  otherwise → len(s)\n",
      "fn bad() -> Int\n  intent \"Nested Float is still an invalid key.\"\n  let m = map_new([Some(1.0)], 1)\n  otherwise → len(m)\n",
      "fn bad() -> Int\n  intent \"A Map with Float values cannot itself become a key.\"\n  let m = map_new(map_new(\"v\", 1.0), 1)\n  otherwise → len(m)\n",
      "enum Hidden\n  End\n  Next(value: Hidden)\n  FloatValue(number: Float)\nfn bad() -> Int\n  intent \"Every recursive enum variant participates in key validity.\"\n  let m = map_new(Hidden.End, 1)\n  otherwise → len(m)\n",
      "enum Box<T>\n  Value(item: T)\nfn bad(value: Map<Box<Float>, Int>) -> Int\n  intent \"Generic record keys cannot hide Float.\"\n  otherwise → len(value)\n"}) {
    const auto error = captureError([&] { auto program = p(source); inferTypes(program); });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::ArgTypeMismatch);
    REQUIRE(error.message.find("Float") != std::string::npos);
  }
}

void float_generics_loops_and_recursive_fields_keep_their_types() {
  g_case = "float: generics_loops_and_recursive_fields_keep_their_types";
  auto program = p(R"ths(enum Tree
  Number(value: Float)
  Pair(left: Tree, right: Tree)
enum Failure
  Missing
fn identity<T>(value: T) -> T
  intent "Float has an independent generic specialization."
  example identity(1.5) => 1.5
  otherwise → value
fn values() -> Result<List<Option<Float>>, Failure>
  intent "Result and list payloads preserve Float context."
  example values() => Ok([Some(1.5), None])
  otherwise → Ok([Some(identity(1.5)), None])
fn mapping(m: Map<Text, Float>) -> Float
  intent "Map values permit Float."
  otherwise → match map_get(m, "v")
    Option.Some(value) → value
    Option.None → 0.0
fn sum() -> Float
  intent "Loop accumulators permit scalar Float."
  example sum() => 3.0
  let acc = 0.0
  for item in [1.0, 2.0]
    acc = acc + item
  otherwise → acc
)ths");
  const auto typed = inferTypes(program, true);
  REQUIRE(typed.recursiveEnums.count("Tree"));
  REQUIRE_EQ(boxedFieldIndices(typed, "Tree", "Pair"), (std::set<size_t>{0, 1}));
  REQUIRE(boxedFieldIndices(typed, "Tree", "Number").empty());
  bool specialization = false;
  for (const auto &declaration : program.decls)
    if (declaration.kind == Decl::Fn && declaration.fn.genericOrigin == "identity") {
      specialization = true;
      REQUIRE_EQ(declaration.fn.clauses[0].body.ty.kind, Ty::Float);
    }
  REQUIRE(specialization);
  const auto second = inferTypes(program, true);
  REQUIRE_EQ(typed.boxedFields, second.boxedFields);
}

void collection_empty_constructors_resolve_explicit_and_update_contexts() {
  g_case = "collections: empty_constructors_resolve_explicit_and_update_contexts";
  auto program = p(R"ths(fn value() -> Int
  intent "No-argument constructors use annotations or a pure update's arguments."
  let explicit_map: Map<Text, Int> = map_new()
  let explicit_set: Set<Int> = set_new()
  let explicit_list: List<Int> = []
  let inferred = map_put(map_new(), "k", 1)
  let selected = set_add(set_new(), 2)
  explicit_map = map_put(explicit_map, "k", 1)
  explicit_set = set_add(explicit_set, 2)
  explicit_list = list_append(explicit_list, 3)
  explicit_list = list_set(explicit_list, 0, 4)
  const without = map_remove(explicit_map, "k")
  otherwise → len(inferred) + len(selected) + len(without)
)ths");
  inferTypes(program, true);
  for (const auto &statement : program.decls[0].fn.prelude)
    if (statement.isBinding() && statement.expr.ty.kind == Ty::Collection) {
      REQUIRE(!statement.expr.ty.pendingArgs);
      REQUIRE(!statement.expr.ty.fields.empty());
    }
  const Ty pending = Ty::collection("Map", {});
  REQUIRE(pending.pendingArgs);
  Ty copied = pending;
  REQUIRE(copied.pendingArgs);
  Ty moved = std::move(copied);
  REQUIRE(moved.pendingArgs);
  inferTypes(program, true);
}

void collection_contexts_merge_branches_nested_literals_and_misses() {
  g_case = "collections: contexts_merge_branches_nested_literals_and_misses";
  auto program = p(R"ths(fn value(flag: Bool) -> Int
  intent "Empty Map/Set arguments merge before concrete type checking."
  let mapping = when flag → map_remove(map_new(), "k") otherwise → map_new("v", 1)
  let nested = [map_new(), map_new("v", 1)]
  let selected = match map_get(map_new("v", 1), "missing")
    Option.Some(value) → value
    Option.None → 7
  let present = set_has(set_new(), 2)
  otherwise → len(mapping) + len(nested) + selected
fn equality() -> Bool
  intent "The other comparison operand supplies the empty collection's type."
  otherwise → map_new() == map_new("x", 1) and set_new() == set_new(1)
)ths");
  inferTypes(program, true);
  const auto &statements = program.decls[0].fn.prelude;
  REQUIRE_EQ(statements[0].expr.ty.fields.size(), size_t(2));
  REQUIRE(!statements[0].expr.ty.pendingArgs);
  REQUIRE(!statements[1].expr.ty.element->pendingArgs);
  REQUIRE_EQ(statements[2].expr.ty.kind, Ty::Int);
  REQUIRE_EQ(statements[3].expr.ty.kind, Ty::Bool);
  inferTypes(program, true);
}

void collection_for_binders_are_typed_captured_and_scoped() {
  g_case = "collections: for_binders_are_typed_captured_and_scoped";
  auto program = p(R"ths(fn callbacks(out: Console) -> List<Fn<Int> -> Int>
  intent "Both Map binders can be captured independently by this iteration's closure."
  let mapping = map_new(1, 2)
  let result: List<Fn<Int> -> Int> = []
  for key, value in mapping
    let callback = |argument: Int| → key + value + argument
    result = list_append(result, callback)
    mapping = map_put(mapping, key, value + 1)
  for _, _ in mapping
    println(out, "visited")
  otherwise → result
)ths");
  inferTypes(program, true);
  const auto &loop = program.decls[0].fn.prelude[2].expr;
  REQUIRE_EQ(loop.text, std::string("key"));
  REQUIRE_EQ(loop.forValueName, std::string("value"));
  const auto &closure = loop.loopBody().children[0].childAt(0);
  REQUIRE_EQ(closure.captures, (std::vector<std::string>{"key", "value"}));
  REQUIRE_EQ(closure.captureTypes[0].kind, Ty::Int);
  REQUIRE_EQ(closure.captureTypes[1].kind, Ty::Int);
  REQUIRE(formatExpr(loop).find("for key, value in mapping") == 0);
  REQUIRE(programToJson(program).find("\"valueName\": \"value\"") != std::string::npos);
  const auto escaped = captureError([&] {
    auto bad = p("fn value(out: Console) -> Int\n  intent \"Loop binders end with their body.\"\n  let m = map_new(1, 2)\n  for k, v in m\n    println(out, k)\n  otherwise → v\n");
    inferTypes(bad);
  });
  REQUIRE(escaped.threw);
  REQUIRE_EQ(escaped.code, DiagCode::UnknownName);
}

void collection_generics_infer_empty_arguments_and_mutable_loop_locals() {
  g_case = "collections: generics_infer_empty_arguments_and_mutable_loop_locals";
  auto program = p(R"ths(fn added<T>(m: Map<Text, T>, value: T) -> Map<Text, T>
  intent "A later generic argument determines the empty Map value type."
  otherwise → map_put(m, "k", value)
fn count<T>(m: Map<Text, T>) -> Int
  intent "A known local accumulator remains assignable during template checking."
  let total = 0
  for key, value in m
    total = total + 1
  otherwise → total
fn value() -> Int
  intent "Instantiate both generic Map operations with Int."
  let m = added(map_new(), 3)
  otherwise → count(m)
)ths");
  inferTypes(program, true);
  REQUIRE_EQ(program.decls[2].fn.prelude[0].expr.ty.fields[1].kind, Ty::Int);
  inferTypes(program, true);
}

void collection_updates_are_restricted_to_value_roots() {
  g_case = "collections: updates_are_restricted_to_value_roots";
  for (const auto &body : {
      "map_put(m, \"b\", 2)\n  otherwise → 0",
      "when map_put(m, \"b\", 2) == m → 1\n  otherwise → 0",
      "let size = len(map_remove(m, \"a\"))\n  otherwise → size",
      "let size = len(list_append([1], 2))\n  otherwise → size",
      "when (when true → map_remove(m, \"a\") otherwise → m) == m → 1\n  otherwise → 0"}) {
    const auto error = captureError([&] {
      auto program = p("fn value() -> Int\n  intent \"Reject hidden and discarded updates.\"\n  let m = map_new(\"a\", 1)\n  " + std::string(body) + "\n");
      inferTypes(program);
    });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::CollectionUpdatePosition);
  }
  auto allowed = p("fn value(flag: Bool) -> Map<Text, Int>\n  intent \"Selected branches are legal value roots.\"\n  let m = map_new(\"a\", 1)\n  otherwise → when flag → map_put(m, \"b\", 2) otherwise → map_remove(m, \"a\")\n");
  inferTypes(allowed);
  REQUIRE_EQ(std::string(codeId(DiagCode::CollectionUpdatePosition)), std::string("T0459"));
}

void collection_unknown_arguments_and_deleted_builtins_fail_explicitly() {
  g_case = "collections: unknown_arguments_and_deleted_builtins_fail_explicitly";
  for (const auto &initializer : {"map_new()", "set_new()", "[]", "map_remove(map_new(), \"k\")"}) {
    const auto error = captureError([&] {
      auto program = p("fn value() -> Int\n  intent \"Do not silently invent empty collection types.\"\n  let value = " + std::string(initializer) + "\n  otherwise → len(value)\n");
      inferTypes(program);
    });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::UnknownType);
  }
  auto comparison = captureError([&] {
    auto program = p("fn value() -> Bool\n  intent \"Both empty operands still need a type.\"\n  otherwise → map_new() == map_new()\n");
    inferTypes(program);
  });
  REQUIRE(comparison.threw);
  REQUIRE_EQ(comparison.code, DiagCode::UnknownType);
  for (const auto &type : {"Stack", "Queue", "Deque", "LinkedList", "Tree", "Graph", "Iterator"}) {
    REQUIRE(!Ty::isCollectionName(type));
    const auto error = captureError([&] {
      auto program = p("fn value(x: " + std::string(type) + "<Int>) -> Int\n  intent \"Only the remaining collection types are standard.\"\n  otherwise → 0\n");
      inferTypes(program);
    });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::UnknownType);
  }
  for (const auto &name : {"stack_new", "queue_new", "deque_new", "linked_list_new", "tree_new", "graph_new",
                           "iter", "next", "map", "filter", "fold", "collect"}) {
    const auto error = captureError([&] {
      auto program = p("fn value() -> Int\n  intent \"Removed standard constructors have no compatibility implementation.\"\n  otherwise → " + std::string(name) + "(1)\n");
      inferTypes(program);
    });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, DiagCode::UnknownFunction);
  }
}

void collection_closure_values_and_borrowed_assignability_remain_distinct() {
  g_case = "collections: closure_values_and_borrowed_assignability_remain_distinct";
  auto program = p(R"ths(fn value() -> Int
  intent "Map values may be closures and a closure can compute a new captured Map value."
  let mapping = map_new("f", |argument: Int| → argument)
  mapping = map_put(mapping, "f", |argument: Int| → argument + 1)
  let callback = match map_get(mapping, "f")
    Option.Some(value) → value
    Option.None → |argument: Int| → argument
  otherwise → callback(2)
fn captured() -> Map<Text, Int>
  intent "Captures retain their semantic snapshot while pure updates compute new values."
  let mapping = map_new("a", 1)
  let updated = |value: Int| → map_put(mapping, "a", value)
  otherwise → updated(2)
)ths");
  inferTypes(program, true);
  REQUIRE_EQ(program.decls[0].fn.prelude[0].expr.ty.fields[1].kind, Ty::Closure);
  REQUIRE_EQ(program.decls[1].fn.prelude[1].expr.captures, (std::vector<std::string>{"mapping"}));
  for (const auto &test : std::vector<std::pair<std::string, DiagCode>>{
      {"fn bad() -> Int\n  intent \"Const is not an assignable slot.\"\n  const m = map_new(\"k\", 1)\n  m = map_put(m, \"k\", 2)\n  otherwise → 0\n", DiagCode::ConstAssigned},
      {"fn bad(m: Map<Text, Int>) -> Int\n  intent \"A parameter is borrowed.\"\n  m = map_put(m, \"k\", 2)\n  otherwise → 0\n", DiagCode::AssignImmutable}}) {
    const auto error = captureError([&] { auto value = p(test.first); inferTypes(value); });
    REQUIRE(error.threw);
    REQUIRE_EQ(error.code, test.second);
  }
}

/* ---------- v0.6:while / for / break / continue ---------- */

void a_loop_is_a_statement_not_a_value() {
  g_case = "parse: a_loop_is_a_statement_not_a_value";
  // 循环放在 `let` 右边就得当场拒绝:它不产生值,`let x = while …` 里的 `x`
  // 会是 Unit,与其让类型层在后面报一个含糊的错,不如在语法层说清「这是语句」。
  Caught c = captureError([&] {
    Program prog = p(
        "fn f(n: Int) -> Int\n"
        "  intent \"x\"\n"
        "  let x = while n > 0\n"
        "    n = n - 1\n"
        "  otherwise → x\n");
    (void)prog;
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::StatementNotValue);
}

void a_while_body_is_a_block_child() {
  g_case = "parse: a_while_body_is_a_block_child";
  // 体的形状是固定的:`children[0]` 是条件,最后一个子节点是 Block。
  // 发射层靠这个下标找体(`loopBodyIndex`),所以这里把布局钉住。
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  while n > 0\n"
      "    n = n - 1\n"
      "  otherwise → n\n");
  const Expr &loop = prog.decls[0].fn.prelude[0].expr;
  REQUIRE_EQ(loop.kind, ExprKind::While);
  REQUIRE_EQ(loop.children.size(), size_t(2));
  REQUIRE_EQ(loop.loopBody().kind, ExprKind::Block);
  REQUIRE_EQ(loop.loopBody().children.size(), size_t(1));
}

void a_for_carries_name_bounds_and_body() {
  g_case = "parse: a_for_carries_name_bounds_and_body";
  // `for i in 0..n`:名字在 `text`,起点终点是前两个子节点,体是最后一个。
  // 起点含、终点不含(`<`),这条语义在发射层,但形状必须先对。
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  for i in 0..n\n"
      "    n = n + i\n"
      "  otherwise → n\n");
  const Expr &loop = prog.decls[0].fn.prelude[0].expr;
  REQUIRE_EQ(loop.kind, ExprKind::For);
  REQUIRE_EQ(loop.text, std::string("i"));
  REQUIRE_EQ(loop.children.size(), size_t(3));
  REQUIRE_EQ(loop.childAt(0).kind, ExprKind::Int);
  REQUIRE_EQ(loop.loopBody().kind, ExprKind::Block);
}

void a_loop_condition_must_be_bool() {
  g_case = "types: a_loop_condition_must_be_bool";
  // 数字不做真值:`while n` 在 C 里是「非零就是真」,在这门语言里读不出来,
  // 所以这是一个要报的类型错,而不是一条静默的转换。
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  while n\n"
      "    n = n - 1\n"
      "  otherwise → n\n");
  Caught c = captureError([&] { inferTypes(prog); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::LoopCondNotBool);
}

void a_for_range_must_be_int() {
  g_case = "types: a_for_range_must_be_int";
  Program prog = p(
      "fn f(s: Text) -> Int\n"
      "  intent \"x\"\n"
      "  for i in s..3\n"
      "    s = s\n"
      "  otherwise → 0\n");
  Caught c = captureError([&] { inferTypes(prog); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::LoopRangeNotInt);
}

void break_outside_a_loop_is_rejected() {
  g_case = "types: break_outside_a_loop_is_rejected";
  // `break` / `continue` 是语法合法的词,只有位置不对才报 —— 所以判据是
  // 「在不在循环里」,而不是「这个词能不能出现在这里」。
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  break\n"
      "  otherwise → n\n");
  Caught c = captureError([&] { inferTypes(prog); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::BreakOutsideLoop);
}

void a_loop_body_has_its_own_scope() {
  g_case = "types: a_loop_body_has_its_own_scope";
  // 体里的 `let` 只活那一轮。出了循环再读它应当是「没有定义的名字」,
  // 而不是悄悄读到上一轮的值 —— 后者会让循环的结果依赖退出时机。
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  let total = 0\n"
      "  for i in 0..n\n"
      "    let inner = 1\n"
      "    total = total + inner\n"
      "  otherwise → total + inner\n");
  Caught c = captureError([&] { inferTypes(prog); });
  REQUIRE(c.threw);
  // 读一个没定义的名字报的是「读不到」,不是「不能赋值」。
  REQUIRE_EQ(c.code, DiagCode::UnknownName);
}

void a_loop_variable_cannot_be_assigned() {
  g_case = "types: a_loop_variable_cannot_be_assigned";
  // 循环变量是这一轮的编号:改它不会让循环多走一轮,只会让体里的下标
  // 和实际位置对不上。报的是「不可赋值」,提示指向 `let j = i`。
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  for i in 0..n\n"
      "    i = 5\n"
      "  otherwise → 0\n");
  Caught c = captureError([&] { inferTypes(prog); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::AssignImmutable);
}

void import_parses_path_names_and_alias() {
  g_case = "parse: import_parses_path_names_and_alias";
  Program prog = p(
      "import lib/math (half, SCALE) as m\n"
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  otherwise → 1\n");
  REQUIRE_EQ(prog.decls.size(), size_t(2));
  REQUIRE(prog.decls[0].kind == Decl::Import);
  REQUIRE_EQ(prog.decls[0].im.path, std::string("lib/math"));
  REQUIRE_EQ(prog.decls[0].im.names.size(), size_t(2));
  REQUIRE_EQ(prog.decls[0].im.names[0], std::string("half"));
  REQUIRE_EQ(prog.decls[0].im.alias, std::string("m"));
}

void a_bare_import_has_no_names_and_no_alias() {
  g_case = "parse: a_bare_import_has_no_names_and_no_alias";
  // 空 `names` 表示「全部导入」——这一点是语义,和「点了零个名字」要分开。
  Program prog = p(
      "import math\n"
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  otherwise → 1\n");
  REQUIRE_EQ(prog.decls[0].im.path, std::string("math"));
  REQUIRE(prog.decls[0].im.names.empty());
  REQUIRE(prog.decls[0].im.alias.empty());
}

/* ---------- run ---------- */

void compiles_a_tiny_program_to_ir() {
  g_case = "run: compiles_a_tiny_program_to_ir";
  Compiled c = compileFrontend("fn main(out: Console) -> Unit\n  intent \"打印。\"\n  otherwise → println(out, \"ok\")\n",
                               "t.ths");
  std::string ir = compileIR(c);
  // 入口是 `i32 @main(i32 argc, ptr argv)`（ROADMAP 2.2）。形参名是
  // `emitCFunctions` 自己 `setName` 的，所以这里可以钉全名。
  REQUIRE(ir.find("define i32 @main(i32 %argc, ptr %argv)") != std::string::npos);
  REQUIRE(ir.find("define internal void @thesis_main") != std::string::npos);
}

void division_and_remainder_emit_defined_runtime_guards() {
  g_case = "run: division_and_remainder_emit_defined_runtime_guards";
  for (const char *op : {"/", "%"}) {
    Compiled c = compileFrontend(std::string("fn divide(a: Int, b: Int) -> Int\n") +
                                     "  intent \"Divide.\"\n  otherwise → a " + op + " b\n",
                                 "division.ths");
    const std::string ir = compileIR(c);
    REQUIRE(ir.find("call void @thesis_trap") != std::string::npos);
    REQUIRE(ir.find("@llvm.trap") == std::string::npos);
    REQUIRE(ir.find("div.safe") != std::string::npos);
    REQUIRE(ir.find("div.overflow") != std::string::npos);
    REQUIRE(ir.find(op[0] == '/' ? "sdiv i64" : "srem i64") != std::string::npos);
  }
}

void repeated_frontend_builds_are_byte_stable() {
  g_case = "run: repeated_frontend_builds_are_byte_stable";
  const std::string source = "fn stable(n: Int) -> Int\n"
                            "  intent \"stable\"\n"
                            "  otherwise → n + 1\n";
  Compiled first = compileFrontend(source, "stable.ths");
  Compiled second = compileFrontend(source, "stable.ths");
  REQUIRE_EQ(programToJson(first.program), programToJson(second.program));
  REQUIRE_EQ(compileIR(first), compileIR(second));

  Caught firstError = captureError([] {
    compileFrontend("fn broken() -> Int\n  otherwise → 1\n", "broken.ths");
  });
  Caught secondError = captureError([] {
    compileFrontend("fn broken() -> Int\n  otherwise → 1\n", "broken.ths");
  });
  REQUIRE(firstError.threw);
  REQUIRE_EQ(firstError.message, secondError.message);
  REQUIRE_EQ(firstError.line, secondError.line);
  REQUIRE_EQ(firstError.code, secondError.code);
}

void reports_the_first_compile_error() {
  g_case = "run: reports_the_first_compile_error";
  Caught c = captureError([] { compileFrontend("fn f() -> Int\n  otherwise → 1\n", "t.ths"); });
  REQUIRE(c.threw);
  REQUIRE(c.message.find("没有 intent") != std::string::npos);
}

/* ---------- 诊断码 ---------- */

/// 码表是这个语言对外的契约:形状、唯一性、以及「拿着 id 能查回同一个码」。
/// JSON 诊断里只有 id,所以反查这条路必须永远成立。
void code_table_is_a_contract() {
  g_case = "codes: code_table_is_a_contract";
  const size_t n = diagCodeCount();
  REQUIRE(n > 0);
  for (size_t i = 0; i < n; ++i) {
    const DiagCode code = diagCodeAt(i);
    const std::string id = codeId(code);
    // T + 两位阶段号 + 两位序号,一共 5 个字符。
    REQUIRE_EQ(id.size(), size_t(5));
    if (id.size() == 5) {
      REQUIRE(id[0] == 'T');
      for (size_t k = 1; k < 5; ++k) REQUIRE(id[k] >= '0' && id[k] <= '9');
    }
    REQUIRE(codeTitle(code) != nullptr);
    REQUIRE(codeExplain(code) != nullptr);
    if (codeTitle(code) != nullptr) REQUIRE(*codeTitle(code) != '\0');
    if (codeExplain(code) != nullptr) REQUIRE(*codeExplain(code) != '\0');
    REQUIRE(codeFromId(id) == code);

    for (size_t j = 0; j < i; ++j) REQUIRE(id != std::string(codeId(diagCodeAt(j))));
  }
  // 后端 bug 和环境错误没有码:那不是一个可以「去看说明」的语言规则。
  REQUIRE(codeId(DiagCode::None) == nullptr);
}

/// 一个具体的 id 钉在这里:码一旦改了编号,快照之外的这条也会响,
/// 而「ID 不能变」正是这张表唯一不能违背的东西。
void the_first_code_keeps_its_id() {
  g_case = "codes: the_first_code_keeps_its_id";
  REQUIRE_EQ(std::string(codeId(DiagCode::TabIndent)), std::string("T0101"));
  REQUIRE_EQ(codeFromId("T0307"), DiagCode::ExampleArity);
}

/* ---------- intent 进诊断 ---------- */

/// 码表开关是白名单,不是黑名单:新加的码默认**不**引用 intent。
/// 这条测的是「谁能引用」本身 —— 它应该短,每条都能说清为什么。
void only_named_codes_quote_intent() {
  g_case = "intent: only named codes quote intent";
  REQUIRE(codeQuotesIntent(DiagCode::MatchNotExhaustive));
  REQUIRE(codeQuotesIntent(DiagCode::IntentContradiction));
  // 一条典型的不该引用的:问题在代码,不在规格。
  REQUIRE(!codeQuotesIntent(DiagCode::ArgTypeMismatch));
  REQUIRE(!codeQuotesIntent(DiagCode::MissingIntent));
  // 后端/环境错误没有码,自然也不引用。
  REQUIRE(!codeQuotesIntent(DiagCode::None));
}

/// 渲染层:挂了 intent 的码才渲染那一段,而且位置在 hint 之前、脱字符之后。
void intent_section_renders_between_source_and_hint() {
  g_case = "intent: section renders between source and hint";
  ThesisError err("match 漏了 Shape.Rect");
  err.withCode(DiagCode::MatchNotExhaustive)
      .withFile("fixtures/x.ths")
      .at(9, 1)
      .withSourceLine("  otherwise \u2192 match s")
      .withIntent("\"Shape.Rect 也要覆盖。\"", 3)
      .withIntentSourceLine("  intent \"Shape.Rect 也要覆盖。\"")
      .withHint("补上缺的变体");
  const std::string text = err.format();
  REQUIRE(text.find("intent: \"Shape.Rect 也要覆盖。\"") != std::string::npos);
  REQUIRE(text.find("hint: 补上缺的变体") != std::string::npos);
  // 顺序:源码行 -> intent -> hint。顺序变了快照就得重刷,所以它是一条契约。
  REQUIRE(text.find("intent:") < text.find("hint:"));
  // 源码行按 2 空格缩进渲染,插入符再对齐到那个 `intent` 关键字上。
  // 指关键字而不是指字符串:三引号跨行时关键字和文字不在同一行。
  REQUIRE(text.find("\n    intent \"Shape.Rect 也要覆盖。\"\n") != std::string::npos);
  REQUIRE(text.find("\n    ^\n") != std::string::npos);
}

/// 挂了 intent 但这条码不在白名单里:一个字都不渲染。
/// 这条是「拿得到就渲染」那个本能做法没有胜出的全部理由。
void codes_off_the_list_stay_silent_about_intent() {
  g_case = "intent: codes off the list stay silent";
  ThesisError err("默认参数类型不相容");
  err.withCode(DiagCode::ArgTypeMismatch)
      .withFile("fixtures/x.ths")
      .at(4, 3)
      .withIntent("\"不该出现。\"", 3)
      .withIntentSourceLine("  intent \"不该出现。\"");
  REQUIRE(err.format().find("intent") == std::string::npos);
  REQUIRE(err.formatJson().find("\"intent\":null") != std::string::npos);
}

/// JSON 里 intent 是独立字段:工具不该从 rendered 里截字符串。
void json_exposes_intent_as_its_own_field() {
  g_case = "intent: json field";
  ThesisError err("match 漏了 Shape.Rect");
  err.withCode(DiagCode::MatchNotExhaustive).withFile("a.ths").at(9, 1).withIntent("\"x\"", 3);
  REQUIRE(err.formatJson().find("\"intent\":\"\\\"x\\\"\"") != std::string::npos);
  REQUIRE(err.formatJson().find("\"intent_line\":3") != std::string::npos);
}

/// 1.11：intent 点了 Shape.Rect、match 用 otherwise 接住 -> 只提示，不拒编（ROADMAP §6）。
void intent_contradiction_is_only_a_warning() {
  g_case = "intent: contradiction is only a warning";
  const std::string program =
      "enum Shape\n"
      "  Circle(radius: Int)\n"
      "  Rect(w: Int, h: Int)\n"
      "\n"
      "fn area(s: Shape) -> Int\n"
      "  intent \"Shape.Circle 和 Shape.Rect 都要算。\"\n"
      "  example area(Shape.Circle(2)) => 12\n"
      "  otherwise \u2192 match s\n"
      "    Shape.Circle(r) \u2192 r * r * 3\n"
      "    otherwise \u2192 0\n";
  Program prog = parse(program, "t.ths");
  Typed typed;
  Caught c = captureError([&] { typed = inferTypes(prog, /*requireExhaustive=*/true); });
  REQUIRE(!c.threw);
  REQUIRE_EQ(typed.warnings.size(), size_t(1));
  REQUIRE_EQ(typed.warnings[0].code, DiagCode::IntentContradiction);
  REQUIRE(typed.warnings[0].message.find("Shape.Rect") != std::string::npos);
}

/// 反方向:intent 没点名的分支漏了,那是普通 T0431,不该变成「违背意图」。
/// 这条防的是误报 —— 而误报会让整条特性不敢用。
void unmentioned_variants_are_not_intent_contradictions() {
  g_case = "intent: unmentioned variants are plain exhaustiveness";
  const std::string program =
      "enum Shape\n"
      "  Circle(radius: Int)\n"
      "  Rect(w: Int, h: Int)\n"
      "\n"
      "fn area(s: Shape) -> Int\n"
      "  intent \"圆的按半径平方算。\"\n"
      "  example area(Shape.Circle(2)) => 12\n"
      "  otherwise \u2192 match s\n"
      "    Shape.Circle(r) \u2192 r * r * 3\n";
  Caught c = captureError([&] {
    Program prog = parse(program, "t.ths");
    inferTypes(prog, /*requireExhaustive=*/true);
  });
  REQUIRE(c.threw);
  REQUIRE(c.code == DiagCode::MatchNotExhaustive);
}

/// 没有 intent 时不该崩,也不该误报:那是 T0302 的活,不是 T0450 的。
void missing_intent_does_not_produce_intent_contradiction() {
  g_case = "intent: missing intent stays T0302";
  const std::string program =
      "enum Shape\n"
      "  Circle(radius: Int)\n"
      "  Rect(w: Int, h: Int)\n"
      "\n"
      "fn area(s: Shape) -> Int\n"
      "  example area(Shape.Circle(2)) => 12\n"
      "  otherwise \u2192 match s\n"
      "    Shape.Circle(r) \u2192 r * r * 3\n";
  const Source src = srcFor(program, "t.ths");
  Caught c = captureError([&] {
    Program prog = parse(program, "t.ths");
    check(prog, src);
  });
  REQUIRE(c.threw);
  REQUIRE(c.code == DiagCode::MissingIntent);
}

void diagnostic_paths_use_snapshot_separators() {
  ThesisError err("bad path");
  err.withFile("fixtures\\err-tab-indent.ths").at(4, 1);
  REQUIRE_EQ(err.format(), std::string("fixtures/err-tab-indent.ths:4:1: bad path"));
  REQUIRE_EQ(err.formatShort(), std::string("fixtures/err-tab-indent.ths:4:1: error: bad path"));
  REQUIRE(err.formatJson().find("\"file\":\"fixtures/err-tab-indent.ths\"") != std::string::npos);
  REQUIRE(err.formatJson().find("\"rendered\":\"fixtures/err-tab-indent.ths:4:1: bad path\"") !=
          std::string::npos);
}

/// 码只出现在机器读的两种渲染里。人读的那一份一个字节都不能变——
/// 14 条快照能一直当护栏,靠的就是这一点。
void code_does_not_touch_the_human_rendering() {
  g_case = "codes: code_does_not_touch_the_human_rendering";
  ThesisError plain("不能用制表符缩进");
  plain.withFile("a.ths").at(4, 1).withHint("把 tab 换成两个空格");
  ThesisError coded = plain;
  coded.withCode(DiagCode::TabIndent);

  REQUIRE_EQ(coded.format(), plain.format());
  REQUIRE_EQ(coded.formatShort(), std::string("a.ths:4:1: error[T0101]: 不能用制表符缩进"));
  REQUIRE_EQ(plain.formatShort(), std::string("a.ths:4:1: error: 不能用制表符缩进"));
  REQUIRE(coded.formatJson().find("\"code\":\"T0101\"") != std::string::npos);
  REQUIRE(plain.formatJson().find("\"code\":null") != std::string::npos);
  // rendered 就是 format():工具看到的和人在终端看到的必须一字不差。
  // 这里的文本没有引号和反斜杠,所以逐字符只需处理换行。
  std::string flat;
  for (char ch : coded.format()) flat += (ch == '\n') ? std::string("\\n") : std::string(1, ch);
  REQUIRE(coded.formatJson().find("\"rendered\":\"" + flat + "\"") != std::string::npos);
}

/// 码不是表里的装饰:四个阶段各抽一条,确认抛出时真的带上了。
void each_stage_carries_its_code() {
  g_case = "codes: each_stage_carries_its_code";

  Caught lexErr = captureError([] { lex("fn f()\n\tsomething\n"); });
  REQUIRE(lexErr.threw);
  REQUIRE_EQ(lexErr.code, DiagCode::TabIndent);

  // 语法阶段只断言「这是 01xx 或 02xx」:没关上的括号是**词法层**发现的
  // (延续规则要把后面的行都吞进来,只有到了文件末尾才知道没关上),
  // 而语法层自己的错是 02xx。钉住具体那一条等于在猜两层之间的分工。
  Caught parseErr = captureError([] { parse("fn f(\n", "t.ths"); });
  REQUIRE(parseErr.threw);
  REQUIRE(parseErr.code != DiagCode::None);
  if (parseErr.code != DiagCode::None) {
    const std::string parseId = codeId(parseErr.code);
    REQUIRE(parseId.compare(0, 3, std::string("T02")) == 0 ||
            parseId.compare(0, 3, std::string("T01")) == 0);
  }

  Caught ruleErr = checkOf("fn f() -> Int\n  otherwise → 1\n");
  REQUIRE(ruleErr.threw);
  REQUIRE_EQ(ruleErr.code, DiagCode::MissingIntent);

  Caught typeErr = inferOf("fn f(n: Int) -> Int\n  intent \"x\"\n  otherwise → n + m\n");
  REQUIRE(typeErr.threw);
  REQUIRE_EQ(typeErr.code, DiagCode::UnknownName);
}

void negative_int_literals_render_canonically() {
  g_case = "format: negative_int_literals_render_canonically";
  // 期望值必须渲染成运行期打印的形状。`-1` 和 `0 - 1` 都该是 "-1"，
  // 否则 example 永远不等 —— 而这在文字上看起来像求值错误。
  //
  // 用真实的解析路径取节点：从函数的 example 右边拿，而不是另造一个入口。
  const auto expectedOf = [](const char *exprSrc) -> std::string {
    Program prog = p(std::string("fn f() -> Int\n  intent \"x\"\n  example f() => ") + exprSrc +
                     "\n  otherwise → 0\n");
    Variants none;
    for (const Decl &d : prog.decls)
      if (d.kind == Decl::Fn && !d.fn.examples.empty())
        return describeExpr(d.fn.examples.front().expected, none);
    return "<no example>";
  };
  REQUIRE_EQ(expectedOf("-1"), std::string("-1"));
  REQUIRE_EQ(expectedOf("0 - 1"), std::string("-1"));
  REQUIRE_EQ(expectedOf("2 * 3 - 7"), std::string("-1"));
  REQUIRE_EQ(expectedOf("7"), std::string("7"));
  // 含变量的表达式不能折叠：它不是常量。
  Program withVar = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  example f(n) => n - 1\n"
      "  otherwise → 0\n");
  Variants none;
  for (const Decl &d : withVar.decls)
    if (d.kind == Decl::Fn && !d.fn.examples.empty()) {
      const std::string rendered = describeExpr(d.fn.examples.front().expected, none);
      if (rendered == "-1")
        report(__FILE__, __LINE__, "含变量的表达式不应当被折叠成常量");
    }
}

/* ---------- 6.4 派生 ---------- */

void derive_clauses_become_eq_and_show() {
  g_case = "types: derive_clauses_become_eq_and_show";
  Program prog = p("enum Point derive Eq, Show\n  Make(x: Int, y: Int)\n");
  REQUIRE_EQ(prog.decls.size(), size_t(1));
  const EnumDecl &en = prog.decls.front().en;
  REQUIRE_EQ(en.derives.size(), size_t(2));
  REQUIRE_EQ(en.derives.at(0).name, std::string("Eq"));
  REQUIRE_EQ(en.derives.at(1).name, std::string("Show"));

  // 检查层把 derive 变成编译器提供的 trait 声明与 impl，方法标成 derived。
  inferTypes(prog);
  bool sawEqTrait = false, sawShowTrait = false;
  bool sawEqImpl = false, sawShowImpl = false;
  for (const Decl &d : prog.decls) {
    if (d.kind == Decl::Trait && d.tr.name == "Eq") sawEqTrait = true;
    if (d.kind == Decl::Trait && d.tr.name == "Show") sawShowTrait = true;
    if (d.kind != Decl::Implementation) continue;
    for (const FnDecl &method : d.implementation.methods) {
      if (method.derived == DerivedKind::Eq) sawEqImpl = true;
      if (method.derived == DerivedKind::Show) sawShowImpl = true;
    }
  }
  REQUIRE(sawEqTrait);
  REQUIRE(sawShowTrait);
  REQUIRE(sawEqImpl);
  REQUIRE(sawShowImpl);
}

void derive_json_clauses_generate_trait_and_impl() {
  g_case = "types: derive_json_clauses_generate_trait_and_impl";
  Program prog = p("enum Point derive Json\n  Make(x: Int, y: Int)\n");
  inferTypes(prog);
  bool sawJsonTrait = false, sawJsonImpl = false;
  for (const Decl &d : prog.decls) {
    if (d.kind == Decl::Trait && d.tr.name == "Json") sawJsonTrait = true;
    if (d.kind != Decl::Implementation) continue;
    for (const FnDecl &method : d.implementation.methods)
      if (method.derived == DerivedKind::Json) sawJsonImpl = true;
  }
  REQUIRE(sawJsonTrait);
  REQUIRE(sawJsonImpl);
}

void derive_rejections_use_one_diagnostic() {
  g_case = "types: derive_rejections_use_one_diagnostic";
  const struct {
    const char *src;
    const char *why;
  } cases[] = {
      {"enum Box derive Json\n  Value(xs: FloatArray)\n", "Json 字段不可编码"},
      {"enum Box derive Eq\n  Value(xs: FloatArray)\n", "字段不可比较"},
      {"enum Box derive Eq, Eq\n  Value(v: Int)\n", "重复"},
      {"enum Box derive Ord\n  Value(v: Int)\n", "不认识的名字"},
      {"enum Box<T> derive Eq\n  Value(v: T)\n", "泛型枚举"},
      {"enum Box\n  derive Eq\n  Value(v: Int)\n", "写在块里"},
  };
  for (const auto &test : cases) {
    Caught caught = captureError([&] {
      Program prog = p(test.src);
      inferTypes(prog);
    });
    REQUIRE(caught.threw);
    REQUIRE_EQ(caught.code, DiagCode::DeriveUnsupported);
    if (caught.code != DiagCode::DeriveUnsupported)
      report(__FILE__, __LINE__, std::string(test.why) + ": " + caught.message);
  }
}

void derived_show_reuses_the_example_renderer() {
  g_case = "emit: derived_show_reuses_the_example_renderer";
  Compiled c = compileFrontend(
      "enum Point derive Eq, Show\n  Make(x: Int, y: Int)\n", "derive.ths");
  const std::string ir = compileIR(c);
  // Show 收进 Text 用的是 example 报告那个 sink，而不是另写一套渲染。
  REQUIRE(ir.find("thesis_format_sink_new") != std::string::npos);
  REQUIRE(ir.find("thesis_format_sink_finish") != std::string::npos);
  REQUIRE(ir.find("__thesis_equal_") != std::string::npos);
}

/* ---------- 清单 ---------- */

struct Case {
  const char *name;
  void (*fn)();
};

void text_builtins_check_argument_count() {
  g_case = "types: text_builtins_check_argument_count";
  // 形状先钉死：参数个数错了就报 WrongArgCount，而不是在发射阶段才炸。
  struct Case { const char *body; };
  const struct { const char *src; DiagCode code; } cases[] = {
      {"  otherwise → text_len()\n", DiagCode::WrongArgCount},
      {"  otherwise → text_len(\"a\", \"b\")\n", DiagCode::WrongArgCount},
      {"  otherwise → text_slice(\"a\", 0)\n", DiagCode::WrongArgCount},
      {"  otherwise → text_from_int()\n", DiagCode::WrongArgCount},
      {"  otherwise → text_to_int(\"1\", 0)\n", DiagCode::WrongArgCount},
  };
  for (const auto &c : cases) {
    Caught caught = captureError([&] {
      Program prog = p(std::string("fn f() -> Int\n  intent \"x\"\n") + c.src);
      inferTypes(prog);
    });
    REQUIRE(caught.threw);
    REQUIRE_EQ(caught.code, c.code);
  }
}

void text_builtins_reject_wrong_argument_types() {
  g_case = "types: text_builtins_reject_wrong_argument_types";
  // 每个位置都要真的看类型：text_len 收 Int 必须报，而不是当成 Text 发出去。
  const char *bad[] = {
      "  otherwise → text_len(1)\n",
      "  otherwise → text_slice(1, 0, 1)\n",
      "  otherwise → text_slice(\"a\", \"b\", 1)\n",
      "  otherwise → text_contains(\"a\", 1)\n",
      "  otherwise → text_from_int(\"a\")\n",
      "  otherwise → text_to_int(1)\n",
      "  otherwise → text_to_int(true)\n",
  };
  for (const char *src : bad) {
    Caught caught = captureError([&] {
      Program prog = p(std::string("fn f() -> Int\n  intent \"x\"\n") + src);
      inferTypes(prog);
    });
    REQUIRE(caught.threw);
    REQUIRE_EQ(caught.code, DiagCode::ArgTypeMismatch);
  }
}

void text_builtins_return_the_declared_types() {
  g_case = "types: text_builtins_return_the_declared_types";
  // 返回类型错了会在「声明 vs 实际」那条检查里报，所以这四条同时证明了：
  // 名字被识别、返回类型被推断、结果能进 let 和插值。
  const std::pair<const char *, const char *> good[] = {
      {"Int", "  otherwise → text_len(\"abc\")\n"},
      {"Text", "  otherwise → text_slice(\"abc\", 0, 1)\n"},
      {"Bool", "  otherwise → text_contains(\"abc\", \"b\")\n"},
      {"Option<Int>", "  otherwise → text_to_int(\"12\")\n"},
  };
  for (const auto &[ret, body] : good) {
    Caught caught = captureError([&] {
      Program prog = p(std::string("fn f() -> ") + ret + "\n  intent \"x\"\n" + body);
      inferTypes(prog);
    });
    if (caught.threw) report(__FILE__, __LINE__, std::string(body) + " 应当通过，却报: " + caught.message);
  }
  // text_from_int 的另一半：它返回 Text，所以可以直接进插值。
  Caught caught = captureError([&] {
    Program prog = p(
        "fn f(n: Int) -> Text\n"
        "  intent \"x\"\n"
        "  otherwise → \"n={text_from_int(n)}\"\n");
    inferTypes(prog);
  });
  if (caught.threw) report(__FILE__, __LINE__, "text_from_int 应当可用于插值，却报: " + caught.message);
  // 反过来：text_to_int 返回 Option<Int>，插值会拒（T0437）—— 没有隐式 toString。
  Caught rejected = captureError([&] {
    Program prog = p(
        "fn f(t: Text) -> Text\n"
        "  intent \"x\"\n"
        "  otherwise → \"n={text_to_int(t)}\"\n");
    inferTypes(prog);
  });
  REQUIRE(rejected.threw);
  REQUIRE_EQ(rejected.code, DiagCode::InterpNotText);
}

const Case kCases[] = {
    {"collection_builtins_check_types_and_arity", collection_builtins_check_types_and_arity},
    {"lexes_a_function", lexes_a_function},
    {"longest_operator_wins", longest_operator_wins},
    {"tab_indent_is_rejected", tab_indent_is_rejected},
    {"blank_lines_and_comments_do_not_end_a_block", blank_lines_and_comments_do_not_end_a_block},
    {"dedent_matches_javascript", dedent_matches_javascript},
    {"unicode_columns_are_char_based", unicode_columns_are_char_based},
    {"unterminated_things_are_errors_not_panics", unterminated_things_are_errors_not_panics},
    {"integer_overflow_is_reported", integer_overflow_is_reported},

    {"parses_a_full_function", parses_a_full_function},
    {"pratt_precedence_matches_js", pratt_precedence_matches_js},
    {"parses_generic_types_and_defaults", parses_generic_types_and_defaults},
    {"parses_enum_with_variants", parses_enum_with_variants},
    {"body_order_is_part_of_the_grammar", body_order_is_part_of_the_grammar},
    {"reports_what_was_expected", reports_what_was_expected},

    {"missing_intent_is_an_error", missing_intent_is_an_error},
    {"chain_must_end_with_otherwise", chain_must_end_with_otherwise},
    {"example_arity_is_checked", example_arity_is_checked},
    {"duplicate_names_are_rejected", duplicate_names_are_rejected},
    {"duplicate_variants_are_rejected", duplicate_variants_are_rejected},
    {"missing_example_is_only_a_warning", missing_example_is_only_a_warning},

    {"formats_location_source_line_caret_and_hint", formats_location_source_line_caret_and_hint},
    {"omits_unknown_location_and_empty_hint", omits_unknown_location_and_empty_hint},

    {"quotes_text_like_source_literals", quotes_text_like_source_literals},
    {"json_escaping_matches_stringify", json_escaping_matches_stringify},

    {"empty_program_serializes_like_js", empty_program_serializes_like_js},
    {"fn_with_null_intent_and_ret", fn_with_null_intent_and_ret},
    {"param_default_serializes_as_null", param_default_serializes_as_null},

    {"infers_arithmetic_and_text", infers_arithmetic_and_text},
    {"rejects_int_plus_text", rejects_int_plus_text},
    {"rejects_when_condition_that_is_not_bool", rejects_when_condition_that_is_not_bool},
    {"rejects_unknown_name", rejects_unknown_name},
    {"assigns_distinct_variant_numbers", assigns_distinct_variant_numbers},
    {"option_inference_and_typed_payloads", option_inference_and_typed_payloads},
    {"none_has_a_single_spelling", none_has_a_single_spelling},
    {"language_diagnostics_always_carry_a_line", language_diagnostics_always_carry_a_line},
    {"foreign_habit_keywords_get_their_own_message", foreign_habit_keywords_get_their_own_message},
    {"reserved_words_are_rejected_as_names", reserved_words_are_rejected_as_names},
    {"redundant_annotation_warns_with_a_fix", redundant_annotation_warns_with_a_fix},
    {"shadowing_a_top_level_const_warns_in_three_places",
     shadowing_a_top_level_const_warns_in_three_places},
    {"option_and_result_match_diagnostics", option_and_result_match_diagnostics},
    {"unsupported_option_output_has_a_diagnostic", unsupported_option_output_has_a_diagnostic},
    {"nested_result_match_keeps_cfg_valid", nested_result_match_keeps_cfg_valid},
    {"result_keeps_both_branches", result_keeps_both_branches},
    {"ok_and_err_reach_a_result_returning_signature", ok_and_err_reach_a_result_returning_signature},
    {"result_is_not_an_int", result_is_not_an_int},
    {"missing_result_branch_is_only_checked_on_demand", missing_result_branch_is_only_checked_on_demand},
    {"parses_and_types_a_variant_with_fields", parses_and_types_a_variant_with_fields},
    {"a_fielded_variant_is_a_payload_type", a_fielded_variant_is_a_payload_type},
    {"a_fielded_variant_must_be_called", a_fielded_variant_must_be_called},

    {"parses_a_local_binding", parses_a_local_binding},
    {"a_binding_is_visible_to_later_bindings_and_clauses",
     a_binding_is_visible_to_later_bindings_and_clauses},
    {"a_binding_carries_its_inferred_type", a_binding_carries_its_inferred_type},
    {"a_binding_cannot_reuse_a_live_name", a_binding_cannot_reuse_a_live_name},
    {"a_binding_cannot_hold_unit", a_binding_cannot_hold_unit},
    {"a_binding_becomes_an_alloca_and_a_load", a_binding_becomes_an_alloca_and_a_load},
    {"a_closure_is_a_function_pointer_and_an_environment",
     a_closure_is_a_function_pointer_and_an_environment},
    {"a_closure_captures_by_value", a_closure_captures_by_value},
    {"the_capture_list_is_sorted_and_excludes_parameters",
     the_capture_list_is_sorted_and_excludes_parameters},
    {"a_closure_parameter_may_not_shadow_an_outer_name",
     a_closure_parameter_may_not_shadow_an_outer_name},
    {"a_closure_argument_must_match_its_type", a_closure_argument_must_match_its_type},
    {"a_closure_argument_count_is_checked", a_closure_argument_count_is_checked},
    {"a_closure_parameter_may_not_have_a_default", a_closure_parameter_may_not_have_a_default},
    {"a_closure_type_needs_parameters_and_a_return",
     a_closure_type_needs_parameters_and_a_return},
    {"assignment_reloads_the_slot_on_every_read", assignment_reloads_the_slot_on_every_read},
    {"assignment_may_chain_on_the_same_name", assignment_may_chain_on_the_same_name},
    {"assignment_to_an_unknown_name_is_rejected", assignment_to_an_unknown_name_is_rejected},
    {"assignment_must_match_the_binding_type", assignment_must_match_the_binding_type},
    {"a_parameter_is_not_assignable", a_parameter_is_not_assignable},
    {"a_bare_expression_line_is_rejected", a_bare_expression_line_is_rejected},
    {"a_closure_captures_the_value_after_assignment", a_closure_captures_the_value_after_assignment},
    {"a_const_cannot_be_assigned", a_const_cannot_be_assigned},
    {"a_const_defined_at_top_level_is_visible_in_functions", a_const_defined_at_top_level_is_visible_in_functions},
    {"a_const_after_clauses_is_rejected", a_const_after_clauses_is_rejected},
    {"a_const_annotation_must_agree_with_the_value", a_const_annotation_must_agree_with_the_value},
    {"a_local_const_is_visible_to_later_bindings", a_local_const_is_visible_to_later_bindings},

    {"a_list_literal_takes_its_element_type_from_the_first_item", a_list_literal_takes_its_element_type_from_the_first_item},
    {"an_empty_list_stays_polymorphic", an_empty_list_stays_polymorphic},
    {"heterogeneous_list_is_rejected", heterogeneous_list_is_rejected},
    {"interpolation_only_takes_text", interpolation_only_takes_text},
    {"a_when_expression_is_a_value", a_when_expression_is_a_value},
    {"match_binds_the_fields_of_a_payload_variant", match_binds_the_fields_of_a_payload_variant},
    {"match_must_cover_every_variant_or_end_with_otherwise", match_must_cover_every_variant_or_end_with_otherwise},
    {"a_variant_field_cannot_be_read_outside_match", a_variant_field_cannot_be_read_outside_match},
    {"record_fields_accept_named_parameters_and_payloads", record_fields_accept_named_parameters_and_payloads},
    {"record_nested_and_container_fields_keep_context", record_nested_and_container_fields_keep_context},
    {"record_generic_fields_and_constant_expectations", record_generic_fields_and_constant_expectations},
    {"record_projection_rejects_multiple_variants_and_missing_fields", record_projection_rejects_multiple_variants_and_missing_fields},
    {"recursive_enums_box_only_cyclic_inline_fields", recursive_enums_box_only_cyclic_inline_fields},
    {"mutual_recursion_shares_a_finite_constructor_base", mutual_recursion_shares_a_finite_constructor_base},
    {"recursive_container_bases_and_function_signatures", recursive_container_bases_and_function_signatures},
    {"recursive_generic_instances_complete_the_final_metadata", recursive_generic_instances_complete_the_final_metadata},
    {"recursive_generic_wrappers_register_all_forward_shapes", recursive_generic_wrappers_register_all_forward_shapes},
    {"recursive_types_without_finite_bases_have_a_specific_diagnostic", recursive_types_without_finite_bases_have_a_specific_diagnostic},
    {"recursive_type_support_keeps_comparability_and_resource_guards", recursive_type_support_keeps_comparability_and_resource_guards},
    {"float_tokens_ast_and_formatting_keep_numeric_identity", float_tokens_ast_and_formatting_keep_numeric_identity},
    {"float_literal_ranges_and_text_parsing_are_explicit", float_literal_ranges_and_text_parsing_are_explicit},
    {"float_arithmetic_never_promotes_int_or_accepts_remainder", float_arithmetic_never_promotes_int_or_accepts_remainder},
    {"float_constant_evaluation_uses_ieee_and_checked_conversions", float_constant_evaluation_uses_ieee_and_checked_conversions},
    {"float_collection_keys_reject_hidden_recursive_components", float_collection_keys_reject_hidden_recursive_components},
    {"float_generics_loops_and_recursive_fields_keep_their_types", float_generics_loops_and_recursive_fields_keep_their_types},
    {"collection_empty_constructors_resolve_explicit_and_update_contexts", collection_empty_constructors_resolve_explicit_and_update_contexts},
    {"collection_contexts_merge_branches_nested_literals_and_misses", collection_contexts_merge_branches_nested_literals_and_misses},
    {"collection_for_binders_are_typed_captured_and_scoped", collection_for_binders_are_typed_captured_and_scoped},
    {"collection_generics_infer_empty_arguments_and_mutable_loop_locals", collection_generics_infer_empty_arguments_and_mutable_loop_locals},
    {"collection_updates_are_restricted_to_value_roots", collection_updates_are_restricted_to_value_roots},
    {"collection_unknown_arguments_and_deleted_builtins_fail_explicitly", collection_unknown_arguments_and_deleted_builtins_fail_explicitly},
    {"collection_closure_values_and_borrowed_assignability_remain_distinct", collection_closure_values_and_borrowed_assignability_remain_distinct},
    {"a_loop_is_a_statement_not_a_value", a_loop_is_a_statement_not_a_value},
    {"a_while_body_is_a_block_child", a_while_body_is_a_block_child},
    {"a_for_carries_name_bounds_and_body", a_for_carries_name_bounds_and_body},
    {"a_loop_condition_must_be_bool", a_loop_condition_must_be_bool},
    {"a_for_range_must_be_int", a_for_range_must_be_int},
    {"break_outside_a_loop_is_rejected", break_outside_a_loop_is_rejected},
    {"a_loop_body_has_its_own_scope", a_loop_body_has_its_own_scope},
    {"a_loop_variable_cannot_be_assigned", a_loop_variable_cannot_be_assigned},
    {"import_parses_path_names_and_alias", import_parses_path_names_and_alias},
    {"a_bare_import_has_no_names_and_no_alias", a_bare_import_has_no_names_and_no_alias},

    {"compiles_a_tiny_program_to_ir", compiles_a_tiny_program_to_ir},
    {"division_and_remainder_emit_defined_runtime_guards", division_and_remainder_emit_defined_runtime_guards},
    {"repeated_frontend_builds_are_byte_stable", repeated_frontend_builds_are_byte_stable},
    {"reports_the_first_compile_error", reports_the_first_compile_error},


    {"diagnostic_paths_use_snapshot_separators", diagnostic_paths_use_snapshot_separators},
    {"only_named_codes_quote_intent", only_named_codes_quote_intent},
    {"intent_section_renders_between_source_and_hint", intent_section_renders_between_source_and_hint},
    {"codes_off_the_list_stay_silent_about_intent", codes_off_the_list_stay_silent_about_intent},
    {"json_exposes_intent_as_its_own_field", json_exposes_intent_as_its_own_field},
    {"intent_contradiction_is_only_a_warning", intent_contradiction_is_only_a_warning},
    {"unmentioned_variants_are_not_intent_contradictions", unmentioned_variants_are_not_intent_contradictions},
    {"missing_intent_does_not_produce_intent_contradiction", missing_intent_does_not_produce_intent_contradiction},
    {"code_does_not_touch_the_human_rendering", code_does_not_touch_the_human_rendering},
    {"each_stage_carries_its_code", each_stage_carries_its_code},
    {"text_builtins_check_argument_count", text_builtins_check_argument_count},    {"text_builtins_reject_wrong_argument_types", text_builtins_reject_wrong_argument_types},
    {"text_builtins_return_the_declared_types", text_builtins_return_the_declared_types},
    {"negative_int_literals_render_canonically", negative_int_literals_render_canonically},
    {"code_table_is_a_contract", code_table_is_a_contract},
    {"the_first_code_keeps_its_id", the_first_code_keeps_its_id},
    {"derive_clauses_become_eq_and_show", derive_clauses_become_eq_and_show},
    {"derive_json_clauses_generate_trait_and_impl", derive_json_clauses_generate_trait_and_impl},
    {"derive_rejections_use_one_diagnostic", derive_rejections_use_one_diagnostic},
    {"derived_show_reuses_the_example_renderer", derived_show_reuses_the_example_renderer},
};

}  // namespace

int main() {
  for (const Case &c : kCases) {
    try {
      c.fn();
    } catch (const std::exception &e) {
      g_case = c.name;
      report(__FILE__, __LINE__, std::string("用例抛出异常:") + e.what());
    }
  }
  if (g_failures == 0) {
    std::printf("%d 个单元测试通过\n", static_cast<int>(sizeof(kCases) / sizeof(Case)));
    return 0;
  }
  std::printf("%d 处失败\n", g_failures);
  return 1;
}
