#include "thesis/parser.h"
#include "thesis/float.h"
#include "thesis/parser_internal.h"
#include "thesis/service_builtins.h"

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

}  // namespace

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

bool keywordReject(const Token &tk, KeywordReject &out) {
  if (tk.kind != TokenKind::Kw) return false;
  KeywordAdvice advice;
  if (foreignKeywordAdvice(tk.symbol(), advice)) {
    out.code = DiagCode::ForeignKeyword;
    out.message = advice.message;
    out.hint = advice.hint;
    return true;
  }
  if (isReservedWord(tk.symbol())) {
    out.code = DiagCode::ReservedWord;
    out.message = "`" + tk.symbol() + "` 保留给将来的语法，现在还不能当名字用";
    out.hint = "换一个名字；等这个语法落地后再用";
    return true;
  }
  return false;
}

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
    // 期望一个名字却读到了别语言的习惯写法或保留词：直接说清楚该写什么，
    // 而不是「这里应该是 IDENT，但读到了关键字 if」。
    if (kind == TokenKind::Ident) {
      KeywordReject reject;
      if (keywordReject(peek(0), reject))
        throw failAt(reject.code, reject.message, reject.hint, peek(0));
    }
    const std::string want =
        value != nullptr ? "「" + std::string(value) + "」" : std::string(tokenKindName(kind));
    throw failAt(DiagCode::TokenExpected, "这里应该是 " + want + "，但读到了" + describe(peek(0)),
                 "每个结构的位置是固定的；看看上一行是不是少了或者多了东西", peek(0));
  }
  return nextTok();
}

Token Parser::expectBranchArrow() {
  // `→` 和 `->` 在分支位置是同一件事。写成 `->` 时记下位置，
  // `thesis format` 用它把这一处规范成 `→`（函数签名的 `->` 不受影响）。
  if (atOp("->")) {
    const Token t = nextTok();
    branchArrows_.push_back(ArrowMark{t.line, t.col});
    return t;
  }
  if (atOp("→")) return nextTok();
  throw failAt(DiagCode::TokenExpected,
               "这里应该是分支箭头「→」或「->」，但读到了" + describe(peek(0)),
               "分支写成 `条件 → 值`；`->` 也接受，格式化时会统一成 →", peek(0));
}

namespace {

/// `IoError`：语言预置的错误枚举（ROADMAP-DETAIL §2.3）。
///
/// 文件与目录操作失败时用它带原因。它必须在标准①的 `count_lines` 里就能用，
/// 而那时还没有「预置模块」机制，所以这里合成一份声明 **注入每个程序**。
/// 复用现成的枚举机制（变体、`match`、发射布局）—— 不特判，就不会有第二套语义。
///
/// 用户自己声明了 `IoError` 时不注入：那是他的类型，不是我们的。
Decl makeIoErrorDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "IoError";
  auto textField = [](const char *variant, const char *field) {
    VariantDecl v;
    v.name = variant;
    Param p;
    p.name = field;
    p.ty.name = "Text";
    v.params.push_back(std::move(p));
    return v;
  };
  d.en.variants.push_back(textField("NotFound", "path"));
  d.en.variants.push_back(textField("Denied", "path"));
  d.en.variants.push_back(textField("Invalid", "path"));
  d.en.variants.push_back(textField("Other", "message"));
  return d;
}

/// `JsonDecodeError`：`json_decode` 的失败类型（P0-3，derive Json 的解码方向）。
///
/// 和 `IoError` / `RegexError` 同一套做法：合成声明注入，复用现成的枚举机制。
/// 五支各自说清「读不出来的原因」——这是「错误是具名类型」的直接要求：
/// 调用方要能对「缺字段」和「字段类型不对」分别处理。
Decl makeJsonDecodeErrorDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "JsonDecodeError";
  auto textField = [](const char *variant, const char *field) {
    VariantDecl v;
    v.name = variant;
    Param p;
    p.name = field;
    p.ty.name = "Text";
    v.params.push_back(std::move(p));
    return v;
  };
  d.en.variants.push_back(textField("Syntax", "message"));
  d.en.variants.push_back(textField("UnknownVariant", "name"));
  VariantDecl missing;
  missing.name = "MissingVariant";
  d.en.variants.push_back(std::move(missing));
  d.en.variants.push_back(textField("MissingField", "name"));
  d.en.variants.push_back(textField("TypeMismatch", "name"));
  d.en.variants.push_back(textField("UnknownField", "name"));
  return d;
}

