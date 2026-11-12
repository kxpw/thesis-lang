// Shared descriptor-backed collection ABI and explicit self-update owner transfer.
#include "thesis/emit_internal.h"
#include "thesis/collections.h"
#include "llvm/IR/Constants.h"

namespace thesis::emit_detail {

bool Emitter::isCollectionUpdate(const Expr &e) {
  if (e.kind != ExprKind::Call || e.callee().kind != ExprKind::Ident) return false;
  const auto &name = e.callee().text;
  if (name == "list_append" || name == "list_set") return true;
  const auto *builtin = collectionBuiltin(name);
  return builtin && builtin->action == 'w';
}

llvm::AllocaInst *Emitter::valueAddress(const EmitValue &value, const std::string &name) {
  auto *storage = value.type.isUnit() ? i8_ : llvmType(value.type);
  auto *slot = createEntryAlloca(storage, name);
  builder_.CreateStore(value.type.isUnit() ? llvm::ConstantInt::get(i8_, 0) : value.ir, slot);
  return slot;
}

llvm::GlobalVariable *Emitter::collectionDescriptor(const Ty &type) {
  if (type.kind != Ty::Collection || (type.enumName != "Map" && type.enumName != "Set"))
    bug("collection descriptor requested for unsupported source type");
  const auto key = valueTypeKey(type);
  auto found = collectionDescriptors_.find(key);
  if (found != collectionDescriptors_.end()) return found->second;
  auto *descriptorTy = llvm::StructType::get(ctx_, {i32_, ptr_, ptr_, i64_});
  auto *descriptor = new llvm::GlobalVariable(mod_, descriptorTy, true,
      llvm::GlobalValue::PrivateLinkage, nullptr,
      "__thesis_collection_type_" + std::to_string(collectionDescriptors_.size()));
  collectionDescriptors_[key] = descriptor;
  const bool map = type.enumName == "Map";
  llvm::Constant *value = llvm::Constant::getNullValue(ptr_);
  if (map) value = valueDescriptor(type.fields.at(1));
  descriptor->setInitializer(llvm::ConstantStruct::get(descriptorTy,
      {llvm::ConstantInt::get(i32_, 2), valueDescriptor(type.fields.at(0)), value,
       llvm::ConstantInt::get(i64_, map ? 0 : 1)}));
  return descriptor;
}

llvm::Value *Emitter::takeUpdateSource(const Expr &call, const EmitValue &source) {
  if (assignmentTransfer_.update == &call) {
    const auto transfer = assignmentTransfer_;
    // All remaining arguments have already been evaluated and pinned. The local
    // binding temporarily relinquishes its owner; storeOwned reactivates it.
    builder_.CreateStore(llvm::Constant::getNullValue(ptr_), transfer.slot);
    builder_.CreateStore(llvm::ConstantInt::getFalse(ctx_), roots_.at(transfer.root).active);
    assignmentTransfer_ = {};
    return source.ir;
  }
  // Ordinary pure calls preserve borrowed arguments, while owned temporaries move.
  return take(source);
}

}  // namespace thesis::emit_detail
