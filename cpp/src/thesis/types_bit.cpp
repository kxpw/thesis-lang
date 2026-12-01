#include "thesis/bit_builtins.h"
#include "thesis/types_internal.h"

namespace thesis::types_detail {

Ty inferBitBuiltin(Impl &impl, Expr &e, const Scope &scope, const std::string &name) {
  const size_t want = isUnaryBitBuiltin(name) ? 1 : 2;
  if (e.argCount() != want)
    throw impl.err(DiagCode::WrongArgCount,
                   name + " 需要 " + std::to_string(want) + " 个参数，给了 " +
                       std::to_string(e.argCount()) + " 个",
                   e.line)
        .withHint(isUnaryBitBuiltin(name) ? "int_not(a)"
                                          : "int_and(a, b) / int_or(a, b) / int_xor(a, b) / "
                                            "int_shl(a, n) / int_shr(a, n)");
  const Ty integer(Ty::Int);
  for (size_t i = 0; i < e.argCount(); ++i)
    if (implInfer(impl, e.argAt(i), scope, &integer).kind != Ty::Int)
      throw impl.err(DiagCode::ArgTypeMismatch,
                     name + " 的第 " + std::to_string(i + 1) + " 个参数需要 Int", e.line)
          .withHint("位运算只对整数的二补码表示有定义；Float / Text 没有位");
  return Ty(Ty::Int);
}

}  // namespace thesis::types_detail