/// `TextError`：`text_from_bytes` 的失败类型（ROADMAP-DETAIL §2.4）。
///
/// 和 `IoError` 同一套做法：合成一份声明注入，复用现成的枚举机制，不特判。
/// 用户自己写了 `TextError` 就不注入。
Decl makeTextErrorDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "TextError";
  VariantDecl v;
  v.name = "InvalidUtf8";
  Param p;
  p.name = "at";
  p.ty.name = "Int";
  v.params.push_back(std::move(p));
  d.en.variants.push_back(std::move(v));
  return d;
}

/// `ProcessOutput` / `ProcessError`：`run_process` 的两个结果类型（ROADMAP 4.5）。
///
/// `ProcessOutput` 是一个**单变体枚举**，也就是这门语言里的「记录」（1.5）：
/// 命令、退出码、两个流。退出码在字段里而不在 `Err` 里，理由见
/// specs/stdlib2-design.md §2.2：非零退出码是被调用程序的正常回答，不是这一侧失败。
/// `ProcessError` 的三支都带命令（ROADMAP §10 第 9 条：错误要指出是哪一层出的错）。
///
/// 用户自己声明了同名的枚举就不注入 —— 那是他的类型，不是我们的。
Decl makeProcessOutputDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "ProcessOutput";
  VariantDecl v;
  v.name = "ProcessOutput";
  auto field = [](const char *name, const char *ty) {
    Param p;
    p.name = name;
    p.ty.name = ty;
    return p;
  };
  v.params.push_back(field("command", "Text"));
  v.params.push_back(field("code", "Int"));
  v.params.push_back(field("stdout", "Text"));
  v.params.push_back(field("stderr", "Text"));
  d.en.variants.push_back(std::move(v));
  return d;
}

Decl makeProcessErrorDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "ProcessError";
  for (const char *name : {"Denied", "SpawnFailed", "InvalidOutput"}) {
    VariantDecl v;
    v.name = name;
    Param p;
    p.name = "command";
    p.ty.name = "Text";
    v.params.push_back(std::move(p));
    d.en.variants.push_back(std::move(v));
  }
  return d;
}

/// `TimeError`：`format_time` 的失败类型（ROADMAP 4.5）。
///
/// 两支各自带自己的原因：时刻表示不了带**那个时刻**，格式串不合法带**那个格式串**。
/// 和 `IoError` / `ProcessError` 同一套做法：合成声明注入（按需），用户自己写了
/// 同名的枚举就不注入。
Decl makeTimeErrorDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "TimeError";
  VariantDecl instant;
  instant.name = "InvalidInstant";
  Param seconds;
  seconds.name = "seconds";
  seconds.ty.name = "Int";
  instant.params.push_back(std::move(seconds));
  d.en.variants.push_back(std::move(instant));
  VariantDecl format;
  format.name = "InvalidFormat";
  Param pattern;
  pattern.name = "format";
  pattern.ty.name = "Text";
  format.params.push_back(std::move(pattern));
  d.en.variants.push_back(std::move(format));
  return d;
}

/// `RegexError` / `RegexMatch`：正则三内建的结果类型（specs/verifications/REGEX.md）。
///
/// 和 `TextError` / `ProcessError` 同一套做法：合成声明注入，复用现成的枚举机制
/// （变体、字段、`match`、发射布局），不特判。
/// `RegexError.InvalidPattern(pattern, at)` 带上**那个** pattern 与第一个看不懂
/// 的字符的码点下标 —— 写错的正则和没匹配上是两件事（specs/stdlib2-design.md §5）。
Decl makeRegexErrorDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "RegexError";
  VariantDecl v;
  v.name = "InvalidPattern";
  Param pattern;
  pattern.name = "pattern";
  pattern.ty.name = "Text";
  v.params.push_back(std::move(pattern));
  Param at;
  at.name = "at";
  at.ty.name = "Int";
  v.params.push_back(std::move(at));
  d.en.variants.push_back(std::move(v));
  return d;
}

