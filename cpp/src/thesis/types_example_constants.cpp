#include "thesis/types_internal.h"
#include "thesis/collections.h"

#include <cstdint>
#include <cstring>
#include <limits>

namespace thesis::types_detail {
namespace {

// This is a finite constant-value grammar, not an interpreter for function bodies.
// Lists/Result/Map/Set need not be representable as LLVM global constants: a test
// driver may materialize these already-known values into fresh owned storage.
struct Value {
  Ty type;
  uint64_t number = 0;
  std::string text;
  std::string variant;
  bool present = false;
  std::vector<Value> parts;
};

bool enumType(const Ty &t) { return t.kind == Ty::Variant || t.kind == Ty::Payload; }

bool equal(const Value &a, const Value &b) {
  if (enumType(a.type) && enumType(b.type)) {
    if (a.type.enumName != b.type.enumName || a.variant != b.variant) return false;
  } else if (a.type.kind != b.type.kind) {
    return false;
  }
  switch (a.type.kind) {
    case Ty::Int: case Ty::Bool: return a.number == b.number;
    case Ty::Text: case Ty::Path: return std::strcmp(a.text.c_str(), b.text.c_str()) == 0;
    case Ty::Unit: return true;
    case Ty::Option: case Ty::Result:
      if (a.present != b.present) return false;
      break;
    case Ty::Collection: {
      if (a.type.enumName != b.type.enumName || a.parts.size() != b.parts.size()) return false;
      const size_t stride = a.type.enumName == "Map" ? 2 : 1;
      for (size_t i = 0; i < a.parts.size(); i += stride) {
        size_t match = b.parts.size();
        for (size_t j = 0; j < b.parts.size(); j += stride)
          if (equal(a.parts[i], b.parts[j])) { match = j; break; }
        if (match == b.parts.size() || (stride == 2 && !equal(a.parts[i + 1], b.parts[match + 1])))
          return false;
      }
      return true;
    }
    default: break;
  }
  if (a.parts.size() != b.parts.size()) return false;
  for (size_t i = 0; i < a.parts.size(); ++i) if (!equal(a.parts[i], b.parts[i])) return false;
  return true;
}

int64_t signedNumber(uint64_t bits) {
  // Avoid implementation-defined unsigned-to-signed conversion for values above MAX.
  return bits <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ?
      static_cast<int64_t>(bits) : -1 - static_cast<int64_t>(~bits);
}

class Constants {
 public:
  explicit Constants(Impl &impl) : impl_(impl) {
    for (const auto &decl : impl.program.decls)
      if (decl.kind == Decl::Const) globals_[decl.co.name] = &decl.co.value;
  }

  void require(const Expr &e) {
    form(e, 0);
    evaluate(e, 0);
  }

 private:
  Impl &impl_;
  size_t steps_ = 0;
  std::map<std::string, const Expr *> globals_;
  std::set<std::string> checked_, activeForm_, activeValue_;
  std::map<std::string, Value> values_;

  void budget(const Expr &e, size_t depth) {
    if (++steps_ > 2000000 || depth > 256)
      throw impl_.err(DiagCode::ResourceLimit, "example 常量表达式超过求值资源上限", e.line);
  }

  [[noreturn]] void fail(const Expr &e, const std::string &reason) {
    throw impl_.err(DiagCode::ExampleNotConstant, "example 的期望值不能在编译期求值：" + reason, e.line)
        .withHint("直接写出有限的期望值；把函数调用、IO、集合读写或迭代计算放到左边");
  }

  bool constructor(const Expr &e) const {
    if (e.kind != ExprKind::Call) return false;
    if (e.ty.kind == Ty::Option && (e.resultTag == 2 || e.resultTag == -2)) return true;
    if (e.ty.kind == Ty::Result && (e.resultTag == 1 || e.resultTag == -1)) return true;
    const Expr &callee = e.callee();
    return enumType(e.ty) && callee.kind == ExprKind::Field &&
        callee.childAt(0).kind == ExprKind::Ident &&
        impl_.variantInfo.count({callee.childAt(0).text, callee.text});
  }

