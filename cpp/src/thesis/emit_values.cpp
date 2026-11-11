#include "thesis/emit_internal.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {
bool Emitter::usesBoxedCollection(const Ty &type) {
  if (type.kind != Ty::Collection || (type.enumName != "Map" && type.enumName != "Set")) return false;
  for (const Ty &t : type.fields) if (t.kind != Ty::Int && t.kind != Ty::Bool && t.kind != Ty::Text) return true;
  return false;
}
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
llvm::GlobalVariable *Emitter::valueDescriptor(const Ty &type) {
  const auto key = valueTypeKey(type); auto found = valueDescriptors_.find(key);
  if (found != valueDescriptors_.end()) return found->second;
  auto *descriptorTy = llvm::StructType::get(ctx_, {i64_, ptr_, ptr_, ptr_, ptr_, ptr_});
  auto *global = new llvm::GlobalVariable(mod_, descriptorTy, true, llvm::GlobalValue::PrivateLinkage, nullptr,
      "__thesis_value_type_" + std::to_string(valueDescriptors_.size())); valueDescriptors_[key] = global;
  auto *valueTy = type.isUnit() ? i8_ : llvmType(type);
  llvm::Constant *equal = llvm::Constant::getNullValue(ptr_);
  llvm::Constant *print = llvm::Constant::getNullValue(ptr_);
  if (valueComparable(type)) {
    print = valuePrinterFor(type);
    auto *callback = llvm::Function::Create(llvm::FunctionType::get(i64_, {ptr_, ptr_}, false),
        llvm::GlobalValue::InternalLinkage, "__thesis_value_equal_" + std::to_string(valueDescriptors_.size() - 1), mod_);
    llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", callback));
    auto argument = callback->arg_begin(); llvm::Value *left = &*argument++; llvm::Value *right = &*argument;
    auto *same = out.CreateCall(equalityFor(type), {out.CreateLoad(valueTy, left), out.CreateLoad(valueTy, right)});
    out.CreateRet(out.CreateZExt(same, i64_)); equal = callback;
  }
  llvm::Constant *retain = llvm::Constant::getNullValue(ptr_), *release = retain, *visit = retain;
  if (needsRc(type)) { retain = valueOwnershipFor(type, true); release = valueOwnershipFor(type, false); visit = valueVisitFor(type); }
  global->setInitializer(llvm::ConstantStruct::get(descriptorTy,
      {llvm::ConstantExpr::getSizeOf(valueTy), equal, retain, release, print, visit}));
  return global;
}
}  // namespace thesis::emit_detail
