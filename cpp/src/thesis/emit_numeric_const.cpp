// ROADMAP 7.4：顶层 `const` 与 example 常量里的 `Decimal` 折叠。
//
// 为什么这里能用「重新算一遍」而不是把结果从推断层带过来：常量求值用的是
// `runtime/numeric_ops.h`，和这里 include 的是**同一个文件**，输入也一样（同一个
// 字面量文本、同一个整数）。所以两边不可能是两个值 —— 这就是「一份实现」的意思。
//
// 覆盖到哪些形状：
//   `decimal_from_text("…")`、`decimal_from_int(n)`、`decimal_unwrap(…)`、
//   `decimal_round(…, k)`，以及包在 `Some(…)` 里的它们（那是 `Option<Decimal>`
//   的常量，`emit.cpp` 的 `constant()` 会先拆 tag 再进来）。
//
// **明确不覆盖**：`Decimal` 之间的四则。它们在 example 的**左边**（函数体里）
// 正常发射，在右边（期望值）需要一条完整的常量表达式求值栈 —— 那属于
// 3.5「example 的形态」那一包，不在这里做。写出来会是一条诊断，而不是崩溃。

#include "thesis/emit_internal.h"

#include "llvm/IR/Constants.h"

#include "../../runtime/numeric_ops.h"

namespace thesis::emit_detail {

std::optional<thesis_runtime::numeric::Int128> Emitter::foldDecimalConstant(const Expr &e) {
  using thesis_runtime::numeric::DecimalValue;
  using thesis_runtime::numeric::Int128;
  if (e.kind != ExprKind::Call) return std::nullopt;
  const Expr &callee = e.callee();
  if (callee.kind != ExprKind::Ident) return std::nullopt;
  const std::string &name = callee.text;

  // 一个实参是编译期已知的 Decimal 字面量？返回它的缩放整数。
  auto argument = [&](size_t index) -> std::optional<Int128> {
    if (index >= e.argCount()) return std::nullopt;
    const Expr &child = e.argAt(index);
    // 文本字面量：`decimal_from_text("…")`
    if (child.kind == ExprKind::Text) {
      DecimalValue parsed;
      if (!thesis_runtime::numeric::decimalParse(
              child.text.data(), child.text.data() + child.text.size(), parsed))
        return std::nullopt;
      return parsed.unscaled;
    }
    // 嵌套的内建调用：递归下去。
    if (child.kind == ExprKind::Call) return foldDecimalConstant(child);
    return std::nullopt;
  };
  // 一个编译期已知的整数（`decimal_from_int` 的实参、`decimal_round` 的位数）。
  auto integer = [&](size_t index) -> std::optional<int64_t> {
    if (index >= e.argCount()) return std::nullopt;
    const Expr &child = e.argAt(index);
    if (child.kind == ExprKind::Int) return child.intValue;
    if (child.kind == ExprKind::Unary && child.text == "-" && child.childAt(0).kind == ExprKind::Int)
      return -child.childAt(0).intValue;
    return std::nullopt;
  };

  if (name == "decimal_from_text" || name == "decimal_unwrap") return argument(0);
  if (name == "decimal_from_int") {
    const auto value = integer(0);
    if (!value) return std::nullopt;
    DecimalValue out;
    if (!thesis_runtime::numeric::decimalFromInt(*value, out)) return std::nullopt;
    return out.unscaled;
  }
  if (name == "decimal_round") {
    const auto value = argument(0);
    const auto places = integer(1);
    if (!value || !places) return std::nullopt;
    DecimalValue source;
    source.unscaled = *value;
    return thesis_runtime::numeric::decimalRound(source, *places).unscaled;
  }
  return std::nullopt;
}

}  // namespace thesis::emit_detail