/// `RegexMatch(start, end, groups)`：单变体枚举（记录）。`start`/`end` 是**码点**
/// 下标（与 `text_len` / `text_slice` 同一套），`groups` 只装捕获组 1..n，
/// 整串匹配由 start/end 表示，不在列表里重复一份。
Decl makeRegexMatchDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "RegexMatch";
  VariantDecl v;
  v.name = "RegexMatch";
  Param start;
  start.name = "start";
  start.ty.name = "Int";
  v.params.push_back(std::move(start));
  Param end;
  end.name = "end";
  end.ty.name = "Int";
  v.params.push_back(std::move(end));
  Param groups;
  groups.name = "groups";
  groups.ty.name = "List";
  TypeRef element;
  element.name = "Text";
  groups.ty.args.push_back(std::move(element));
  v.params.push_back(std::move(groups));
  d.en.variants.push_back(std::move(v));
  return d;
}

/// `NetError`：六个 `net_*` 内建的失败类型（ROADMAP 6.2，specs/net-design.md §3）。
///
/// 十个变体都不带字段：原因由函数名 + 变体说清，地址不进错误值。运行期只回报
/// **原因码**（0–9，顺序与本表一致；`-1` = 成功），`Result` 与枚举的布局仍归发射器。
/// 和 `IoError` / `ProcessError` 同一套做法：按需注入（见到 `NetError` 或任何一个
/// `net_*` / `fake_net*` 名字才合成），用户自己写了同名枚举就不注入。
Decl makeNetErrorDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "NetError";
  for (const char *name : {"BindFailed", "ConnectFailed", "ResolveFailed", "AcceptFailed",
                           "SendFailed", "RecvFailed", "Closed", "InvalidHandle",
                           "PermissionDenied", "Cancelled"}) {
    VariantDecl v;
    v.name = name;
    d.en.variants.push_back(std::move(v));
  }
  return d;
}

/// `HttpError` / `HttpResponse`：6.2 的 HTTP 客户端的失败与成功类型
/// （specs/stdlib2-design.md §4 定下的形状，交付在 6.2 之后）。
///
/// 六个失败变体**都带字段**：连接失败要说是哪台主机、哪一层出的错
/// （ROADMAP §10 第 9 条「错误要指出是哪一层出的错」），URL 拼错要说清是哪个
/// URL，超过上限要说清上限是多少。`HttpResponse` 是**单变体枚举**——也就是
/// 这门语言里的「记录」（1.5）：状态码、头、正文；`headers` 每项是
/// `"Name: value"`，名字保留服务端给的大小写。
///
/// 和 `IoError` / `NetError` 同一套做法：按需注入（见到两个类型名或三个内建名
/// 才合成），用户自己声明了同名枚举就不覆盖他的类型。
Decl makeHttpErrorDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "HttpError";
  // 两个字段的变体：`(Text, Text)` 或 `(Text, Int)`，只有名字和第二个类型不同。
  auto pair = [&d](const char *variant, const char *first, const char *second,
                   const char *secondType) {
    VariantDecl v;
    v.name = variant;
    Param a;
    a.name = first;
    a.ty.name = "Text";
    v.params.push_back(std::move(a));
    Param b;
    b.name = second;
    b.ty.name = secondType;
    v.params.push_back(std::move(b));
    d.en.variants.push_back(std::move(v));
  };
  pair("Connect", "host", "cause", "Text");
  pair("Tls", "host", "cause", "Text");
  pair("Timeout", "url", "millis", "Int");
  pair("TooLarge", "url", "limit", "Int");
  // BadUrl 只有一个字段：拼错 URL 的时候没有能说出口的主机名，只有那条 URL。
  VariantDecl badUrl;
  badUrl.name = "BadUrl";
  Param url;
  url.name = "url";
  url.ty.name = "Text";
  badUrl.params.push_back(std::move(url));
  d.en.variants.push_back(std::move(badUrl));
  pair("BadResponse", "url", "cause", "Text");
  return d;
}

