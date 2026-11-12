// All Source Map/Set values use one descriptor-backed, insertion-ordered ABI.
#include "thesis/emit_internal.h"
#include "thesis/collections.h"
#include "llvm/IR/Constants.h"

namespace thesis::emit_detail {
llvm::Value *Emitter::emitBoxedBuiltin(const Expr &e, const std::string &name) {
  const auto *builtin = collectionBuiltin(name); if (!builtin) bug("unknown collection operation");
  const bool creating = builtin->action == 'n' || builtin->action == 'e';
  const Ty &collection = creating ? e.ty : e.argAt(0).ty;
  const bool map = collection.enumName == "Map";
  const Ty &valueType = map ? collection.fields.at(1) : collection.fields.at(0);
  auto number = [&](int64_t n) { return llvm::ConstantInt::get(i64_, n); };
  auto *null = llvm::Constant::getNullValue(ptr_);
  if (creating) {
    std::vector<EmitValue> samples;
    for (size_t i = 0; i < e.argCount(); ++i) samples.push_back(emitArgument(e.argAt(i)));
    llvm::Value *handle = builder_.CreateCall(mod_.getFunction("thesis_collection_new_typed"),
        {collectionDescriptor(collection)}, "collection.new");
    if (builtin->action == 'n' && !samples.empty()) {
      llvm::Value *value = null;
      if (map) value = valueAddress(samples.at(1), "collection.value");
      handle = builder_.CreateCall(mod_.getFunction("thesis_collection_update_take"),
          {handle, number(0), valueAddress(samples.at(0), "collection.key"), value}, "collection.seed");
    }
    return handle;
  }
  // The first argument remains borrowed until every other argument is evaluated.
  // In a direct self-update assignment its local slot can then transfer its owner.
  auto source = emitValue(e.argAt(0));
  auto key = emitArgument(e.argAt(1)); auto *keyAt = valueAddress(key, "collection.key");
  if (builtin->action == 'q') {
    auto *present = builder_.CreateCall(mod_.getFunction("thesis_collection_has"), {source.ir, keyAt});
    return builder_.CreateICmpNE(present, number(0));
  }
  if (builtin->action == 'r') {
    auto fallback = emitArgument(e.argAt(2));
    auto *storage = valueType.isUnit() ? i8_ : llvmType(valueType);
    auto *out = createEntryAlloca(storage, "collection.read");
    auto *present = builder_.CreateCall(mod_.getFunction("thesis_collection_read_copy"), {source.ir, keyAt, out});
    if (valueType.isUnit()) return nullptr;
    const bool managed = needsRc(valueType); const TempId result = managed ? createJoinRoot(valueType) : 0;
    auto *fn = builder_.GetInsertBlock()->getParent();
    auto *hit = llvm::BasicBlock::Create(ctx_, "read.hit", fn);
    auto *miss = llvm::BasicBlock::Create(ctx_, "read.miss", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "read.done", fn);
    builder_.CreateCondBr(builder_.CreateICmpNE(present, number(0)), hit, miss); builder_.SetInsertPoint(hit);
    auto *value = builder_.CreateLoad(storage, out);
    // read_copy deliberately returns borrowed bytes; acquire before source drops.
    if (managed) storeRoot(result, {value, valueType, Ownership::Borrowed, 0, true});
    auto *hitEnd = builder_.GetInsertBlock(); builder_.CreateBr(done); builder_.SetInsertPoint(miss);
    if (managed) storeRoot(result, {fallback.ir, valueType, Ownership::Borrowed, 0, true});
    auto *missEnd = builder_.GetInsertBlock(); builder_.CreateBr(done); builder_.SetInsertPoint(done);
    if (managed) return publish(loadRoot(result));
    auto *phi = builder_.CreatePHI(storage, 2); phi->addIncoming(value, hitEnd); phi->addIncoming(fallback.ir, missEnd); return phi;
  }
  llvm::Value *value = null;
  if (map && builtin->op != 2) value = valueAddress(emitArgument(e.argAt(2)), "collection.value");
  auto *owned = takeUpdateSource(e, source);
  auto *updated = builder_.CreateCall(mod_.getFunction("thesis_collection_update_take"),
      {owned, number(builtin->op), keyAt, value}, "collection.updated");
  noteReleaseEffect();
  return updated;
}
}  // namespace thesis::emit_detail
