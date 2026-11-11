#include "thesis/emit_internal.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {
llvm::Value *Emitter::emitIterator(const Expr &e, const std::string &name) {
  const Ty &input = e.argAt(0).ty;
  const Ty &element = name == "iter" ? e.ty.fields.at(0) : input.fields.at(0);
  auto *itemTy = element.isUnit() ? i8_ : llvmType(element);
  auto number = [&](uint64_t n) { return llvm::ConstantInt::get(i64_, n); };
  auto source = emitValue(e.argAt(0));
  auto *stateTy = llvm::StructType::get(ctx_, {ptr_, i64_});
  if (name == "iter") {
    EmitValue snapshot;
    if (input.kind == Ty::List) snapshot = source;
    else {
      auto *count = builder_.CreateCall(mod_.getFunction("thesis_collection_size"), {source.ir});
      auto *list = builder_.CreateCall(mod_.getFunction("thesis_list_alloc"),
          {llvm::ConstantInt::get(i32_, listHeapType(element)), count, llvm::ConstantExpr::getSizeOf(itemTy)});
      snapshot = trackOwned(list, Ty::list(element));
      auto *fn = builder_.GetInsertBlock()->getParent(); auto *before = builder_.GetInsertBlock();
      auto *loop = llvm::BasicBlock::Create(ctx_, "snapshot.loop", fn);
      auto *body = llvm::BasicBlock::Create(ctx_, "snapshot.item", fn);
      auto *done = llvm::BasicBlock::Create(ctx_, "snapshot.done", fn);
      builder_.CreateBr(loop); builder_.SetInsertPoint(loop);
      auto *index = builder_.CreatePHI(i64_, 2); index->addIncoming(number(0), before);
      builder_.CreateCondBr(builder_.CreateICmpULT(index, count), body, done); builder_.SetInsertPoint(body);
      auto *at = listAt(list, itemTy, index);
      if (usesBoxedCollection(input)) {
        builder_.CreateCall(mod_.getFunction("thesis_value_collection_at"),
            {source.ir, index, at, llvm::Constant::getNullValue(ptr_)});
        if (needsRc(element)) builder_.CreateCall(valueOwnershipFor(element, true), {at});
      } else {
        llvm::Value *item;
        if (isText(element)) item = builder_.CreateCall(mod_.getFunction("thesis_collection_read_text"),
            {source.ir, number(0), index, llvm::Constant::getNullValue(ptr_), stringConstant("")});
        else { item = builder_.CreateCall(mod_.getFunction("thesis_collection_read_int"),
            {source.ir, number(0), index, llvm::Constant::getNullValue(ptr_), number(0)});
          if (element.kind == Ty::Bool) item = builder_.CreateICmpNE(item, number(0)); }
        builder_.CreateStore(item, at);
      }
      auto *next = builder_.CreateAdd(index, number(1)); setListCount(list, next);
      builder_.CreateBr(loop); index->addIncoming(next, body); builder_.SetInsertPoint(done);
    }
    auto *state = builder_.CreateCall(mod_.getFunction("thesis_alloc"), {llvm::ConstantInt::get(i32_, 3), number(16)});
    builder_.CreateStore(llvm::Constant::getNullValue(stateTy), state);
    auto result = trackOwned(state, e.ty);
    builder_.CreateStore(take(snapshot), builder_.CreateStructGEP(stateTy, state, 0));
    builder_.CreateStore(number(0), builder_.CreateStructGEP(stateTy, state, 1));
    return publish(result);
  }
  auto *list = builder_.CreateLoad(ptr_, builder_.CreateStructGEP(stateTy, source.ir, 0));
  auto *cursorAt = builder_.CreateStructGEP(stateTy, source.ir, 1);
  auto *cursor = builder_.CreateLoad(i64_, cursorAt); auto *count = listCount(list);
  auto *fn = builder_.GetInsertBlock()->getParent();
  if (name == "_iterator_collect") {
    auto *remaining = builder_.CreateSub(count, cursor);
    auto *copy = builder_.CreateCall(mod_.getFunction("thesis_list_alloc"),
        {llvm::ConstantInt::get(i32_, listHeapType(element)), remaining, llvm::ConstantExpr::getSizeOf(itemTy)});
    auto result = trackOwned(copy, e.ty); auto *before = builder_.GetInsertBlock();
    auto *loop = llvm::BasicBlock::Create(ctx_, "collect.loop", fn);
    auto *body = llvm::BasicBlock::Create(ctx_, "collect.item", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "collect.done", fn);
    builder_.CreateBr(loop); builder_.SetInsertPoint(loop);
    auto *index = builder_.CreatePHI(i64_, 2); index->addIncoming(number(0), before);
    builder_.CreateCondBr(builder_.CreateICmpULT(index, remaining), body, done); builder_.SetInsertPoint(body);
    auto *value = builder_.CreateLoad(itemTy, listAt(list, itemTy, builder_.CreateAdd(cursor, index)));
    builder_.CreateStore(copyValue(value, element), listAt(copy, itemTy, index));
    auto *next = builder_.CreateAdd(index, number(1)); setListCount(copy, next);
    builder_.CreateBr(loop); index->addIncoming(next, builder_.GetInsertBlock());
    builder_.SetInsertPoint(done); return publish(result);
  }
  const bool managed = needsRc(e.ty); const TempId result = managed ? createJoinRoot(e.ty) : 0;
  auto *hit = llvm::BasicBlock::Create(ctx_, "next.some", fn);
  auto *miss = llvm::BasicBlock::Create(ctx_, "next.none", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "next.done", fn);
  builder_.CreateCondBr(builder_.CreateICmpULT(cursor, count), hit, miss); builder_.SetInsertPoint(hit);
  auto *item = builder_.CreateLoad(itemTy, listAt(list, itemTy, cursor));
  builder_.CreateStore(builder_.CreateAdd(cursor, number(1)), cursorAt);
  llvm::Value *some = llvm::Constant::getNullValue(llvmType(e.ty));
  some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0);
  if (!element.isUnit()) some = builder_.CreateInsertValue(some, copyValue(item, element), 1);
  if (managed) storeRoot(result, trackOwned(some, e.ty));
  auto *hitEnd = builder_.GetInsertBlock(); builder_.CreateBr(done);
  builder_.SetInsertPoint(miss); auto *none = llvm::Constant::getNullValue(llvmType(e.ty));
  if (managed) storeRoot(result, {none, e.ty, Ownership::Immortal, 0, true});
  auto *missEnd = builder_.GetInsertBlock(); builder_.CreateBr(done); builder_.SetInsertPoint(done);
  if (managed) return publish(loadRoot(result));
  auto *phi = builder_.CreatePHI(llvmType(e.ty), 2); phi->addIncoming(some, hitEnd); phi->addIncoming(none, missEnd); return phi;
}
}  // namespace thesis::emit_detail
