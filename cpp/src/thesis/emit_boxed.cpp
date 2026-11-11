// Source Map/Set operations for values outside the legacy scalar collection ABI.
#include "thesis/emit_internal.h"

#include "thesis/collections.h"
#include "llvm/IR/Constants.h"

namespace thesis::emit_detail {

llvm::Value *Emitter::emitBoxedBuiltin(const Expr &e, const std::string &name) {
  const CollectionBuiltin *builtin = collectionBuiltin(name);
  if (!builtin) bug("未知boxed集合操作 " + name);
  const bool creating = builtin->action == 'n' || builtin->action == 'e';
  const Ty &collection = creating ? e.ty : e.argAt(0).ty;
  const bool map = collection.enumName == "Map";
  const Ty &keyTy = collection.fields.at(0);
  const Ty &valueTy = map ? collection.fields.at(1) : keyTy;
  auto number = [&](int64_t n) { return llvm::ConstantInt::get(i64_, n); };
  auto addressOf = [&](llvm::Value *value, const Ty &type, const std::string &label) {
    llvm::Type *storage = type.isUnit() ? i8_ : llvmType(type);
    auto *slot = createEntryAlloca(storage, label);
    builder_.CreateStore(type.isUnit() ? llvm::ConstantInt::get(i8_, 0) : value, slot);
    return slot;
  };
  auto null = llvm::Constant::getNullValue(ptr_);
  if (creating) {
    std::vector<llvm::Value *> samples;
    for (size_t i = 0; i < e.argCount(); ++i) samples.push_back(emitExpr(e.argAt(i)));
    llvm::Constant *valueDescriptorOrNull = map ? static_cast<llvm::Constant *>(valueDescriptor(valueTy)) : null;
    auto *handle = builder_.CreateCall(mod_.getFunction("thesis_value_collection_new"),
        {number(map ? 0 : 1), valueDescriptor(keyTy), valueDescriptorOrNull}, "coll.value");
    // Empty evaluates the samples too, but does not insert them.
    if (builtin->action == 'n') {
      auto *key = addressOf(samples[0], keyTy, "coll.key");
      llvm::Value *value = null;
      if (map) value = addressOf(samples[1], valueTy, "coll.value");
      builder_.CreateCall(mod_.getFunction("thesis_value_collection_write"),
          {handle, number(0), key, value});
    }
    return handle;
  }
  llvm::Value *handle = emitExpr(e.argAt(0));
  auto *key = addressOf(emitExpr(e.argAt(1)), keyTy, "coll.key");
  if (builtin->action == 'q') {
    auto *present = builder_.CreateCall(mod_.getFunction("thesis_value_collection_contains"),
        {handle, key}, "coll.contains");
    return builder_.CreateICmpNE(present, number(0));
  }
  if (builtin->action == 'r') {
    // Evaluate fallback exactly once, before lookup. A miss leaves this initialized slot alone.
    auto *value = addressOf(emitExpr(e.argAt(2)), valueTy, "coll.read");
    builder_.CreateCall(mod_.getFunction("thesis_value_collection_read"), {handle, key, value});
    if (valueTy.isUnit()) return nullptr;
    if (valueTy.kind == Ty::Option || valueTy.kind == Ty::Result ||
        valueTy.kind == Ty::Variant || valueTy.kind == Ty::Payload) {
      // Composite copies need their own references: ownValue currently handles only the
      // outer Text/List/collection cases. Their general scope cleanup remains the 1.4 debt.
      builder_.CreateCall(valueOwnershipFor(valueTy, true), {value});
    }
    return builder_.CreateLoad(llvmType(valueTy), value, "coll.read.value");
  }
  llvm::Value *value = nullptr;
  if (map && builtin->op != 2) value = addressOf(emitExpr(e.argAt(2)), valueTy, "coll.value");
  builder_.CreateCall(mod_.getFunction("thesis_value_collection_write"),
      {handle, number(builtin->op), key, value ? value : null});
  return nullptr;
}

}  // namespace thesis::emit_detail
