// LSP 服务器的实现。
//
// 分层（见 specs/lsp-design.md）：
//   传输（stdio、Content-Length 帧）→ Server::handle → 编译器库
// 这里只写中间那层：**把一条消息翻译成编译器调用，把结果翻译成 JSON**。
//
// 两个位置约定必须记牢，它们在 LSP 里是最常见的错误源：
//   编译器：行、列都从 **1** 起，列按 **码点** 计（lexer.h）
//   LSP   ：行、列都从 **0** 起，列按 **UTF-16 码元** 计
// 转换只在 `toPosition` / `charColumn` 里做，不在别处。
#include "lsp/server.h"

#include <algorithm>

#include "thesis/ast.h"
#include "thesis/error.h"
#include "thesis/format.h"
#include "thesis/lexer.h"
#include "thesis/parser.h"
#include "thesis/run.h"
#include "thesis/source_format.h"

namespace thesis {
namespace lsp {

namespace {

std::vector<std::string> splitLines(const std::string &text) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : text) {
    if (c == '\n') {
      out.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  out.push_back(cur);
  return out;
}

/// 一行的每个码点占几个 UTF-16 码元。LSP 用 UTF-16，编译器用码点，
/// 两者在 BMP 之外（emoji、部分扩展 CJK）不一致，必须真扫一遍。
std::vector<unsigned> utf16PerChar(const std::string &line) {
  std::vector<unsigned> widths;
  for (size_t i = 0; i < line.size();) {
    unsigned cp = 0;
    const unsigned char c = static_cast<unsigned char>(line[i]);
    size_t step = 1;
    if (c < 0x80) {
      cp = c;
      step = 1;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < line.size()) {
      cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(line[i + 1]) & 0x3F);
      step = 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < line.size()) {
      cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(line[i + 1]) & 0x3F) << 6) |
           (static_cast<unsigned char>(line[i + 2]) & 0x3F);
      step = 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < line.size()) {
      cp = ((c & 0x07) << 18) | ((static_cast<unsigned char>(line[i + 1]) & 0x3F) << 12) |
           ((static_cast<unsigned char>(line[i + 2]) & 0x3F) << 6) |
           (static_cast<unsigned char>(line[i + 3]) & 0x3F);
      step = 4;
    } else {
      // 非法字节。按单码点、单码元处理——不要让整个文档的位置崩掉。
      widths.push_back(1);
      ++i;
      continue;
    }
    widths.push_back(cp <= 0xFFFF ? 1 : 2);
    i += step;
  }
  return widths;
}

/// 1 起的**码点**列 → 0 起的 **UTF-16** 字符列。
/// 越界（列 0 或超出行长）钳到行尾，别让诊断位置崩掉。
long charColumn(const std::string &line, size_t oneBasedCol) {
  if (oneBasedCol == 0) return 0;
  const std::vector<unsigned> widths = utf16PerChar(line);
  size_t acc = 0;
  for (size_t i = 0; i < widths.size(); ++i) {
    acc += widths[i];
    if (acc >= oneBasedCol) return static_cast<long>(acc - 1);
  }
  return static_cast<long>(acc);
}

/// 编译器位置（1 起、码点）→ LSP 位置（0 起、UTF-16）。
Position toPosition(const std::vector<std::string> &lines, size_t oneBasedLine, size_t oneBasedCol) {
  Position p;
  if (oneBasedLine == 0 || lines.empty()) return p;
  const size_t line = std::min(oneBasedLine - 1, lines.size() - 1);
  p.line = static_cast<long>(line);
  p.character = charColumn(lines[line], oneBasedCol);
  return p;
}

/// LSP 位置（0 起、UTF-16）→ 1 起的**码点**列。悬停/跳转要在 token 流里比对。
size_t codepointColumn(const std::vector<std::string> &lines, const Position &pos) {
  if (pos.line < 0 || static_cast<size_t>(pos.line) >= lines.size()) return 1;
  const std::string &line = lines[static_cast<size_t>(pos.line)];
  const std::vector<unsigned> widths = utf16PerChar(line);
  size_t acc = 0;
  size_t idx = 0;
  const size_t want = pos.character < 0 ? 0 : static_cast<size_t>(pos.character);
  while (idx < widths.size() && acc < want) {
    acc += widths[idx];
    ++idx;
  }
  return idx + 1;
}

