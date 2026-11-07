#include "thesis/format.h"

#include <cstdio>
#include <vector>

#include "thesis/parser.h"
#include "thesis/types.h"
#include "thesis/utf8.h"

namespace thesis {

namespace {

std::string join(const std::vector<std::string> &parts, const char *sep) {
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out += sep;
    out += parts[i];
  }
  return out;
}

/// `Ok(...)` / `Err(...)` 这种调用:被调用者是这两个名字之一。
bool isTagCall(const Expr &e, const Expr *&inner) {
  if (e.kind != ExprKind::Call) return false;
  const Expr &callee = e.callee();
  if (callee.kind != ExprKind::Ident || (callee.text != "Ok" && callee.text != "Err")) return false;
  inner = e.argCount() > 0 ? &e.argAt(0) : nullptr;
  return true;
}

}  // namespace

std::string formatSource(const std::string &source, const std::string &file) {
  Source src(file, splitLines(source));
  const std::vector<Token> tokens = tokenize(source, src);
  Parser(tokens, src).parseProgram();

  std::vector<size_t> indent(src.lines.size(), 0);
  std::vector<bool> code(src.lines.size(), false), literal(src.lines.size(), false),
      keepTail(src.lines.size(), false);
  size_t level = 0, parens = 0, templates = 0;
  for (const Token &t : tokens) {
    if (t.kind == TokenKind::Indent) { ++level; continue; }
    if (t.kind == TokenKind::Dedent) { --level; continue; }
    if (t.kind == TokenKind::Newline || t.kind == TokenKind::Eof) continue;
    const size_t row = t.line - 1;
    if (!code[row]) {
      code[row] = true;
      indent[row] = 2 * (level + (parens > 0 ? 1 : 0));
      if (parens > 0 && (t.isOp(")") || t.isOp("]"))) indent[row] = 2 * level;
    }
    // 插值里的 token 位置不代表外层括号，整段原文保持不变。
    if (t.kind == TokenKind::StrStart) { ++templates; continue; }
    if (t.kind == TokenKind::StrEnd) { --templates; continue; }
    if (templates > 0) continue;
    if (t.isOp("(") || t.isOp("[")) ++parens;
    else if ((t.isOp(")") || t.isOp("]")) && parens > 0) --parens;
    if (t.kind == TokenKind::Str) {
      const Chars chars = decode(src.lines[row]);
      const size_t col = t.col - 1;
      if (col + 2 < chars.size() && chars[col] == '"' && chars[col + 1] == '"' && chars[col + 2] == '"') {
        bool closed = false;
        for (size_t line = row; line < src.lines.size() && !closed; ++line) {
          const Chars part = decode(src.lines[line]);
          if (line != row) { literal[line] = true; keepTail[row] = true; }
          for (size_t k = line == row ? col + 3 : 0; k + 2 < part.size(); ++k) {
            if (part[k] == '"' && part[k + 1] == '"' && part[k + 2] == '"') { closed = true; break; }
          }
        }
      }
    }
  }
  std::string out;
  size_t lastIndent = 0;
  for (size_t row = 0; row < src.lines.size(); ++row) {
    const std::string &line = src.lines[row];
    if (row + 1 == src.lines.size() && line.empty()) break;
    if (literal[row]) {
      out += line;
    } else {
      const size_t first = line.find_first_not_of(" \t\r");
      if (first != std::string::npos) {
        if (code[row]) lastIndent = indent[row];
        // 注释没有缩进 token；沿用原位置，避免把说明挪进别的块。
        out += code[row] ? std::string(lastIndent, ' ') : line.substr(0, first);
        const size_t end = keepTail[row] ? line.size() : line.find_last_not_of(" \t\r") + 1;
        out += line.substr(first, end - first);
      }
    }
    out += '\n';
  }
  // ponytail: 第一阶段只规范空白；表达式间距以后复用 token 区间扩展。
  parse(out, file);
  return out;
}

std::string describeExpr(const Expr &e, const Variants &variants) {
  switch (e.kind) {
    case ExprKind::Int:
      return std::to_string(e.intValue);
    case ExprKind::Text:
      return jsonQuote(e.text);
    case ExprKind::Bool:
      return e.boolValue ? "true" : "false";
    case ExprKind::Unit:
      return "()";
    case ExprKind::List: {
      std::vector<std::string> parts;
      for (const Expr &item : e.children) parts.push_back(describeExpr(item, variants));
      return "[" + join(parts, ", ") + "]";
    }
    case ExprKind::Call: {
      // Ok / Err:运行时打印的是「标签 + 值」,所以这里保留标签。
      // v0.1 之前这两个标签在机器码里被抹掉了,期望值也跟着抹;
      // 现在 Result 是独立类型(见 INTERPRETER.md §2.4),两边的形状才对得上。
      const Expr *inner = nullptr;
      if (isTagCall(e, inner)) {
        const Expr &callee = e.callee();
        std::string body = inner == nullptr ? std::string() : describeExpr(*inner, variants);
        // 只有 Result<A, B> 真有 tag 时才打印标签;两分支同表示时值本身就是结果。
        if (e.hasTy && e.ty.kind == Ty::Result && e.ty.resultRep() == Ty::SAME) return body;
        // 没有类型信息时(`ast` / `tokens` 那条路径)按被包裹表达式的形状猜:
        // 枚举变体在机器码里就是编号,所以这里也写编号 —— 和运行期打印对齐。
        if (!e.hasTy && inner != nullptr && inner->kind == ExprKind::Field) {
          return callee.text + "(" + describeExpr(*inner, variants) + ")";
        }
        return callee.text + "(" + body + ")";
      }
      break;
    }
    case ExprKind::Field: {
      // 枚举变体:运行期只有编号,所以这里也输出编号
      const Expr &target = e.childAt(0);
      if (target.kind != ExprKind::Ident) return formatExpr(e);
      std::optional<long long> n = variants.indexOf(target.text, e.text);
      if (n.has_value()) return std::to_string(*n);
      return target.text + "." + e.text;
    }
    default:
      break;
  }
  return formatExpr(e);
}