Decl makeHttpResponseDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "HttpResponse";
  VariantDecl v;
  v.name = "HttpResponse";
  Param status;
  status.name = "status";
  status.ty.name = "Int";
  v.params.push_back(std::move(status));
  Param headers;
  headers.name = "headers";
  headers.ty.name = "List";
  TypeRef text;
  text.name = "Text";
  headers.ty.args.push_back(std::move(text));
  v.params.push_back(std::move(headers));
  Param body;
  body.name = "body";
  body.ty.name = "Text";
  v.params.push_back(std::move(body));
  d.en.variants.push_back(std::move(v));
  return d;
}

Decl makeHttpServiceRecord(bool request) {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = request ? "HttpRequest" : "HttpReply";
  VariantDecl variant;
  variant.name = d.en.name;
  auto field = [&](const char *name, const char *type) {
    Param p;
    p.name = name;
    p.ty.name = type;
    variant.params.push_back(std::move(p));
  };
  if (request) { field("method", "Text"); field("target", "Text"); }
  else field("status", "Int");
  Param headers;
  headers.name = "headers";
  headers.ty.name = "List";
  TypeRef text;
  text.name = "Text";
  headers.ty.args.push_back(std::move(text));
  variant.params.push_back(std::move(headers));
  field("body", "Bytes");
  d.en.variants.push_back(std::move(variant));
  return d;
}

Decl makeTlsServeErrorDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "TlsServeError";
  for (const char *name : {"ListenFailed", "Configuration", "AcceptFailed", "Cancelled"}) {
    VariantDecl variant;
    variant.name = name;
    d.en.variants.push_back(std::move(variant));
  }
  return d;
}

/// `FileStat`：`fs_stat` 的结果（流式文件 I/O 包）。单变体枚举就是「记录」：
/// 大小（字节）+ 是不是目录。用户自己声明了同名枚举就不注入。
Decl makeFileStatDecl() {
  Decl d;
  d.kind = Decl::Enum;
  d.en.name = "FileStat";
  VariantDecl v;
  v.name = "FileStat";
  Param size;
  size.name = "size";
  size.ty.name = "Int";
  Param isDir;
  isDir.name = "is_dir";
  isDir.ty.name = "Bool";
  v.params.push_back(std::move(size));
  v.params.push_back(std::move(isDir));
  d.en.variants.push_back(std::move(v));
  return d;
}

}  // namespace