/// 取诊断码的十进制数。`None` 是 0，编辑器不显示这种。
long codeOf(DiagCode c) { return static_cast<long>(static_cast<int>(c)); }

/// 从 URI 里取出文件名（`file:///c:/x/a.ths` → `a.ths`）。
std::string fileNameOf(const std::string &uri) {
  auto slash = uri.find_last_of('/');
  return slash == std::string::npos ? uri : uri.substr(slash + 1);
}

/// 把 TypeRef 打印成源码写法。
std::string typeRefText(const TypeRef &t) {
  std::string s = t.name;
  if (!t.args.empty()) {
    s += "<";
    for (size_t i = 0; i < t.args.size(); ++i) {
      if (i) s += ", ";
      s += typeRefText(t.args[i]);
    }
    s += ">";
  }
  return s;
}

/// 一个函数声明的签名行。
std::string fnSignature(const FnDecl &fn) {
  std::string s = "fn " + fn.name + "(";
  for (size_t i = 0; i < fn.params.size(); ++i) {
    if (i) s += ", ";
    s += fn.params[i].name + ": " + typeRefText(fn.params[i].ty);
  }
  s += ")";
  if (fn.hasRet) s += " -> " + typeRefText(fn.ret);
  return s;
}

/// intent 原文 + 每个 example 的源码形式（markdown）。
/// 这是 3.3 验收句「悬停显示 `intent` 和 example」的字面实现。
std::string intentAndExamples(const FnDecl &fn) {
  std::string out;
  if (fn.hasIntent && !fn.intent.text.empty()) out += fn.intent.text + "\n\n";
  for (const Example &ex : fn.examples) {
    out += "example `" + formatExpr(ex.call) + " => " + formatExpr(ex.expected) + "`\n\n";
  }
  return out;
}

/// 在程序里按名字找悬停内容。只认顶层声明与 trait/impl 的方法。
/// 返回空表示「这里没有可显示的东西」。
std::string hoverFor(const Program &program, const std::string &name) {
  for (const Decl &d : program.decls) {
    switch (d.kind) {
      case Decl::Fn:
        if (d.fn.name == name) {
          std::string body = "```thesis\n" + fnSignature(d.fn) + "\n```\n\n";
          return body + intentAndExamples(d.fn);
        }
        break;
      case Decl::Enum:
        if (d.en.name == name) {
          std::string body = "```thesis\nenum " + d.en.name + "\n```\n\n";
          for (const VariantDecl &v : d.en.variants) {
            body += "- `" + v.name + "`";
            if (!v.params.empty()) {
              body += "(";
              for (size_t i = 0; i < v.params.size(); ++i) {
                if (i) body += ", ";
                body += v.params[i].name + ": " + typeRefText(v.params[i].ty);
              }
              body += ")";
            }
            body += "\n";
          }
          return body;
        }
        break;
      case Decl::Const:
        if (d.co.name == name) {
          std::string body = "```thesis\nconst " + d.co.name;
          if (d.co.hasAnno) body += ": " + typeRefText(d.co.anno);
          body += "\n```\n";
          return body;
        }
        break;
      case Decl::Trait:
        if (d.tr.name == name) {
          std::string body = "```thesis\ntrait " + d.tr.name + "\n";
          for (const FnDecl &m : d.tr.methods) body += "  " + fnSignature(m) + "\n";
          body += "```\n";
          return body;
        }
        for (const FnDecl &m : d.tr.methods) {
          if (m.name == name) {
            std::string body = "```thesis\n" + fnSignature(m) + "\n```\n\n";
            return body + intentAndExamples(m);
          }
        }
        break;
      case Decl::Implementation:
        for (const FnDecl &m : d.implementation.methods) {
          if (m.name == name) {
            std::string body = "```thesis\nimpl " + typeRefText(d.implementation.trait) + " for " +
                               typeRefText(d.implementation.target) + "\n  " + fnSignature(m) +
                               "\n```\n\n";
            return body + intentAndExamples(m);
          }
        }
        break;
      case Decl::Import:
        break;
    }
  }
  return {};
}

