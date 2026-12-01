#include "thesis/emit_internal.h"
#include "thesis/sized_types.h"

namespace thesis::emit_detail {

/// `Some(载荷)` / `None` 组成 `Option<T>`；`Option` 的运行期形状是
/// `{ i8 标签, T }`（见 `emit_types.cpp` 的 `llvmType`）。
llvm::Value *Emitter::wrapOptionValue(llvm::Value *condition, llvm::Value *payload,
                                      const Ty &resultType, const char *label) {
  llvm::StructType *structure = llvm::cast<llvm::StructType>(llvmType(resultType));
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *someBlock = llvm::BasicBlock::Create(ctx_, std::string(label) + ".some", fn);
  auto *noneBlock = llvm::BasicBlock::Create(ctx_, std::string(label) + ".none", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, std::string(label) + ".done", fn);
  builder_.CreateCondBr(condition, someBlock, noneBlock);
  builder_.SetInsertPoint(someBlock);
  llvm::Value *some = llvm::Constant::getNullValue(structure);
  some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0, "some.tag");
  some = builder_.CreateInsertValue(some, payload, 1, "some.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *someEnd = builder_.GetInsertBlock();
  builder_.SetInsertPoint(noneBlock);
  llvm::Value *none = llvm::Constant::getNullValue(structure);
  none = builder_.CreateInsertValue(none, llvm::ConstantInt::get(i8_, 0), 0, "none.tag");
  builder_.CreateBr(done);
  llvm::BasicBlock *noneEnd = builder_.GetInsertBlock();
  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(structure, 2, label);
  phi->addIncoming(some, someEnd);
  phi->addIncoming(none, noneEnd);
  return phi;
}

llvm::Value *Emitter::emitSizedConversion(const Expr &e, const std::string &name) {
  SizedConversion conversion{nullptr, false};
  if (!sizedConversion(name, conversion)) bug("unknown sized conversion " + name);
  const SizedTypeInfo &info = *conversion.type;
  llvm::Value *argument = emitArgument(e.argAt(0)).ir;
  llvm::Type *narrow = llvmType(Ty::sized(info.name));

  if (conversion.toSized) {
    if (info.floating) {
      // `Float` → `F32`：截断，不检查 —— IEEE 的溢出语义就是 ±inf。
      return ownedResult(builder_.CreateFPTrunc(argument, narrow, "f32.trunc"), e.ty);
    }
    // 整数收窄：先比范围再截断，越界给 `None`（不截断）。
    llvm::Value *inRange = nullptr;
    if (info.bits == 64)
      inRange = info.isSigned ? llvm::ConstantInt::getTrue(ctx_)
                              : builder_.CreateICmpSGE(argument, llvm::ConstantInt::get(i64_, 0), "u64.lo");
    else {
      const int64_t half = static_cast<int64_t>(1) << (info.bits - 1);
      llvm::Value *low = llvm::ConstantInt::get(i64_, info.isSigned ? -half : 0);
      llvm::Value *high = llvm::ConstantInt::get(i64_, info.isSigned ? half - 1 : half * 2 - 1);
      llvm::Value *above = info.isSigned ? builder_.CreateICmpSGE(argument, low, "sized.lo")
                                         : builder_.CreateICmpUGE(argument, low, "sized.lo");
      llvm::Value *below = info.isSigned ? builder_.CreateICmpSLE(argument, high, "sized.hi")
                                         : builder_.CreateICmpULE(argument, high, "sized.hi");
      inRange = builder_.CreateAnd(above, below, "sized.range");
    }
    llvm::Value *truncated = builder_.CreateTrunc(argument, narrow, "sized.trunc");
    if (e.ty.kind != Ty::Option) return ownedResult(truncated, e.ty);
    return ownedResult(wrapOptionValue(inRange, truncated, e.ty, "sized"), e.ty);
  }

  if (info.floating) {
    // `F32` → `Float`：精确扩展。
    return ownedResult(builder_.CreateFPExt(argument, doubleTy_, "f32.ext"), e.ty);
  }
  llvm::Value *wide = info.isSigned ? builder_.CreateSExt(argument, i64_, "sized.sext")
                                    : builder_.CreateZExt(argument, i64_, "sized.zext");
  if (e.ty.kind != Ty::Option) return ownedResult(wide, e.ty);
  // `U64` → `Int`：最高位为 1 时超出 `Int` 的正范围。
  llvm::Value *fits = builder_.CreateICmpSGE(wide, llvm::ConstantInt::get(i64_, 0), "u64.fits");
  return ownedResult(wrapOptionValue(fits, wide, e.ty, "u64"), e.ty);
}

}  // namespace thesis::emit_detail
