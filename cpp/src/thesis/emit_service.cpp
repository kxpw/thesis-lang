#include "thesis/emit_internal.h"
#include "thesis/service_builtins.h"

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {
llvm::Value *Emitter::emitServiceBuiltin(const Expr &e, const std::string &name) {
  std::vector<llvm::Value *> arguments;
  std::vector<llvm::Type *> types;
  for (size_t i = 0; i < e.argCount(); ++i) {
    arguments.push_back(emitArgument(e.argAt(i)).ir);
    types.push_back(arguments.back()->getType());
  }
  auto *errorSlot = createEntryAlloca(i64_, "service.error");
  builder_.CreateStore(llvm::ConstantInt::get(i64_, -1), errorSlot);
  arguments.push_back(errorSlot);
  types.push_back(ptr_);
  const bool boolean = e.ty.ok->kind == Ty::Bool;
  auto *raw = builder_.CreateCall(runtimeFn("thesis_" + name + "_raw",
      llvm::FunctionType::get(boolean ? i64_ : ptr_, types, false)), arguments, "service.payload");
  llvm::Value *payload = boolean ? builder_.CreateICmpEQ(raw, llvm::ConstantInt::get(i64_, 1)) : raw;
  auto *code = builder_.CreateLoad(i64_, errorSlot, "service.code");
  auto *fn = builder_.GetInsertBlock()->getParent();
  auto *okBlock = llvm::BasicBlock::Create(ctx_, "service.ok", fn);
  auto *errBlock = llvm::BasicBlock::Create(ctx_, "service.err", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "service.done", fn);
  builder_.CreateCondBr(builder_.CreateICmpEQ(code, llvm::ConstantInt::get(i64_, -1)), okBlock, errBlock);
  auto *type = resultStruct(e.ty);
  builder_.SetInsertPoint(okBlock);
  llvm::Value *ok = llvm::Constant::getNullValue(type);
  ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0);
  ok = builder_.CreateInsertValue(ok, payload, 1);
  builder_.CreateBr(done);
  auto *okEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(errBlock);
  const auto &errorName = e.ty.err->enumName;
  const auto &layout = layoutOf(errorName);
  const auto &names = name.rfind("crypto_", 0) == 0 ? cryptoErrorNames() : compressionErrorNames();
  llvm::Value *tag = llvm::ConstantInt::get(i64_, layout.tags.at(names[0]));
  for (size_t i = 1; i < names.size(); ++i)
    tag = builder_.CreateSelect(builder_.CreateICmpEQ(code, llvm::ConstantInt::get(i64_, i)),
        llvm::ConstantInt::get(i64_, layout.tags.at(names[i])), tag);
  llvm::Value *slot = llvm::Constant::getNullValue(slotType(errorName));
  slot = builder_.CreateInsertValue(slot, tag, 0);
  llvm::Value *variant = llvm::Constant::getNullValue(layout.type);
  variant = builder_.CreateInsertValue(variant, tag, 0);
  variant = builder_.CreateInsertValue(variant, slot, 1);
  llvm::Value *err = llvm::Constant::getNullValue(type);
  err = builder_.CreateInsertValue(err, llvm::ConstantInt::get(i8_, 0), 0);
  err = builder_.CreateInsertValue(err, variant, 2);
  builder_.CreateBr(done);
  auto *errEnd = builder_.GetInsertBlock();
  builder_.SetInsertPoint(done);
  auto *result = builder_.CreatePHI(type, 2, "service.result");
  result->addIncoming(ok, okEnd);
  result->addIncoming(err, errEnd);
  return ownedResult(result, e.ty);
}
} // namespace thesis::emit_detail