  const CollectionBuiltin *collection(const Expr &e) const {
    if (e.kind != ExprKind::Call || e.callee().kind != ExprKind::Ident ||
        e.ty.kind != Ty::Collection || (e.ty.enumName != "Map" && e.ty.enumName != "Set")) return nullptr;
    const auto *builtin = collectionBuiltin(e.callee().text);
    return builtin && (builtin->action == 'n' || builtin->action == 'e') ? builtin : nullptr;
  }

  void form(const Expr &e, size_t depth) {
    budget(e, depth);
    switch (e.kind) {
      case ExprKind::Int: case ExprKind::Bool: case ExprKind::Text: case ExprKind::Unit: return;
      case ExprKind::Ident: {
        if (e.ty.kind == Ty::Option && e.resultTag == -2) return;
        const auto global = globals_.find(e.text);
        if (global == globals_.end()) fail(e, "不是顶层常量的名字 " + e.text);
        if (activeForm_.count(e.text)) fail(e, "常量引用形成循环 " + e.text);
        if (checked_.insert(e.text).second) {
          activeForm_.insert(e.text);
          form(*global->second, depth + 1);
          activeForm_.erase(e.text);
        }
        return;
      }
      case ExprKind::Field:
        if ((e.ty.kind == Ty::Option && e.resultTag == -2) ||
            (enumType(e.ty) && e.childAt(0).kind == ExprKind::Ident &&
             impl_.variants.contains(e.childAt(0).text, e.text))) return;
        fail(e, "这个字段路径不是枚举常量");
      case ExprKind::Call:
        if (!constructor(e) && !collection(e))
          fail(e, "不执行函数调用 " + (e.callee().sourceText.empty() ? e.callee().text : e.callee().sourceText));
        for (size_t i = 0; i < e.argCount(); ++i) form(e.argAt(i), depth + 1);
        return;
      case ExprKind::List: case ExprKind::Unary: case ExprKind::Binary:
      case ExprKind::Template: case ExprKind::Proj: case ExprKind::When:
        for (const auto &child : e.children) form(child, depth + 1);
        return;
      default:
        fail(e, std::string("不支持的期望表达式 ") + exprKindName(e.kind));
    }
  }

