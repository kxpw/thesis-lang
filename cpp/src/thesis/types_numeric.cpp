// ROADMAP 7.4 的内建函数签名表：`Decimal` / `BigInt` / `FloatArray`。
//
// 这张表是**一处定义**：名字名单在 `numeric_builtins.h`，签名在这里，文档在
// `cpp/docs/numeric.md`。`tests/numeric.cpp` 会核对三者一致 —— 否则最容易出的
// 错误是「加了一个内建但漏了文档」，而那是这一包唯一会被读的人抓住的错。
//
// 每个函数的形参检查都写在这里，不用「按名字猜」：错一个参数的诊断要指到
// 具体的第几个参数，这只有逐个写才做得到（现有的 `text_*` / `list_*` 内建
// 也是这个形状）。

#include "thesis/numeric_builtins.h"
#include "thesis/types_internal.h"

namespace thesis::types_detail {
namespace {

/// 一个内建的形参表：类型 + 名字（名字只用于诊断文案）。
struct Parameter {
  Ty type;
  const char *role;
};

Ty expect(Impl &impl, Expr &e, const Parameter &parameter, size_t index, const Scope &scope) {
  const Ty actual = implInfer(impl, e.argAt(index), scope, &parameter.type);
  if (!resultCompatible(actual, parameter.type))
    throw impl.err(DiagCode::ArgTypeMismatch,
                   std::string(e.callee().text) + " 的第 " + std::to_string(index + 1) +
                       " 个参数（" + parameter.role + "）需要 " +
                       parameter.type.displayName() + "，给的是 " + actual.displayName(),
                   e.line);
  return actual;
}

}  // namespace

Ty numericBuiltinResult(Impl &impl, Expr &e, const Scope &scope, const std::string &name,
                        size_t argc) {
  auto arity = [&](size_t expected) {
    if (argc != expected)
      throw impl.err(DiagCode::WrongArgCount,
                     name + " 需要 " + std::to_string(expected) + " 个参数，给了 " +
                         std::to_string(argc),
                     e.line);
  };
  auto parameter = [&](Ty type, const char *role) { return Parameter{std::move(type), role}; };
  auto check = [&](std::initializer_list<Parameter> parameters) {
    arity(parameters.size());
    size_t index = 0;
    for (const Parameter &entry : parameters) expect(impl, e, entry, index++, scope);
  };
  const Ty decimal(Ty::Decimal);
  const Ty bigint(Ty::BigInt);
  const Ty floatarray(Ty::FloatArray);
  const Ty text(Ty::Text);
  const Ty integer(Ty::Int);
  const Ty real(Ty::Float);

  /* ---------- Decimal ---------- */
  if (name == "decimal_from_text") {
    check({parameter(text, "十进制文本")});
    return Ty::option(decimal);
  }
  if (name == "decimal_from_int") {
    check({parameter(integer, "整数")});
    return Ty::option(decimal);
  }
  if (name == "text_from_decimal") {
    check({parameter(decimal, "十进制数")});
    return text;
  }
  if (name == "int_from_decimal") {
    check({parameter(decimal, "十进制数")});
    return Ty::option(integer);
  }
  if (name == "decimal_round") {
    check({parameter(decimal, "十进制数"), parameter(integer, "保留的小数位数")});
    return decimal;
  }
  if (name == "decimal_unwrap") {
    // `Option<Decimal>` → `Decimal`，`None` 时是运行期陷阱。
    //
    // **为什么需要它**：`Decimal` 没有字面量（§2.4），所以「一个 Decimal 常量」
    // 只能写成 `decimal_from_text("1.25")`，而它的类型是 `Option<Decimal>`。
    // 没有这个函数的话，每一个拿 Decimal 当输入或期望值的 example 都要套三层
    // `match`；有了它，`example f(decimal_unwrap(decimal_from_text("1.25"))) => …`
    // 是直接的。
    //
    // 它是**编译器内建**而不是用户函数，因为 example 的期望值只折叠内建
    // （1.7 定的规矩）—— 这是整个 Decimal 的验收形状能成立的关键。
    check({parameter(Ty::option(decimal), "构造结果")});
    return decimal;
  }

  /* ---------- BigInt ---------- */
  if (name == "bigint_from_int") {
    check({parameter(integer, "整数")});
    return bigint;
  }
  if (name == "bigint_from_text") {
    check({parameter(text, "十进制文本")});
    return Ty::option(bigint);
  }
  if (name == "text_from_bigint") {
    check({parameter(bigint, "大整数")});
    return text;
  }
  if (name == "bigint_to_int") {
    check({parameter(bigint, "大整数")});
    return Ty::option(integer);
  }
  if (name == "bigint_add" || name == "bigint_sub" || name == "bigint_mul") {
    check({parameter(bigint, "左操作数"), parameter(bigint, "右操作数")});
    return bigint;
  }
  if (name == "bigint_negate") {
    check({parameter(bigint, "大整数")});
    return bigint;
  }
  if (name == "bigint_compare") {
    check({parameter(bigint, "左操作数"), parameter(bigint, "右操作数")});
    return integer;
  }
  if (name == "bigint_unwrap") {
    // `Option<BigInt>` → `BigInt`，理由同 `decimal_unwrap`：`BigInt` 没有字面量，
    // 而 example 的期望值只能折叠内建。
    check({parameter(Ty::option(bigint), "构造结果")});
    return bigint;
  }
  // `bigint_from_text` 的结果是 `Option<BigInt>`（上面），所以 example 的期望值
  // 可以写 `bigint_from_text("…")` 而不用 unwrap；只有「要一个 BigInt 值本身」
  // 的地方才需要它。
  if (name == "bigint_div" || name == "bigint_rem") {
    check({parameter(bigint, "被除数"), parameter(bigint, "除数")});
    // 除零是**值**。错误类型由本包声明（见 examples/numeric.ths 里的
    // `enum BigIntError`），和 `Result` 的其余用法一样：错误类型必须是具名枚举。
    const auto found = impl.enumTypes.find("BigIntError");
    if (found == impl.enumTypes.end())
      throw impl.err(DiagCode::UnknownType, name + " 需要先声明 enum BigIntError", e.line,
                     "声明 " + std::string("enum BigIntError") +
                         "，至少含 DivideByZero 变体：除零是值，不是一个陷阱");
    return Ty::result(bigint, found->second);
  }

  /* ---------- FloatArray ---------- */
  if (name == "floatarray_new") {
    check({parameter(integer, "元素个数"), parameter(real, "初值")});
    return floatarray;
  }
  if (name == "floatarray_from_list") {
    check({parameter(Ty::list(real), "浮点列表")});
    return floatarray;
  }
  if (name == "floatarray_to_list") {
    check({parameter(floatarray, "数值数组")});
    return Ty::list(real);
  }
  if (name == "floatarray_get") {
    check({parameter(floatarray, "数值数组"), parameter(integer, "下标")});
    return Ty::option(real);
  }
  if (name == "floatarray_set") {
    check({parameter(floatarray, "数值数组"), parameter(integer, "下标"), parameter(real, "新值")});
    return floatarray;
  }
  if (name == "floatarray_slice") {
    check({parameter(floatarray, "数值数组"), parameter(integer, "起点"), parameter(integer, "终点")});
    return floatarray;
  }
  if (name == "floatarray_sum" || name == "floatarray_mean") {
    check({parameter(floatarray, "数值数组")});
    return real;
  }
  if (name == "floatarray_bytes_view") {
    check({parameter(floatarray, "数值数组")});
    return Ty(Ty::Bytes);
  }

  // 浮点数学：一元一组，`pow` 是唯一的二元。
  static const char *const unaryMath[] = {
      "float_sqrt", "float_sin", "float_cos", "float_tan", "float_log",
      "float_exp", "float_floor", "float_ceil", "float_round", "float_abs"};
  bool unary = false;
  for (const char *candidate : unaryMath)
    if (name == candidate) unary = true;
  if (unary) {
    check({parameter(real, "数值")});
    return real;
  }
  if (name == "float_pow") {
    check({parameter(real, "底数"), parameter(real, "指数")});
    return real;
  }

  throw impl.err(DiagCode::UnknownType, "没有登记的数值内建 " + name, e.line);
}

}  // namespace thesis::types_detail