/// 在程序里按名字找声明所在的**行号**（1 起）。找不到返回 0。
/// 只认顶层声明——跨文件、遮蔽、导入别名都不做（设计稿 §2.2）。
size_t declLineFor(const Program &program, const std::string &name) {
  for (const Decl &d : program.decls) {
    if (d.kind == Decl::Fn && d.fn.name == name) return d.fn.line;
    if (d.kind == Decl::Enum && d.en.name == name) return d.en.line;
    if (d.kind == Decl::Const && d.co.name == name) return d.co.line;
    if (d.kind == Decl::Trait && d.tr.name == name) return d.tr.line;
    if (d.kind == Decl::Trait) {
      for (const FnDecl &m : d.tr.methods)
        if (m.name == name) return m.line;
    }
    if (d.kind == Decl::Implementation) {
      for (const FnDecl &m : d.implementation.methods)
        if (m.name == name) return m.line;
    }
  }
  return 0;
}

bool isIdentStart(unsigned char c) {
  return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isIdentCont(unsigned char c) {
  return isIdentStart(c) || (c >= '0' && c <= '9');
}

/// 光标（LSP 位置）落在哪个标识符上。返回标识符文本，空表示不在标识符上。
///
/// 走**码点**偏移而不是 UTF-16：`codepointColumn` 已经把位置翻成了码点列，
/// 这里的字节下标再按 UTF-8 前缀长度推——ASCII 之外的标识符本来就不合法，
/// 所以只要保证不切坏字节即可。
std::string identAt(const std::vector<std::string> &lines, const Position &pos) {
  if (pos.line < 0 || static_cast<size_t>(pos.line) >= lines.size()) return {};
  const std::string &line = lines[static_cast<size_t>(pos.line)];
  const size_t col = codepointColumn(lines, pos);  // 1 起、码点
  if (col == 0) return {};

  // 码点列 → 字节下标。扫一遍码点。
  size_t byte = 0;
  size_t seen = 1;
  while (byte < line.size() && seen < col) {
    const unsigned char c = static_cast<unsigned char>(line[byte]);
    byte += c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
    ++seen;
  }
  if (byte > line.size()) return {};
  // 光标正好在标识符末尾时，退一格——编辑器里这很常见（刚打完一个词）。
  if (byte == line.size() || !isIdentCont(static_cast<unsigned char>(line[byte]))) {
    if (byte > 0 && isIdentCont(static_cast<unsigned char>(line[byte - 1]))) --byte;
  }
  if (byte >= line.size() || !isIdentCont(static_cast<unsigned char>(line[byte]))) return {};

  size_t start = byte;
  while (start > 0 && isIdentCont(static_cast<unsigned char>(line[start - 1]))) --start;
  size_t end = byte;
  while (end < line.size() && isIdentCont(static_cast<unsigned char>(line[end]))) ++end;
  return line.substr(start, end - start);
}

}  // namespace

Json makeResult(int64_t id, Json result) {
  Json out = jobj();
  set(out, "jsonrpc", jstr("2.0"));
  set(out, "id", jnum(static_cast<double>(id)));
  set(out, "result", std::move(result));
  return out;
}

Json makeError(int64_t id, int code, const std::string &message) {
  Json out = jobj();
  set(out, "jsonrpc", jstr("2.0"));
  set(out, "id", jnum(static_cast<double>(id)));
  Json err = jobj();
  set(err, "code", jnum(static_cast<double>(code)));
  set(err, "message", jstr(message));
  set(out, "error", std::move(err));
  return out;
}