  Value evaluate(const Expr &e, size_t depth) {
    budget(e, depth);
    Value out;
    out.type = e.ty;
    if (e.ty.kind == Ty::Option && (e.resultTag == 2 || e.resultTag == -2)) {
      out.present = e.resultTag == 2;
      if (out.present) out.parts.push_back(evaluate(e.argAt(0), depth + 1));
      return out;
    }
    if (e.ty.kind == Ty::Result && (e.resultTag == 1 || e.resultTag == -1)) {
      out.present = e.resultTag == 1;
      out.parts.push_back(evaluate(e.argAt(0), depth + 1));
      return out;
    }
    switch (e.kind) {
      case ExprKind::Int: out.number = static_cast<uint64_t>(e.intValue); return out;
      case ExprKind::Bool: out.number = e.boolValue ? 1 : 0; return out;
      case ExprKind::Text: out.text = e.text; return out;
      case ExprKind::Unit: return out;
      case ExprKind::Ident: {
        const auto cached = values_.find(e.text);
        if (cached != values_.end()) return cached->second;
        if (!activeValue_.insert(e.text).second) fail(e, "常量引用形成循环 " + e.text);
        const auto global = globals_.find(e.text);
        if (global == globals_.end()) fail(e, "不是顶层常量的名字 " + e.text);
        Value value = evaluate(*global->second, depth + 1);
        activeValue_.erase(e.text);
        values_.emplace(e.text, value);
        return value;
      }
      case ExprKind::Field: out.variant = e.text; return out;
      case ExprKind::List:
        for (const auto &child : e.children) out.parts.push_back(evaluate(child, depth + 1));
        return out;
      case ExprKind::Call: {
        const auto *builtin = collection(e);
        // Even empty's samples are evaluated: they determine the type and must be constant.
        for (size_t i = 0; i < e.argCount(); ++i) out.parts.push_back(evaluate(e.argAt(i), depth + 1));
        if (builtin && builtin->action == 'e') out.parts.clear();
        if (!builtin) out.variant = e.callee().text;
        return out;
      }
      case ExprKind::Proj: {
        Value base = evaluate(e.childAt(0), depth + 1);
        if (e.intValue < 0 || static_cast<size_t>(e.intValue) >= base.parts.size())
          fail(e, "常量字段没有对应的负载");
        return base.parts[static_cast<size_t>(e.intValue)];
      }
      case ExprKind::Unary: {
        const Value value = evaluate(e.childAt(0), depth + 1);
        out.number = e.text == "-" ? uint64_t{0} - value.number : value.number == 0;
        return out;
      }
      case ExprKind::Binary: return binary(e, depth);
      case ExprKind::When:
        for (size_t i = 0; i < e.whenArms.size(); ++i)
          if (e.whenArms[i].isOtherwise || evaluate(e.childAt(i * 2), depth + 1).number)
            return evaluate(e.childAt(i * 2 + 1), depth + 1);
        fail(e, "when 常量没有选中分支");
      case ExprKind::Template: {
        size_t expression = 0;
        bool first = true;
        for (const auto &part : e.parts) {
          const std::string text = part.isExpr ?
              evaluate(e.childAt(expression++), depth + 1).text : part.text;
          out.text = first ? text : std::string(out.text.c_str()) + text.c_str();
          first = false;
        }
        return out;
      }
      default: fail(e, "这个表达式不是受支持的常量");
    }
  }

  Value binary(const Expr &e, size_t depth) {
    Value out;
    out.type = e.ty;
    const Value a = evaluate(e.childAt(0), depth + 1);
    if ((e.text == "and" && !a.number) || (e.text == "or" && a.number)) {
      out.number = a.number != 0;
      return out;
    }
    const Value b = evaluate(e.childAt(1), depth + 1);
    const auto &op = e.text;
    if (op == "and" || op == "or") { out.number = b.number != 0; return out; }
    if (op == "==" || op == "!=") { out.number = equal(a, b) == (op == "=="); return out; }
    if (a.type.kind == Ty::Text || a.type.kind == Ty::Path) {
      if (op == "+") { out.text = std::string(a.text.c_str()) + b.text.c_str(); return out; }
      const int order = std::strcmp(a.text.c_str(), b.text.c_str());
      out.number = op == "<" ? order < 0 : op == "<=" ? order <= 0 : op == ">" ? order > 0 : order >= 0;
      return out;
    }
    if (op == "+") out.number = a.number + b.number;
    else if (op == "-") out.number = a.number - b.number;
    else if (op == "*") out.number = a.number * b.number;
    else {
      const int64_t left = signedNumber(a.number), right = signedNumber(b.number);
      if (op == "/" || op == "%") {
        if (right == 0) fail(e, "常量除以零");
        if (left == std::numeric_limits<int64_t>::min() && right == -1)
          out.number = op == "/" ? a.number : 0;
        else out.number = static_cast<uint64_t>(op == "/" ? left / right : left % right);
      } else if (op == "<") out.number = left < right;
      else if (op == "<=") out.number = left <= right;
      else if (op == ">") out.number = left > right;
      else if (op == ">=") out.number = left >= right;
      else fail(e, "不支持的常量运算 " + op);
    }
    return out;
  }
};

}  // namespace

void requireExampleConstant(Impl &impl, const Expr &expression) {
  Constants(impl).require(expression);
}

}  // namespace thesis::types_detail
