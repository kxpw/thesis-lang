#include "builtin_enums.h"

namespace thesis {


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

}  // namespace thesis