std::vector<Diagnostic> Server::analyze(const Document &doc) const {
  std::vector<Diagnostic> out;
  const std::vector<std::string> lines = splitLines(doc.text);
  const std::string name = fileNameOf(doc.uri);

  // 三层各自兜住：`compileFrontend` 里词法/语法/规则任一失败都抛
  // `ThesisError`，拿不到 AST，也就拿不到警告。只报跑得动的那一层
  // （设计稿 §2.3）。
  try {
    const Compiled c = compileFrontend(doc.text, name);
    for (const Warning &w : c.warnings) {
      Diagnostic d;
      d.range.start = toPosition(lines, w.line, w.col);
      d.range.end = d.range.start;
      d.severity = "warning";
      d.message = w.message;
      d.code = codeOf(w.code);
      // Warning 自带结构化修复（3.1）。LSP 的 CodeAction 直接能用，
      // 但 3.3 的验收不含 code action——留在这里是为了不丢数据。
      if (w.fixLine > 0 && w.fixCol > 0) {
        d.code_action_text = w.fixReplacement;
      }
      out.push_back(std::move(d));
    }
  } catch (const ThesisError &e) {
    Diagnostic d;
    d.range.start = toPosition(lines, e.line, e.col);
    d.range.end = d.range.start;
    d.severity = "error";
    d.message = e.message;
    d.code = codeOf(e.code);
    out.push_back(std::move(d));
  } catch (const std::exception &e) {
    // 后端/环境的错（比如 LLVM 缺东西）也算一条诊断——总比让编辑器
    // 一直转圈好。
    Diagnostic d;
    d.range.start = Position{};
    d.range.end = Position{};
    d.severity = "error";
    d.message = e.what();
    out.push_back(std::move(d));
  }
  return out;
}

void Server::refresh(const Document &doc) { published_[doc.uri] = analyze(doc); }

void Server::onDidOpen(const Json &params) {
  Document doc;
  doc.uri = params["textDocument"]["uri"].asString();
  doc.text = params["textDocument"]["text"].asString();
  doc.version = static_cast<int>(params["textDocument"]["version"].asInt());
  docs_[doc.uri] = doc;
  refresh(doc);
}

void Server::onDidChange(const Json &params) {
  const std::string uri = params["textDocument"]["uri"].asString();
  auto it = docs_.find(uri);
  if (it == docs_.end()) return;
  // 全量同步：`contentChanges[0].text` 就是新全文（`range` 字段我们不看）。
  const Json &changes = params["contentChanges"];
  if (changes.isArray() && !changes.items.empty()) {
    it->second.text = changes.items[0]["text"].asString();
  }
  it->second.version += 1;
  refresh(it->second);
}

void Server::onDidClose(const Json &params) {
  const std::string uri = params["textDocument"]["uri"].asString();
  docs_.erase(uri);
  published_.erase(uri);
}

Json Server::onInitialize(const Json & /*params*/) {
  Json cap = jobj();
  // 全量同步：change = 1 表示「我只发全文，不做增量」。
  Json sync = jobj();
  set(sync, "openClose", jbool(true));
  set(sync, "change", jnum(1));
  set(cap, "textDocumentSync", std::move(sync));
  set(cap, "hoverProvider", jbool(true));
  set(cap, "definitionProvider", jbool(true));
  set(cap, "documentFormattingProvider", jbool(true));

  Json info = jobj();
  set(info, "name", jstr("thesis-lsp"));
  set(info, "version", jstr("0.1"));

  Json result = jobj();
  set(result, "capabilities", std::move(cap));
  set(result, "serverInfo", std::move(info));
  return result;
}

Json Server::onHover(const Json &params) {
  const std::string uri = params["textDocument"]["uri"].asString();
  auto it = docs_.find(uri);
  if (it == docs_.end()) return jnull();

  const std::vector<std::string> lines = splitLines(it->second.text);
  const Position pos{static_cast<long>(params["position"]["line"].asInt()),
                     static_cast<long>(params["position"]["character"].asInt())};
  const std::string ident = identAt(lines, pos);
  if (ident.empty()) return jnull();

  Compiled c;
  try {
    c = compileFrontend(it->second.text, fileNameOf(uri));
  } catch (const std::exception &) {
    return jnull();  // 有语法错时悬停是锦上添花，不该和诊断抢
  }
  const std::string body = hoverFor(c.program, ident);
  if (body.empty()) return jnull();

  Json contents = jobj();
  set(contents, "kind", jstr("markdown"));
  set(contents, "value", jstr(body));
  Json result = jobj();
  set(result, "contents", std::move(contents));
  return result;
}

