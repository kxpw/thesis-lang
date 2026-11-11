#include "thesis/emit_internal.h"
#include "thesis/collections.h"
#include "llvm/IR/Constants.h"

namespace thesis::emit_detail {
llvm::Value *Emitter::emitBoxedBuiltin(const Expr &e, const std::string &name) {
  const auto *builtin = collectionBuiltin(name); if (!builtin) bug("unknown boxed operation");
  const bool creating = builtin->action == 'n' || builtin->action == 'e';
  const Ty &collection = creating ? e.ty : e.argAt(0).ty;
  const bool map = collection.enumName == "Map";
  const Ty &keyType = collection.fields.at(0); const Ty &valueType = map ? collection.fields.at(1) : keyType;
  auto number = [&](int64_t n) { return llvm::ConstantInt::get(i64_, n); };
  auto *null = llvm::Constant::getNullValue(ptr_);
  auto address = [&](const EmitValue &value) {
    auto *type = value.type.isUnit() ? i8_ : llvmType(value.type);
    auto *slot = createEntryAlloca(type, "collection.argument");
    builder_.CreateStore(value.type.isUnit() ? llvm::ConstantInt::get(i8_, 0) : value.ir, slot); return slot;
  };
  if (creating) {
    std::vector<EmitValue> samples;
    for (size_t i = 0; i < e.argCount(); ++i) samples.push_back(emitArgument(e.argAt(i)));
    llvm::Constant *valueDescriptorOrNull = map ? static_cast<llvm::Constant *>(valueDescriptor(valueType)) : null;
    auto *handle = builder_.CreateCall(mod_.getFunction("thesis_value_collection_new"),
        {number(map ? 0 : 1), valueDescriptor(keyType), valueDescriptorOrNull});
    if (builtin->action == 'n') {
      llvm::Value *value = null; if (map) value = address(samples[1]);
      builder_.CreateCall(mod_.getFunction("thesis_value_collection_write"),
          {handle, number(0), address(samples[0]), value});
    }
    return handle;
  }
  auto handle = emitArgument(e.argAt(0)); auto key = emitArgument(e.argAt(1)); auto *keyAt = address(key);
  if (builtin->action == 'q') {
    auto *present = builder_.CreateCall(mod_.getFunction("thesis_value_collection_contains"), {handle.ir, keyAt});
    return builder_.CreateICmpNE(present, number(0));
  }
  if (builtin->action == 'r') {
    auto fallback = emitArgument(e.argAt(2));
    auto *storage = valueType.isUnit() ? i8_ : llvmType(valueType);
    auto *out = createEntryAlloca(storage, "collection.read");
    auto *present = builder_.CreateCall(mod_.getFunction("thesis_value_collection_read"), {handle.ir, keyAt, out});
    if (valueType.isUnit()) return nullptr;
    const bool managed = needsRc(valueType); const TempId result = managed ? createJoinRoot(valueType) : 0;
    auto *fn = builder_.GetInsertBlock()->getParent();
    auto *hit = llvm::BasicBlock::Create(ctx_, "read.hit", fn);
    auto *miss = llvm::BasicBlock::Create(ctx_, "read.miss", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "read.done", fn);
    builder_.CreateCondBr(builder_.CreateICmpNE(present, number(0)), hit, miss); builder_.SetInsertPoint(hit);
    auto *value = builder_.CreateLoad(storage, out);
    if (managed) storeRoot(result, {value, valueType, Ownership::Borrowed, 0, true});
    auto *hitEnd = builder_.GetInsertBlock(); builder_.CreateBr(done); builder_.SetInsertPoint(miss);
    if (managed) storeRoot(result, {fallback.ir, valueType, Ownership::Borrowed, 0, true});
    auto *missEnd = builder_.GetInsertBlock(); builder_.CreateBr(done); builder_.SetInsertPoint(done);
    if (managed) return publish(loadRoot(result));
    auto *phi = builder_.CreatePHI(storage, 2); phi->addIncoming(value, hitEnd); phi->addIncoming(fallback.ir, missEnd); return phi;
  }
  llvm::Value *value = null; if (map && builtin->op != 2) value = address(emitArgument(e.argAt(2)));
  builder_.CreateCall(mod_.getFunction("thesis_value_collection_write"), {handle.ir, number(builtin->op), keyAt, value});
  noteReleaseEffect(); return nullptr;
}
}  // namespace thesis::emit_detail
