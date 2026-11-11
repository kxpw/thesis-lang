// Explicit binary64 conversions and compile-time IEEE operations.
#include "thesis/emit_internal.h"
#include "../../runtime/float_format.h"
#include <cmath>
#include "llvm/ADT/APFloat.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

llvm::Value *Emitter::emitFloatBuiltin(const Expr &e, const std::string &name) {
  auto argument = emitArgument(e.argAt(0));
  if (name == "float_from_int") return builder_.CreateSIToFP(argument.ir, doubleTy_, "int.float");
  if (name == "text_from_float")
    return builder_.CreateCall(mod_.getFunction("thesis_text_from_float"), {argument.ir}, "float.text");
  if (name == "text_to_float") {
    auto *out = createEntryAlloca(doubleTy_, "parse.float");
    builder_.CreateStore(llvm::ConstantFP::get(doubleTy_, 0.0), out);
    auto *success = builder_.CreateCall(mod_.getFunction("thesis_text_parse_float"), {argument.ir, out});
    auto *present = builder_.CreateICmpNE(success, llvm::ConstantInt::get(i64_, 0));
    llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
    result = builder_.CreateInsertValue(result, builder_.CreateZExt(present, i8_), 0);
    return builder_.CreateInsertValue(result, builder_.CreateLoad(doubleTy_, out), 1);
  }
  if (name != "int_from_float") bug("unknown Float builtin " + name);
  // Ordered lower and exclusive upper bounds reject NaN, infinities and every
  // value that would make fptosi poison. The conversion exists only in safe.
  auto *lower = builder_.CreateFCmpOGE(argument.ir, llvm::ConstantFP::get(doubleTy_, -0x1p63));
  auto *upper = builder_.CreateFCmpOLT(argument.ir, llvm::ConstantFP::get(doubleTy_, 0x1p63));
  auto *fn = builder_.GetInsertBlock()->getParent();
  auto *safe = llvm::BasicBlock::Create(ctx_, "float.int.safe", fn);
  auto *invalid = llvm::BasicBlock::Create(ctx_, "float.int.invalid", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "float.int.done", fn);
  builder_.CreateCondBr(builder_.CreateAnd(lower, upper), safe, invalid);
  builder_.SetInsertPoint(safe);
  llvm::Value *some = llvm::Constant::getNullValue(llvmType(e.ty));
  some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0);
  some = builder_.CreateInsertValue(some, builder_.CreateFPToSI(argument.ir, i64_, "float.int"), 1);
  builder_.CreateBr(done);
  builder_.SetInsertPoint(invalid);
  auto *none = llvm::Constant::getNullValue(llvmType(e.ty));
  builder_.CreateBr(done);
  builder_.SetInsertPoint(done);
  auto *result = builder_.CreatePHI(llvmType(e.ty), 2, "checked.int");
  result->addIncoming(some, safe); result->addIncoming(none, invalid);
  return result;
}

llvm::Constant *Emitter::foldFloatBinary(const std::string &op,
    llvm::Constant *left, llvm::Constant *right) {
  auto *a = llvm::dyn_cast<llvm::ConstantFP>(left);
  auto *b = llvm::dyn_cast<llvm::ConstantFP>(right);
  if (!a || !b) return nullptr;
  llvm::APFloat value = a->getValueAPF();
  const auto &other = b->getValueAPF();
  const auto rounding = llvm::APFloat::rmNearestTiesToEven;
  if (op == "+") (void)value.add(other, rounding);
  else if (op == "-") (void)value.subtract(other, rounding);
  else if (op == "*") (void)value.multiply(other, rounding);
  else if (op == "/") (void)value.divide(other, rounding);
  else {
    const auto comparison = value.compare(other);
    bool result;
    if (op == "==") result = comparison == llvm::APFloat::cmpEqual;
    else if (op == "!=") result = comparison != llvm::APFloat::cmpEqual;
    else if (op == "<") result = comparison == llvm::APFloat::cmpLessThan;
    else if (op == "<=") result = comparison == llvm::APFloat::cmpLessThan || comparison == llvm::APFloat::cmpEqual;
    else if (op == ">") result = comparison == llvm::APFloat::cmpGreaterThan;
    else if (op == ">=") result = comparison == llvm::APFloat::cmpGreaterThan || comparison == llvm::APFloat::cmpEqual;
    else return nullptr;
    return llvm::ConstantInt::get(i1_, result);
  }
  return llvm::ConstantFP::get(ctx_, value);
}

llvm::Constant *Emitter::foldFloatCall(const Expr &e, llvm::Constant *argument) {
  const std::string &name = e.callee().text;
  if (name == "float_from_int") {
    auto *integer = llvm::dyn_cast<llvm::ConstantInt>(argument); if (!integer) return nullptr;
    llvm::APFloat value(llvm::APFloat::IEEEdouble());
    (void)value.convertFromAPInt(integer->getValue(), true, llvm::APFloat::rmNearestTiesToEven);
    return llvm::ConstantFP::get(ctx_, value);
  }
  if (name == "text_to_float") {
    for (const auto &entry : stringPool_) {
      if (entry.second != argument) continue;
      double value = 0.0;
      if (!thesis_runtime::parseFloat(entry.first.data(), entry.first.data() + entry.first.size(), value))
        return llvm::Constant::getNullValue(llvmType(e.ty));
      return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(llvmType(e.ty)),
          {llvm::ConstantInt::get(i8_, 1), llvm::ConstantFP::get(doubleTy_, value)});
    }
    return nullptr;
  }
  auto *real = llvm::dyn_cast<llvm::ConstantFP>(argument); if (!real) return nullptr;
  const double value = real->getValueAPF().convertToDouble();
  if (name == "text_from_float") return stringConstant(thesis_runtime::formatFloat(value));
  if (name == "int_from_float") {
    llvm::Constant *result = llvm::Constant::getNullValue(llvmType(e.ty));
    if (std::isfinite(value) && value >= -0x1p63 && value < 0x1p63) {
      result = llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(llvmType(e.ty)),
          {llvm::ConstantInt::get(i8_, 1), llvm::ConstantInt::getSigned(i64_, static_cast<int64_t>(value))});
    }
    return result;
  }
  return nullptr;
}

}  // namespace thesis::emit_detail