std::string formatExpr(const Expr &e) {
  switch (e.kind) {
    case ExprKind::Int:
      return std::to_string(e.intValue);
    case ExprKind::Text:
      return quote(e.text);
    case ExprKind::Bool:
      return e.boolValue ? "true" : "false";
    case ExprKind::Unit:
      return "unit";
    case ExprKind::List: {
      std::vector<std::string> parts;
      for (const Expr &item : e.children) parts.push_back(formatExpr(item));
      return "[" + join(parts, ", ") + "]";
    }
    case ExprKind::Ident:
      return e.text;
    case ExprKind::Unary:
      return "(" + e.text + formatExpr(e.childAt(0)) + ")";
    case ExprKind::Binary:
      return "(" + formatExpr(e.childAt(0)) + " " + e.text + " " + formatExpr(e.childAt(1)) + ")";
    case ExprKind::Call: {
      std::vector<std::string> parts;
      for (size_t i = 1; i < e.children.size(); ++i) parts.push_back(formatExpr(e.argAt(i - 1)));
      return formatExpr(e.callee()) + "(" + join(parts, ", ") + ")";
    }
    case ExprKind::Field:
      return formatExpr(e.childAt(0)) + "." + e.text;
    case ExprKind::Proj:
      return formatExpr(e.childAt(0)) + "." + e.text;
    case ExprKind::Template: {
      // 源码形状:把插值段还原回 `{…}`。文本段按源码转义规则包引号。
      std::string out = "\"";
      size_t exprIdx = 0;
      for (const TemplatePart &p : e.parts) {
        if (p.isExpr) {
          out += "{" + formatExpr(e.childAt(exprIdx++)) + "}";
        } else {
          // 转义规则和 `quote` 一致,但要逐段套 —— 所以这里手动拼,
          // 不能对整个字符串再包一层引号。
          for (uint32_t cp : decode(p.text)) {
            switch (cp) {
              case '"': out += "\\\""; break;
              case '\\': out += "\\\\"; break;
              case '\n': out += "\\n"; break;
              case '\t': out += "\\t"; break;
              case '{': out += "\\{"; break;
              case '}': out += "\\}"; break;
              default: out += encode(cp);
            }
          }
        }
      }
      out += "\"";
      return out;
    }
    case ExprKind::When: {
      std::string out;
      for (size_t i = 0; i < e.whenArms.size(); ++i) {
        const Expr::WhenArm &arm = e.whenArms[i];
        if (i != 0) out += " ";
        if (arm.isOtherwise) {
          out += "otherwise → ";
        } else {
          out += "when " + formatExpr(e.childAt(2 * i)) + " → ";
        }
        out += formatExpr(e.childAt(2 * i + 1));
      }
      return out;
    }
    case ExprKind::Match: {
      std::string out = "match " + formatExpr(e.childAt(0)) + " { ";
      for (size_t i = 0; i < e.matchArms.size(); ++i) {
        const MatchArm &arm = e.matchArms[i];
        if (i != 0) out += "; ";
        if (arm.isOtherwise) {
          out += "otherwise";
        } else {
          out += arm.enumName + "." + arm.variant;
          if (!arm.binders.empty()) {
            out += "(" + join(arm.binders, ", ") + ")";
          }
        }
        out += " → " + formatExpr(e.childAt(1 + i));
      }
      return out + " }";
    }
    case ExprKind::While:
      return "while " + formatExpr(e.childAt(0)) + " " + formatExpr(e.loopBody());
    case ExprKind::For:
      return "for " + e.text + " in " + formatExpr(e.childAt(0)) + ".." +
             formatExpr(e.childAt(1)) + " " + formatExpr(e.loopBody());
    case ExprKind::Break:
      return "break";
    case ExprKind::Continue:
      return "continue";
    case ExprKind::Block: {
      // 块在源码里是一层缩进,这里用 `{ … }` 把这一层画出来 —— 它是给
      // `thesis ast` 和诊断用的形状,不是可以直接粘回源码的文本。
      std::vector<std::string> parts;
      for (const Expr &item : e.children) parts.push_back(formatExpr(item));
      return "{ " + join(parts, "; ") + " }";
    }
    case ExprKind::Bind:
      // 体里的绑定保留关键字:`let` 和 `const` 的意图不同,抹平了就读不出来。
      return std::string(e.boolValue ? "const " : "let ") + e.text + " = " +
             formatExpr(e.childAt(0));
  }
  return "unit";
}

std::string quote(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 2);
  out += '"';
  for (uint32_t cp : decode(s)) {
    switch (cp) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\t': out += "\\t"; break;
      default: out += encode(cp);
    }
  }
  out += '"';
  return out;
}

std::string jsonQuote(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 2);
  out += '"';
  for (uint32_t cp : decode(s)) {
    switch (cp) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case 0x08: out += "\\b"; break;
      case 0x0C: out += "\\f"; break;
      default:
        if (cp < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", cp);
          out += buf;
        } else {
          out += encode(cp);
        }
    }
  }
  out += '"';
  return out;
}

}  // namespace thesis
