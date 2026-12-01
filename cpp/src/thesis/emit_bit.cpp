#include "thesis/emit_internal.h"
#include "thesis/bit_builtins.h"

namespace thesis::emit_detail {

llvm::Value *Emitter::emitBitOp(const Expr &e, const std::string &name) {
  llvm::Value *a = emitArgument(e.argAt(0)).ir;
  if (name == "int_not") return ownedResult(builder_.CreateNot(a, "bit.not"), e.ty);
  llvm::Value *b = emitArgument(e.argAt(1)).ir;
  if (name == "int_and") return ownedResult(builder_.CreateAnd(a, b, "bit.and"), e.ty);
  if (name == "int_or") return ownedResult(builder_.CreateOr(a, b, "bit.or"), e.ty);
  if (name == "int_xor") return ownedResult(builder_.CreateXor(a, b, "bit.xor"), e.ty);
  // 移位：LLVM 的 shl/ashr 在 shift >= 位宽时是**未定义**，所以先夹住。
  // `n < 0` 也一并夹：负的移位数在语言里没有含义，给 0 比给一个随机结果好。
  llvm::Value *n = b;
  const bool left = name == "int_shl";
  llvm::Value *inRange = builder_.CreateAnd(
      builder_.CreateICmpSGE(n, llvm::ConstantInt::get(i64_, 0), "shift.lo"),
      builder_.CreateICmpSLT(n, llvm::ConstantInt::get(i64_, 64), "shift.hi"), "shift.in");
  llvm::Value *clamped = builder_.CreateSelect(inRange, n, llvm::ConstantInt::get(i64_, 63), "shift.n");
  llvm::Value *shifted = left ? builder_.CreateShl(a, clamped, "bit.shl")
                              : builder_.CreateAShr(a, clamped, "bit.shr");
  // 越界时：左移给 0；算术右移给「移光」的结果（a < 0 → -1，否则 0）。
  llvm::Value *exhausted = left
      ? static_cast<llvm::Value *>(llvm::ConstantInt::get(i64_, 0))
      : static_cast<llvm::Value *>(builder_.CreateAShr(a, llvm::ConstantInt::get(i64_, 63), "sign"));
  return ownedResult(builder_.CreateSelect(inRange, shifted, exhausted, "bit.shift"), e.ty);
}

}  // namespace thesis::emit_detail