Program Parser::parseProgram() {
  Program program;
  program.file = src_.file;
  // 默认「产物里嵌的路径 = 诊断用的路径」；`loadImports` 之后会把它换成相对
  // 项目根的形式（见 `Program::emitFile`）。
  program.emitFile = src_.file;
  skipNewlines();
  while (!at(TokenKind::Eof, nullptr)) {
    Decl d;
    if (atKw("pub")) {
      nextTok();
      d.isPublic = true;
      if (!atKw("fn") && !atKw("enum") && !atKw("const") && !atKw("trait") && !atKw("impl") &&
          !atKw("extern"))
        throw fail(DiagCode::DeclExpected, "pub 后面只能声明 fn、enum、const、trait、impl 或 extern",
                   "pub 是导出标记，写在声明的开头");
    }
    if (atKw("trait")) {
      d.kind = Decl::Trait;
      d.tr.line = nextTok().line;
      d.tr.name = expect(TokenKind::Ident, nullptr).text();
      if (atOp("<")) throw fail(DiagCode::ArgTypeMismatch, "trait 不支持类型参数",
                                 "trait 只对具体类型生效；泛型写成方法上的 <T>");
      expect(TokenKind::Newline, nullptr);
      expect(TokenKind::Indent, nullptr);
      skipNewlines();
      while (!at(TokenKind::Dedent, nullptr)) {
        if (atKw("type"))
          throw fail(DiagCode::ArgTypeMismatch, "trait 不支持关联类型",
                     "trait 里只写方法；类型参数写在用到它的函数上");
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
      im.typeParams = parseTypeParameters();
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
    } else if (atKw("extern")) {
      // `extern fn`（4.1 调 C 库）：顶层声明，没有函数体。
      d.kind = Decl::External;
      d.ext = parseExternal();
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
      KeywordReject reject;
      if (keywordReject(peek(0), reject))
        throw failAt(reject.code, reject.message, reject.hint, peek(0));
      throw fail(DiagCode::DeclExpected,
                 "文件里只能有 import、fn、enum 或 const，但读到了" + describe(peek(0)), "");
    }
    program.decls.push_back(std::move(d));
    skipNewlines();
  }
  // 交给格式化器：写成 `->` 的分支的位置（行/列）。
  program.branchArrows = branchArrows_;
  // 预置枚举：只有程序**真的会用到** IoError 时才注入。为什么按需而不是无条件：
  // 注入的声明会进入 `Program::decls`，而 `decls` 是「源文件里写了什么」的信实
  // 记录。无条件注入会让每个模块都导出一个 IoError（无 `pub` 的模块全导出），
  // 导入时报同名冲突；也会让按位置遍历 `decls` 的检查看到源码里没有的声明。
  //
  // 扫 token 是保守的过度近似：凡是**返回 Result<…, IoError> 的 fs 内建**，
  // 调用点不一定写出 `IoError`（比如 `fs_list(fs, "a")` 直接进 `match`），
  // 但它们的名字一定会出现。所以名字表要和 `isIoBuiltinName` 保持同步。
  static const char *const kIoBuiltins[] = {"fs_read",     "fs_read_bytes", "fs_write",
                                            "fs_append",   "fs_list",       "fs_exists",
                                            "fs_open_read", "fs_open_write", "fs_open_append",
                                            "fs_read_chunk", "fs_read_line", "fs_write_bytes",
                                            "fs_close",    "fs_remove",     "fs_rename",
                                            "fs_mkdir",    "fs_stat"};
  bool needsIoError = false;
  for (const Token &t : toks_) {
    if (t.text() == "IoError") {
      needsIoError = true;
      break;
    }
    for (const char *builtin : kIoBuiltins)
      if (t.text() == builtin) {
        needsIoError = true;
        break;
      }
    if (needsIoError) break;
  }
  bool hasIoError = false;
  for (const Decl &d : program.decls)
    if (d.kind == Decl::Enum && d.en.name == "IoError") {
      hasIoError = true;
      break;
    }
  if (needsIoError && !hasIoError) program.decls.push_back(makeIoErrorDecl());
  // `FileStat` 是 `fs_stat` 的结果类型（流式文件 I/O 包）。和 IoError 同一套
  // 按需注入：见到 `fs_stat` 或类型名才合成，用户自己写了同名枚举就不注入。
  bool needsFileStat = false;
  for (const Token &t : toks_) {
    if (t.text() == "FileStat" || t.text() == "fs_stat") {
      needsFileStat = true;
      break;
    }
  }
  bool hasFileStat = false;
  for (const Decl &d : program.decls)
    if (d.kind == Decl::Enum && d.en.name == "FileStat") {
      hasFileStat = true;
      break;
    }
  if (needsFileStat && !hasFileStat) program.decls.push_back(makeFileStatDecl());
  // `TextError` 同理：`text_from_bytes` / `text_from_codepoint` 的失败支需要一个具名枚举。
  bool needsTextError = false;
  for (const Token &t : toks_) {
    if (t.text() == "TextError" || t.text() == "text_from_bytes" ||
        t.text() == "text_from_bytes_range" || t.text() == "text_from_codepoint") {
      needsTextError = true;
      break;
    }
  }
  bool hasTextError = false;
  for (const Decl &d : program.decls)
    if (d.kind == Decl::Enum && d.en.name == "TextError") {
      hasTextError = true;
      break;
    }
  if (needsTextError && !hasTextError) program.decls.push_back(makeTextErrorDecl());
  // ROADMAP 4.5：`run_process` 的成功与失败类型。和上面两个同一套做法 ——
  // 合成声明注入，复用现成的枚举机制（变体、`match`、发射布局），不特判。
  // 判据同样按需：只有程序里出现 `run_process` / 两个类型名 / 两个假构造器时才注入。
  static const char *const kProcessNames[] = {"run_process", "ProcessOutput", "ProcessError",
                                              "fake_process", "fake_process_result"};
  bool needsProcess = false;
  for (const Token &t : toks_) {
    for (const char *name : kProcessNames)
      if (t.text() == name) {
        needsProcess = true;
        break;
      }
    if (needsProcess) break;
  }
  bool hasProcessOutput = false;
  bool hasProcessError = false;
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Enum) continue;
    if (d.en.name == "ProcessOutput") hasProcessOutput = true;
    if (d.en.name == "ProcessError") hasProcessError = true;
  }
  if (needsProcess && !hasProcessOutput) program.decls.push_back(makeProcessOutputDecl());
  if (needsProcess && !hasProcessError) program.decls.push_back(makeProcessErrorDecl());
  // ROADMAP 4.5：`format_time` 的失败类型。判据同上一组：出现 `format_time`
  // 或 `TimeError` 才注入（调用点不一定写出类型名，所以名字表要两头都扫）。
  bool needsTimeError = false;
  for (const Token &t : toks_) {
    if (t.text() == "format_time" || t.text() == "TimeError") {
      needsTimeError = true;
      break;
    }
  }
  bool hasTimeError = false;
  for (const Decl &d : program.decls)
    if (d.kind == Decl::Enum && d.en.name == "TimeError") {
      hasTimeError = true;
      break;
    }
  if (needsTimeError && !hasTimeError) program.decls.push_back(makeTimeErrorDecl());
  // ROADMAP 6.2：`NetError` 与七个 `net_*` / 四个 `fake_net*` 内建。判据同上：
  // 任何一个名字出现就注入；用户自己声明了 `NetError` 就不覆盖他的类型。
  static const char *const kNetNames[] = {"net_listen",  "net_local_port",   "net_accept",
                                          "net_connect", "net_send",         "net_recv",
                                          "net_close",   "fake_net",         "fake_net_incoming",
                                          "fake_net_listener", "fake_net_connection", "NetError", "http_serve", "http_serve_with_fs"};
  bool needsNetError = false;
  for (const Token &t : toks_) {
    for (const char *name : kNetNames)
      if (t.text() == name) {
        needsNetError = true;
        break;
      }
    if (needsNetError) break;
  }
  bool hasNetError = false;
  for (const Decl &d : program.decls)
    if (d.kind == Decl::Enum && d.en.name == "NetError") {
      hasNetError = true;
      break;
    }
  if (needsNetError && !hasNetError) program.decls.push_back(makeNetErrorDecl());
  // 6.2 的 HTTP 客户端：`HttpError`（带字段）与 `HttpResponse`（单变体记录）。
  // 判据同上面几组 —— 三个内建名或两个类型名出现就注入；用户自己声明了同名
  // 枚举就不覆盖他的类型。
  static const char *const kHttpNames[] = {"http_get", "http_post", "fake_net_response",
                                           "HttpError", "HttpResponse"};
  bool needsHttp = false;
  for (const Token &t : toks_) {
    for (const char *name : kHttpNames)
      if (t.text() == name) {
        needsHttp = true;
        break;
      }
    if (needsHttp) break;
  }
  bool hasHttpError = false;
  bool hasHttpResponse = false;
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Enum) continue;
    if (d.en.name == "HttpError") hasHttpError = true;
    if (d.en.name == "HttpResponse") hasHttpResponse = true;
  }
  if (needsHttp && !hasHttpError) program.decls.push_back(makeHttpErrorDecl());
  if (needsHttp && !hasHttpResponse) program.decls.push_back(makeHttpResponseDecl());
  bool needsService = false;
  bool hasRequest = false, hasReply = false;
  for (const Token &t : toks_)
    if (t.text() == "http_serve" || t.text() == "http_serve_with_fs" ||
        t.text() == "http_serve_tls" || t.text() == "http_serve_tls_with_fs" ||
        t.text() == "HttpRequest" || t.text() == "HttpReply") needsService = true;
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Enum) continue;
    hasRequest |= d.en.name == "HttpRequest";
    hasReply |= d.en.name == "HttpReply";
  }
  if (needsService && !hasRequest) program.decls.push_back(makeHttpServiceRecord(true));
  if (needsService && !hasReply) program.decls.push_back(makeHttpServiceRecord(false));
  bool needsTlsService = false, hasTlsError = false;
  for (const Token &t : toks_)
    if (t.text() == "http_serve_tls" || t.text() == "http_serve_tls_with_fs" || t.text() == "TlsServeError") needsTlsService = true;
  for (const Decl &d : program.decls)
    if (d.kind == Decl::Enum && d.en.name == "TlsServeError") hasTlsError = true;
  if (needsTlsService && !hasTlsError) program.decls.push_back(makeTlsServeErrorDecl());

  // 正则三内建：`RegexError` 与 `RegexMatch`。判据同上：出现任何一个内建名或
  // 类型名就注入；用户自己写了同名枚举就不覆盖他的类型。
  static const char *const kRegexNames[] = {"regex_match", "regex_find",  "regex_replace",
                                            "RegexError",  "RegexMatch"};
  bool needsRegex = false;
  for (const Token &t : toks_) {
    for (const char *name : kRegexNames)
      if (t.text() == name) {
        needsRegex = true;
        break;
      }
    if (needsRegex) break;
  }
  bool hasRegexError = false;
  bool hasRegexMatch = false;
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Enum) continue;
    if (d.en.name == "RegexError") hasRegexError = true;
    if (d.en.name == "RegexMatch") hasRegexMatch = true;
  }
  if (needsRegex && !hasRegexError) program.decls.push_back(makeRegexErrorDecl());
  if (needsRegex && !hasRegexMatch) program.decls.push_back(makeRegexMatchDecl());
  bool needsCompression = false, needsCrypto = false;
  for (const Token &token : toks_) {
    const std::string name = token.text();
    if (name == "CompressionError" || name.rfind("gzip_", 0) == 0 || name.rfind("zstd_", 0) == 0)
      needsCompression = true;
    if (name == "CryptoError" || name.rfind("crypto_", 0) == 0) needsCrypto = true;
  }
  auto injectError = [&](const char *name, const std::array<const char *, 7> &variants) {
    for (const Decl &decl : program.decls)
      if (decl.kind == Decl::Enum && decl.en.name == name) return;
    Decl decl;
    decl.kind = Decl::Enum;
    decl.en.name = name;
    for (const char *variant : variants) {
      VariantDecl item;
      item.name = variant;
      decl.en.variants.push_back(std::move(item));
    }
    program.decls.push_back(std::move(decl));
  };
  if (needsCompression) injectError("CompressionError", compressionErrorNames());
  if (needsCrypto) injectError("CryptoError", cryptoErrorNames());
  // P0-3：`json_decode` 的失败类型。判据同上面几组：出现内建名或类型名才注入；
  // 用户自己声明了 `JsonDecodeError` 就不覆盖他的类型。`derive Json` 只生成编码，
  // 不需要这个枚举，所以触发词里没有 `derive`。
  bool needsJsonError = false;
  for (const Token &t : toks_)
    if (t.text() == "json_decode" || t.text() == "JsonDecodeError") {
      needsJsonError = true;
      break;
    }
  bool hasJsonError = false;
  for (const Decl &d : program.decls)
    if (d.kind == Decl::Enum && d.en.name == "JsonDecodeError") {
      hasJsonError = true;
      break;
    }
  if (needsJsonError && !hasJsonError) program.decls.push_back(makeJsonDecodeErrorDecl());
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

