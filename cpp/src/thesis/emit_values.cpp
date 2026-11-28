#include "thesis/emit_internal.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {
llvm::Function *Emitter::valueOwnershipFor(const Ty &type, bool retain) {
  auto &cache = retain ? valueRetains_ : valueReleases_;
  const auto key = valueTypeKey(type); auto found = cache.find(key);
  if (found != cache.end()) return found->second;
  auto *function = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {ptr_}, false),
      llvm::GlobalValue::InternalLinkage, std::string(retain ? "__thesis_value_retain_" : "__thesis_value_release_") +
      std::to_string(cache.size()), mod_); cache[key] = function;
  llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", function));
  if (needsRc(type)) out.CreateCall(valueVisitFor(type),
      {&*function->arg_begin(), rcVisitor(retain), llvm::Constant::getNullValue(ptr_)});
  out.CreateRetVoid(); return function;
}
llvm::GlobalVariable *Emitter::valueDescriptor(const Ty &type, bool hashed) {
  hashed = hashed && valueHashable(type);
  const auto key = valueTypeKey(type) + (hashed ? "#hash" : ""); auto found = valueDescriptors_.find(key);
  if (found != valueDescriptors_.end()) return found->second;
  // Field order is `ThesisValueType` in runtime/value_type.h.
  auto *descriptorTy = llvm::StructType::get(ctx_, {i64_, ptr_, ptr_, ptr_, ptr_, ptr_, ptr_});
  const std::string id = std::to_string(valueDescriptors_.size());
  auto *global = new llvm::GlobalVariable(mod_, descriptorTy, true, llvm::GlobalValue::PrivateLinkage, nullptr,
      "__thesis_value_type_" + id); valueDescriptors_[key] = global;
  auto *valueTy = type.isUnit() ? i8_ : llvmType(type);
  llvm::Constant *equal = llvm::Constant::getNullValue(ptr_);
  llvm::Constant *print = llvm::Constant::getNullValue(ptr_);
  llvm::Constant *hash = llvm::Constant::getNullValue(ptr_);
  if (valueComparable(type)) {
    print = valuePrinterFor(type);
    auto *callback = llvm::Function::Create(llvm::FunctionType::get(i64_, {ptr_, ptr_}, false),
        llvm::GlobalValue::InternalLinkage, "__thesis_value_equal_" + id, mod_);
    llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", callback));
    auto argument = callback->arg_begin(); llvm::Value *left = &*argument++; llvm::Value *right = &*argument;
    auto *same = out.CreateCall(equalityFor(type), {out.CreateLoad(valueTy, left), out.CreateLoad(valueTy, right)});
    out.CreateRet(out.CreateZExt(same, i64_)); equal = callback;
  }
  if (hashed) {
    auto *callback = llvm::Function::Create(llvm::FunctionType::get(i64_, {ptr_}, false),
        llvm::GlobalValue::InternalLinkage, "__thesis_value_hash_" + id, mod_);
    llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", callback));
    out.CreateRet(out.CreateCall(hashFor(type), {out.CreateLoad(valueTy, &*callback->arg_begin())}));
    hash = callback;
  }
  llvm::Constant *retain = llvm::Constant::getNullValue(ptr_), *release = retain, *visit = retain;
  if (needsRc(type)) { retain = valueOwnershipFor(type, true); release = valueOwnershipFor(type, false); visit = valueVisitFor(type); }
  global->setInitializer(llvm::ConstantStruct::get(descriptorTy,
      {llvm::ConstantExpr::getSizeOf(valueTy), equal, retain, release, print, visit, hash}));
  return global;
}
}  // namespace thesis::emit_detail
