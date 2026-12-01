#include "thesis/format.h"
#include "thesis/float.h"
#include "thesis/generics.h"

#include <cstdio>
#include <functional>
#include <vector>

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

std::string describeExpr(const Expr &e, const Variants &variants) {
  // 期望值必须渲染成**运行期打印的形状**，而不能是源码形状。
  //
  // 这里只处理整数常量：`-1` 和 `0 - 1` 都是程序员会写的、意思明确的常量，
  // 但运行期打印的是 `-1`。以前它们被原样拿去比较，于是永远不等 ——
  // 一个纯渲染问题被误读成求值错误。折叠仅限「字面量 + - * 字面量」，
  // 碰到任何变量就返回 `nullopt`，编译器不当解释器。
  const auto constantInt = [](const Expr &x, long long &out) -> bool {
    std::function<bool(const Expr &, long long &)> go = [&](const Expr &node, long long &value) {
      if (node.kind == ExprKind::Int) { value = node.intValue; return true; }
      if (node.kind == ExprKind::Unary && node.text == "-" && node.children.size() == 1) {
        long long inner = 0;
        if (!go(node.childAt(0), inner)) return false;
        value = -inner;
        return true;
      }
      if (node.kind == ExprKind::Binary && node.children.size() == 2 &&
          (node.text == "-" || node.text == "+" || node.text == "*")) {
        long long a = 0, b = 0;
        if (!go(node.childAt(0), a) || !go(node.childAt(1), b)) return false;
        value = node.text == "-" ? a - b : node.text == "+" ? a + b : a * b;
        return true;
      }
      return false;
    };
    return go(x, out);
  };
  {
    long long folded = 0;
    if (constantInt(e, folded)) return std::to_string(folded);
  }
  if (e.hasTy && e.ty.kind == Ty::Option) {
    if (e.resultTag == 2) return "Some(" + describeExpr(e.argAt(0), variants) + ")";
    if (e.resultTag == -2) return "None";
  }
  if (!e.hasTy) {
    if (e.kind == ExprKind::Call) {
      const Expr &callee = e.callee();
      const bool optionPath = callee.kind == ExprKind::Field && callee.childAt(0).text == "Option";
      if (e.argCount() == 1 && ((callee.kind == ExprKind::Ident && callee.text == "Some") ||
          (optionPath && callee.text == "Some")))
        return "Some(" + describeExpr(e.argAt(0), variants) + ")";
      if (e.argCount() == 0 && ((callee.kind == ExprKind::Ident && (callee.text == "None" || callee.text == "none")) ||
          (optionPath && callee.text == "None"))) return "None";
    }
    if ((e.kind == ExprKind::Ident && (e.text == "None" || e.text == "none")) ||
        (e.kind == ExprKind::Field && e.childAt(0).text == "Option" && e.text == "None")) return "None";
  }
  switch (e.kind) {
    case ExprKind::Int:
      return std::to_string(e.intValue);
    case ExprKind::Float:
      return formatFloat(e.floatValue);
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
    case ExprKind::Tuple: {
      std::vector<std::string> parts;
      for (const Expr &item : e.children) parts.push_back(describeExpr(item, variants));
      return "(" + join(parts, ", ") + ")";
    }
    case ExprKind::Call: {
      // Ok / Err:运行时打印的是「标签 + 值」,所以这里保留标签。
      // v0.1 之前这两个标签在机器码里被抹掉了,期望值也跟着抹;
      // 现在 Result 是独立类型(见 INTERPRETER.md §2.4),两边的形状才对得上。
      const Expr *inner = nullptr;
      if (isTagCall(e, inner)) {
        const Expr &callee = e.callee();
        std::string body = inner == nullptr ? std::string() : describeExpr(*inner, variants);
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
    case ExprKind::Float:
      return formatFloatLiteral(e.floatValue);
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
    case ExprKind::Tuple: {
      std::vector<std::string> parts;
      for (const Expr &item : e.children) parts.push_back(formatExpr(item));
      return "(" + join(parts, ", ") + ")";
    }
    case ExprKind::Ident:
      return (e.sourceText.empty() ? e.text : e.sourceText) + formatTypeArguments(e.typeArgs);
    case ExprKind::Unary:
      return "(" + e.text + formatExpr(e.childAt(0)) + ")";
    case ExprKind::Binary:
      return "(" + formatExpr(e.childAt(0)) + " " + e.text + " " + formatExpr(e.childAt(1)) + ")";
    case ExprKind::Call: {
      std::vector<std::string> parts;
      for (size_t i = 1; i < e.children.size(); ++i) {
        const size_t index = i - 1;
        const std::string value = formatExpr(e.argAt(index));
        // 命名实参保留名字：格式化器只动空白与排版，不动语义。
        const bool named = index < e.argNames.size() && !e.argNames[index].empty();
        parts.push_back(named ? e.argNames[index] + ": " + value : value);
      }
      return formatExpr(e.callee()) + "(" + join(parts, ", ") + ")";
    }
    case ExprKind::Field:
      return formatExpr(e.childAt(0)) + "." + e.text + formatTypeArguments(e.typeArgs);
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
      return "for " + e.text + (e.forValueName.empty() ? "" : ", " + e.forValueName) +
             " in " + formatExpr(e.childAt(0)) +
             (e.boolValue ? "" : ".." + formatExpr(e.childAt(1))) + " " + formatExpr(e.loopBody());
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