/// `extern fn` 声明（4.1 调 C 库）。签名照 `fn`，但没有函数体；
/// 缩进块里只有 `library` / `symbol` 两条子句，各至多一次。
///
/// 为什么单独一个解析函数而不是复用 `parseFn`：`fn` 的函数体（intent / example /
/// 分支表）在这里一条都不该有，混在一起会让「外部函数没有实现」变成要额外解释的规则。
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

/// 一串语句,直到 `Dedent`。
///
/// `when` / `otherwise` 不在这里:**它们开头的行是分支**,归函数体那个子句循环管。
/// 把它们算进来会让函数体的每条分支都被当成一个 `when` 表达式,
/// 「分支表」和「一个值」就再也分不开了。
///
/// 结束条件只有两个:`Dedent`(块写完了),或者别的不是语句的东西 ——
/// 后者留给调用方去报(比如函数体里的 `when`)。
std::vector<Stmt> Parser::parseStmts() {
  // 循环体是同一套 `stmt`，嵌套深度由缩进决定 —— 没有这一道闸，
  // 一段很深的缩进就能把解析和后续的 AST 析构推到栈溢出（1.11 标准⑥）。
  const Nesting guard(*this, peek(0));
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
    const bool isLet = atKw("let");
    s.kind = isLet ? Stmt::Let : Stmt::Const;
    s.line = nextTok().line;
    if (isLet && atOp("(")) {
      // `let (a, b) = 元组`：按位置解构。`()` 与 `(x)` 都不算——前者是
      // Unit、后者就是括号，和表达式那边省略元组的规则一致。
      nextTok();
      if (atOp(")"))
        throw failAt(DiagCode::TokenExpected, "let 的解构至少要一个名字",
                     "写成 let (a, b) = 元组", peek(0));
      while (true) {
        s.tupleNames.push_back(expect(TokenKind::Ident, nullptr).text());
        if (atOp(",")) { nextTok(); continue; }
        break;
      }
      expect(TokenKind::Op, ")");
      if (s.tupleNames.size() < 2)
        throw failAt(DiagCode::TokenExpected, "单个名字不需要解构",
                     "去掉括号：let a = …；要用元组就写两个以上名字", peek(0));
      expect(TokenKind::Op, "=");
      s.expr = parseExpr(1);
      if (s.expr.kind != ExprKind::Match) expect(TokenKind::Newline, nullptr);
      return s;
    }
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
    throw failAt(DiagCode::TokenExpected, "循环体里这里应该取消缩进，但读到了 " +
                                              describe(peek(0)),
                 "循环体的每条语句缩进要一致；写完后退回上一层", peek(0));
  }
  nextTok();
  return body;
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
  // 6.1 规则一：`spawn` 的操作数是**一次普通调用**，`spawn` 本身是表达式，
  // 值是 `Task<T>`。这里只读前缀形状；「只能是 `let` 初值」由类型层查（T0476）。
  if (atKw("spawn")) {
    const Token t = nextTok();
    Expr call = parseUnary();
    if (call.kind != ExprKind::Call) {
      throw failAt(DiagCode::TaskNotConsumed, "spawn 后面必须跟一次调用",
                   "写成 `let 名字 = spawn f(实参)`：spawn 只启动一次函数调用，操作数不能是任意表达式",
                   t);
    }
    return mkSpawn(std::move(call), t.line);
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
      std::vector<std::string> names;
      bool sawNamed = false;
      if (!atOp(")")) {
        while (true) {
          // `名字: 值` 是命名实参。语法层只看形状；名字对不对由类型层判。
          // 注意 `::` 是**两个** `:` token（turbofish 的 `Box::<Int>.V(…)`），
          // 所以还要确认后面不是第二个 `:`。
          const bool named = at(TokenKind::Ident, nullptr) && peek(1).isOp(":") &&
                             !peek(2).isOp(":");
          if (named) {
            const std::string argName = nextTok().text();
            nextTok();  // `:`
            names.push_back(argName);
            args.push_back(parseExpr(1));
            sawNamed = true;
          } else {
            if (sawNamed)
              throw failAt(DiagCode::TokenExpected, "位置实参不能跟在命名实参后面",
                           "把位置实参写在前面：f(1, 2, name: 3)", peek(0));
            names.emplace_back();
            args.push_back(parseExpr(1));
          }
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
      if (sawNamed) e.argNames = std::move(names);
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

  // 读到缩进却在要一个表达式：多缩进了一层。读者真正做错的是**这一层**的边界，
  // 所以说「这里应该取消缩进」，而不是「缺一个表达式」——
  // 后一句会让人去找一个根本不缺的表达式。
  if (tk.kind == TokenKind::Indent) {
    throw failAt(DiagCode::TokenExpected,
                 "这里应该取消缩进，但读到了" + describe(tk),
                 "缩进决定块：这一层写完了就该退回上一层，不能比上一层更深", tk);
  }

  // 别的语言的习惯写法（if / return / var …）与保留词：
  // 它们的替代写法是固定的，所以在这里给出来，而不是掉到「应该是一个表达式」。
  {
    KeywordReject reject;
    if (keywordReject(tk, reject))
      throw failAt(reject.code, reject.message, reject.hint, tk);
  }

  throw failAt(DiagCode::ExpressionExpected, "这里应该是一个表达式，但读到了" + describe(tk),
               "表达式的位置要写一个值：数字、文本、名字、调用，或者 when / match",
               tk);
}

}  // namespace thesis
