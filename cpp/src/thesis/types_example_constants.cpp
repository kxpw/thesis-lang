#include "thesis/types_internal.h"
#include "thesis/collections.h"
#include "thesis/float.h"
#include "thesis/numeric_builtins.h"
#include "../../runtime/int_parse.h"
#include "../../runtime/numeric_ops.h"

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
  double floating = 0.0;
  std::string text;
  std::string variant;
  bool present = false;
  std::vector<Value> parts;
  /// ROADMAP 7.4：`Decimal` 的缩放整数（二补码 128 位，拆成 lo/hi）。
  /// 和运行期 `ThesisDecimal` 的布局一字不差 —— 后端把它直接发成 `{ i64, i64 }`
  /// 常量，不需要转换（见 `emit.cpp` 的 `decimalConstant`）。
  thesis_runtime::numeric::Int128 decimal{};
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
    case Ty::Float: return a.floating == b.floating;
    // ROADMAP 7.4：表示唯一 ⇒ 相等就是比缩放整数。
    case Ty::Decimal: return int128Compare(a.decimal, b.decimal) == 0;
    // `BigInt` 的常量表示是它的**规范化十进制文本**，所以字符串相等就是数值
    // 相等（规范化之后零只有一种写法、没有前导零）。
    case Ty::BigInt: return a.text == b.text;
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
        .withHint("直接写出有限的期望值；把函数调用、IO 或集合读写放到左边");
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

  bool conversion(const Expr &e) const {
    if (e.kind != ExprKind::Call || e.callee().kind != ExprKind::Ident) return false;
    const auto &name = e.callee().text;
    // ROADMAP 7.4：`BigInt` 的构造、打印、比较。算数（`bigint_add` 等）**不**在这里：
    // 它们在编译期的实现需要一份常量大整数，而这一包只保证 BigInt 的**构造和
    // 打印**能在 example 的期望值里折叠 —— BigInt 的算术验收走 example 的左边
    // （函数体），对照参考实现（PHASE-7.4.md 的 ①…③）。
    if (name == "bigint_from_text" || name == "bigint_from_int") return e.argCount() == 1;
    if (name == "text_from_bigint" || name == "bigint_to_int") return e.argCount() == 1;
    if (name == "bigint_unwrap") return e.argCount() == 1;
    if (name == "bigint_compare") return e.argCount() == 2;
    // `Decimal` 的构造与打印（同上）。
    if (name == "decimal_from_text" || name == "decimal_from_int") return e.argCount() == 1;
    if (name == "text_from_decimal" || name == "int_from_decimal") return e.argCount() == 1;
    if (name == "decimal_unwrap") return e.argCount() == 1;
    if (name == "decimal_round") return e.argCount() == 2;
    if (e.argCount() != 1) return false;
    return name == "float_from_int" || name == "int_from_float" ||
        name == "text_from_float" || name == "text_to_float" || name == "text_to_int";
  }

  void form(const Expr &e, size_t depth) {
    budget(e, depth);
    switch (e.kind) {
      case ExprKind::Int: case ExprKind::Float: case ExprKind::Bool: case ExprKind::Text: case ExprKind::Unit: return;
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
        if (!constructor(e) && !collection(e) && !conversion(e))
          fail(e, "不执行函数调用 " + (e.callee().sourceText.empty() ? e.callee().text : e.callee().sourceText));
        for (size_t i = 0; i < e.argCount(); ++i) form(e.argAt(i), depth + 1);
        return;
      case ExprKind::Tuple:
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
      case ExprKind::Float: out.floating = e.floatValue; return out;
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
      case ExprKind::Tuple:
        for (const auto &child : e.children) out.parts.push_back(evaluate(child, depth + 1));
        return out;
      case ExprKind::List:
        for (const auto &child : e.children) out.parts.push_back(evaluate(child, depth + 1));
        return out;
      case ExprKind::Call: {
        if (conversion(e)) {
          const Value input = evaluate(e.argAt(0), depth + 1);
          const auto &name = e.callee().text;
          // `bigint_compare` 有两个实参，单独处理（它在 `conversion` 里登记了）。
          if (name == "bigint_compare") {
            const Value other = evaluate(e.argAt(1), depth + 1);
            thesis_runtime::numeric::BigIntValue left, right;
            thesis_runtime::numeric::bigintParse(input.text.data(),
                input.text.data() + input.text.size(), left);
            thesis_runtime::numeric::bigintParse(other.text.data(),
                other.text.data() + other.text.size(), right);
            out.number = static_cast<uint64_t>(
                thesis_runtime::numeric::bigintCompare(left, right));
            return out;
          }
          // ROADMAP 7.4：`Decimal` 的四个函数。用的是**运行期同一份**算法
          // （`runtime/numeric_ops.h`），所以编译期算出来的值和运行期算出来的
          // 不可能是两个数 —— 这正是「逐位一致」的验收能成立的前提。
          if (name == "decimal_from_text" || name == "decimal_from_int") {
            thesis_runtime::numeric::DecimalValue parsed;
            bool ok;
            if (name == "decimal_from_text") {
              ok = thesis_runtime::numeric::decimalParse(
                  input.text.data(), input.text.data() + input.text.size(), parsed);
            } else {
              ok = thesis_runtime::numeric::decimalFromInt(
                  signedNumber(input.number), parsed);
            }
            out.present = ok;
            if (ok) {
              Value payload;
              payload.type = Ty(Ty::Decimal);
              payload.decimal = parsed.unscaled;
              out.parts.push_back(payload);
            }
            return out;
          }
          if (name == "text_from_decimal") {
            thesis_runtime::numeric::DecimalValue source;
            source.unscaled = input.decimal;
            out.text = thesis_runtime::numeric::decimalFormat(source);
            return out;
          }
          if (name == "int_from_decimal") {
            thesis_runtime::numeric::DecimalValue source;
            source.unscaled = input.decimal;
            int64_t whole = 0;
            out.present = thesis_runtime::numeric::decimalToInt(source, whole);
            if (out.present) {
              Value payload;
              payload.type = Ty(Ty::Int);
              payload.number = static_cast<uint64_t>(whole);
              out.parts.push_back(payload);
            }
            return out;
          }
          if (name == "decimal_round") {
            const Value places = evaluate(e.argAt(1), depth + 1);
            thesis_runtime::numeric::DecimalValue source;
            source.unscaled = input.decimal;
            out.decimal = thesis_runtime::numeric::decimalRound(source, signedNumber(places.number)).unscaled;
            return out;
          }
          if (name == "decimal_unwrap") {
            // `None` 在这里是「这个常量写错了」：运行期是陷阱，编译期是诊断。
            if (!input.present) fail(e, "decimal_unwrap 的实参是 None（文本解析失败了）");
            out.decimal = input.parts.empty() ? thesis_runtime::numeric::Int128{} : input.parts[0].decimal;
            return out;
          }
          // ROADMAP 7.4：`BigInt` 的构造与打印。Text 里存它的十进制写法 ——
          // 常数求值只需要「构造出来、打印回去、比一比」，不需要一份常量大整数
          // 的加法实现（那是函数体里的活）。
          if (name == "bigint_from_text") {
            thesis_runtime::numeric::BigIntValue parsed;
            out.present = thesis_runtime::numeric::bigintParse(
                input.text.data(), input.text.data() + input.text.size(), parsed);
            if (out.present) {
              Value payload;
              payload.type = Ty(Ty::BigInt);
              payload.text = thesis_runtime::numeric::bigintFormat(parsed);
              out.parts.push_back(payload);
            }
            return out;
          }
          if (name == "bigint_from_int") {
            thesis_runtime::numeric::BigIntValue parsed;
            const int64_t value = signedNumber(input.number);
            const std::string text = std::to_string(value);
            out.present = thesis_runtime::numeric::bigintParse(
                text.data(), text.data() + text.size(), parsed);
            if (out.present) {
              Value payload;
              payload.type = Ty(Ty::BigInt);
              payload.text = thesis_runtime::numeric::bigintFormat(parsed);
              out.parts.push_back(payload);
            }
            return out;
          }
          if (name == "text_from_bigint") {
            out.text = input.text;
            return out;
          }
          if (name == "bigint_unwrap") {
            if (!input.present) fail(e, "bigint_unwrap 的实参是 None（文本解析失败了）");
            out.text = input.parts.empty() ? std::string("0") : input.parts[0].text;
            return out;
          }
          if (name == "float_from_int") { out.floating = static_cast<double>(signedNumber(input.number)); return out; }
          if (name == "text_from_float") { out.text = formatFloat(input.floating); return out; }
          Value payload;
          if (name == "int_from_float") {
            payload.type = Ty(Ty::Int);
            out.present = std::isfinite(input.floating) && input.floating >= -9223372036854775808.0 &&
                input.floating < 9223372036854775808.0;
            if (out.present) payload.number = static_cast<uint64_t>(static_cast<int64_t>(input.floating));
          } else if (name == "text_to_int") {
            payload.type = Ty(Ty::Int);
            int64_t parsed = 0;
            out.present = thesis_runtime::parseInt(input.text.data(), input.text.data() + input.text.size(), parsed);
            if (out.present) payload.number = static_cast<uint64_t>(parsed);
          } else {
            payload.type = Ty(Ty::Float);
            out.present = parseFloatText(input.text, payload.floating);
          }
          if (out.present) out.parts.push_back(payload);
          return out;
        }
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
        if (value.type.kind == Ty::Decimal) {
          out.decimal = thesis_runtime::numeric::int128Negate(value.decimal);
          return out;
        }
        if (value.type.kind == Ty::Float) out.floating = -value.floating;
        else out.number = e.text == "-" ? uint64_t{0} - value.number : value.number == 0;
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
    // ROADMAP 7.4：`Decimal` 的四则与比较 —— 走**运行期同一份**算法。
    // 溢出在这里是 `fail`（常量求值不能陷阱整个编译器），而运行期是陷阱；
    // 两者的判据是同一条（`decimalInRange`），所以「能编译」与「能跑」一致。
    if (a.type.kind == Ty::Decimal) {
      thesis_runtime::numeric::DecimalValue left, right, result;
      left.unscaled = a.decimal;
      right.unscaled = b.decimal;
      bool ok = false;
      if (op == "+") ok = thesis_runtime::numeric::decimalAdd(left, right, result);
      else if (op == "-") ok = thesis_runtime::numeric::decimalSub(left, right, result);
      else if (op == "*") ok = thesis_runtime::numeric::decimalMul(left, right, result);
      else if (op == "/") {
        if (right.unscaled.lo == 0 && right.unscaled.hi == 0) fail(e, "常量除以零");
        ok = thesis_runtime::numeric::decimalDiv(left, right, result);
      } else {
        const int order = thesis_runtime::numeric::decimalCompare(left, right);
        out.number = op == "<" ? order < 0 : op == "<=" ? order <= 0 : op == ">" ? order > 0 : order >= 0;
        return out;
      }
      if (!ok) fail(e, "常量 Decimal 运算溢出（结果超出 1e14）");
      out.decimal = result.unscaled;
      return out;
    }
    if (a.type.kind == Ty::Float) {
      if (op == "+") out.floating = a.floating + b.floating;
      else if (op == "-") out.floating = a.floating - b.floating;
      else if (op == "*") out.floating = a.floating * b.floating;
      else if (op == "/") {
        if (b.floating == 0.0) {
          if (a.floating == 0.0 || std::isnan(a.floating)) out.floating = std::numeric_limits<double>::quiet_NaN();
          else out.floating = std::copysign(std::numeric_limits<double>::infinity(),
              std::signbit(a.floating) != std::signbit(b.floating) ? -1.0 : 1.0);
        } else out.floating = a.floating / b.floating;
      } else if (op == "<") out.number = a.floating < b.floating;
      else if (op == "<=") out.number = a.floating <= b.floating;
      else if (op == ">") out.number = a.floating > b.floating;
      else if (op == ">=") out.number = a.floating >= b.floating;
      else fail(e, "不支持的浮点常量运算 " + op);
      return out;
    }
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
