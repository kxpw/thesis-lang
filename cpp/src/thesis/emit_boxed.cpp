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
    if (e.argCount() == 0) return emptyCollection(collection);
    // Preserve argument evaluation order and pin the key if the mapped value
    // might move its owner. The runtime acquires its own references.
    const auto key = map && !e.argAt(1).children.empty() ? emitArgument(e.argAt(0)) : emitValue(e.argAt(0));
    auto *keyAt = valueAddress(key, "collection.key");
    llvm::Value *value = null;
    if (map) value = valueAddress(emitValue(e.argAt(1)), "collection.value");
    return builder_.CreateCall(mod_.getFunction("thesis_collection_singleton_typed"),
        {collectionDescriptor(collection), keyAt, value}, "collection.singleton");
  }
  // The first argument remains borrowed until every other argument is evaluated.
  // In a direct self-update assignment its local slot can then transfer its owner.
  auto source = emitValue(e.argAt(0));
  // 一个被借用的实参要不要先钉住（retain 一份，语句结束再 release）：只有在它
  // 之后还要求值的实参可能把它的所有者交出去时才需要 —— 那只会发生在调用里
  // （最后使用转移，`handOverArgument`）。它后面没有实参，或者后面的实参都是
  // 叶子（名字、字面量，里面不可能有调用）时，这次运行期调用期间它一直有效，
  // 运行期要留下它会自己取一份引用。`map_get(m, name)`、`map_put(m, name, i)`
  // 这类最常见的写法因此不再每次多做一对计数。
  bool laterCalls = false;
  for (size_t i = 2; i < e.argCount(); ++i) laterCalls = laterCalls || !e.argAt(i).children.empty();
  auto key = laterCalls ? emitArgument(e.argAt(1)) : emitValue(e.argAt(1));
  auto *keyAt = valueAddress(key, "collection.key");
  if (builtin->action == 'q') {
    auto *present = builder_.CreateCall(mod_.getFunction("thesis_collection_has"), {source.ir, keyAt});
    return builder_.CreateICmpNE(present, number(0));
  }
  if (builtin->action == 'r') {
    auto *storage = valueType.isUnit() ? i8_ : llvmType(valueType);
    auto *out = createEntryAlloca(storage, "collection.read");
    auto *present = builder_.CreateCall(mod_.getFunction("thesis_collection_read_copy"), {source.ir, keyAt, out});
    const bool managed = needsRc(valueType);
    auto *fn = builder_.GetInsertBlock()->getParent();
    auto *hit = llvm::BasicBlock::Create(ctx_, "read.hit", fn);
    auto *miss = llvm::BasicBlock::Create(ctx_, "read.miss", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "read.done", fn);
    builder_.CreateCondBr(builder_.CreateICmpNE(present, number(0)), hit, miss); builder_.SetInsertPoint(hit);
    llvm::Value *value = builder_.CreateLoad(storage, out);
    // read_copy deliberately returns borrowed bytes; acquire before source drops.
    if (managed) value = copyValue(value, valueType);
    llvm::Value *some = llvm::Constant::getNullValue(llvmType(e.ty));
    some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0);
    some = builder_.CreateInsertValue(some, value, 1);
    auto *hitEnd = builder_.GetInsertBlock(); builder_.CreateBr(done); builder_.SetInsertPoint(miss);
    auto *none = llvm::Constant::getNullValue(llvmType(e.ty));
    auto *missEnd = builder_.GetInsertBlock(); builder_.CreateBr(done); builder_.SetInsertPoint(done);
    auto *phi = builder_.CreatePHI(llvmType(e.ty), 2);
    phi->addIncoming(some, hitEnd); phi->addIncoming(none, missEnd);
    return phi;
  }
  llvm::Value *value = null;
  if (map && builtin->op != 2) value = valueAddress(emitValue(e.argAt(2)), "collection.value");
  auto *owned = takeUpdateSource(e, source);
  auto *updated = builder_.CreateCall(mod_.getFunction("thesis_collection_update_take"),
      {owned, number(builtin->op), keyAt, value}, "collection.updated");
  noteReleaseEffect();
  return updated;
}
}  // namespace thesis::emit_detail