Json Server::onDefinition(const Json &params) {
  const std::string uri = params["textDocument"]["uri"].asString();
  auto it = docs_.find(uri);
  if (it == docs_.end()) return jnull();

  const std::vector<std::string> lines = splitLines(it->second.text);
  const Position pos{static_cast<long>(params["position"]["line"].asInt()),
                     static_cast<long>(params["position"]["character"].asInt())};
  const std::string ident = identAt(lines, pos);
  if (ident.empty()) return jnull();

  Compiled c;
  try {
    c = compileFrontend(it->second.text, fileNameOf(uri));
  } catch (const std::exception &) {
    return jnull();
  }
  const size_t target = declLineFor(c.program, ident);
  if (target == 0) return jnull();

  // 声明行里该名字第一次出现的列（1 起、码点）。
  size_t col = 1;
  if (target <= lines.size()) {
    const size_t at = lines[target - 1].find(ident);
    if (at != std::string::npos) col = at + 1;
  }
  const Position start = toPosition(lines, target, col);
  const Position end = toPosition(lines, target, col + ident.size());

  Json rng = jobj();
  set(rng, "start", jobj());
  set(rng.members["start"], "line", jnum(start.line));
  set(rng.members["start"], "character", jnum(start.character));
  set(rng, "end", jobj());
  set(rng.members["end"], "line", jnum(end.line));
  set(rng.members["end"], "character", jnum(end.character));

  Json loc = jobj();
  set(loc, "uri", jstr(uri));
  set(loc, "range", std::move(rng));

  Json arr = jarr();
  push(arr, std::move(loc));
  return arr;
}

Json Server::onFormatting(const Json &params) {
  const std::string uri = params["textDocument"]["uri"].asString();
  auto it = docs_.find(uri);
  if (it == docs_.end()) return jarr();

  std::string formatted;
  try {
    formatted = formatSource(it->second.text, fileNameOf(uri));
  } catch (const std::exception &) {
    // 源码不合法时 formatter 给不出结果。LSP 允许「这次不格式化」——
    // 返回空数组，比抛错或返回半个结果都好。
    return jarr();
  }
  if (formatted == it->second.text) return jarr();

  const std::vector<std::string> lines = splitLines(it->second.text);
  const long lastLine = static_cast<long>(lines.size()) - 1;
  const long lastChar = lines.empty()
                            ? 0
                            : static_cast<long>(utf16PerChar(lines.back()).size());

  Json rng = jobj();
  set(rng, "start", jobj());
  set(rng.members["start"], "line", jnum(0));
  set(rng.members["start"], "character", jnum(0));
  set(rng, "end", jobj());
  set(rng.members["end"], "line", jnum(static_cast<double>(lastLine)));
  set(rng.members["end"], "character", jnum(static_cast<double>(lastChar)));

  Json edit = jobj();
  set(edit, "range", std::move(rng));
  set(edit, "newText", jstr(formatted));

  Json arr = jarr();
  push(arr, std::move(edit));
  return arr;
}

std::optional<std::string> Server::handle(const Json &msg) {
  if (!msg.isObject()) return std::nullopt;
  const std::string method = msg["method"].asString();
  const bool isRequest = !msg["id"].isNull();
  const int64_t id = msg["id"].asInt();
  const Json &params = msg["params"];

  try {
    if (method == "initialize") return writeJson(makeResult(id, onInitialize(params)));
    if (method == "initialized") {
      initialized_ = true;
      return std::nullopt;
    }
    if (method == "shutdown") return writeJson(makeResult(id, jnull()));
    if (method == "textDocument/didOpen") {
      onDidOpen(params);
      return std::nullopt;
    }
    if (method == "textDocument/didChange") {
      onDidChange(params);
      return std::nullopt;
    }
    if (method == "textDocument/didClose") {
      onDidClose(params);
      return std::nullopt;
    }
    if (method == "textDocument/hover") return writeJson(makeResult(id, onHover(params)));
    if (method == "textDocument/definition") return writeJson(makeResult(id, onDefinition(params)));
    if (method == "textDocument/formatting") return writeJson(makeResult(id, onFormatting(params)));

    // 未知方法：请求必须回应（否则编辑器会一直等），通知就不管。
    if (isRequest) return writeJson(makeError(id, -32601, "不支持的方法: " + method));
    return std::nullopt;
  } catch (const std::exception &e) {
    if (!isRequest) return std::nullopt;
    return writeJson(makeError(id, -32603, std::string("服务器内部错误: ") + e.what()));
  }
}

std::vector<Diagnostic> Server::diagnostics(const std::string &uri) const {
  auto it = published_.find(uri);
  return it == published_.end() ? std::vector<Diagnostic>{} : it->second;
}

}  // namespace lsp
}  // namespace thesis
