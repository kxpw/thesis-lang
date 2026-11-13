// Example result printing, test driver and C entry point.
#include "thesis/emit_internal.h"
#include "thesis/generics.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/APInt.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"

#include "thesis/collections.h"
#include "thesis/error.h"

namespace thesis::emit_detail {

/* ==================================================================== */
/* 测试驱动                                                            */
/* ==================================================================== */

void Emitter::emitTestScalar(llvm::Value *payload, const Ty &inner, const char *what) {
  // example 的结果里「一个值」怎么打印。Option、Result、列表互相嵌套时都走这里。
  llvm::Function *print = mod_.getFunction("printf");
  if (inner.kind == Ty::Option) emitOptionValue(payload, inner);
  else if (inner.kind == Ty::Result) emitResultValue(payload, inner);
  else if (inner.kind == Ty::List) emitListTestValue(payload, inner, "", false);
  else if (inner.kind == Ty::Unit) builder_.CreateCall(print, {rawStringConstant("()")});
  else if (inner.kind == Ty::Text || inner.kind == Ty::Path)
    builder_.CreateCall(print, {rawStringConstant("\"%s\""), textData(payload)});
  else if (inner.kind == Ty::Float)
    builder_.CreateCall(print, {rawStringConstant("%.17g"), payload});
  else if (inner.kind == Ty::Bool)
    builder_.CreateCall(print, {rawStringConstant("%s"), builder_.CreateSelect(payload, rawStringConstant("true"), rawStringConstant("false"))});
  else if (inner.kind == Ty::Int || inner.kind == Ty::Variant || inner.kind == Ty::Payload)
    builder_.CreateCall(print, {rawStringConstant("%lld"), coerceSlot(payload, inner, Ty(Ty::Int))});
  else throw ThesisError(std::string("不支持打印 ") + what + " " + inner.displayName())
      .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file).at(currentLine_, 1)
      .withHint("example 的结果只能打印 Int / Bool / Text / Float / Unit 以及它们组成的 Option / Result / List");
}

void Emitter::emitResultValue(llvm::Value *value, const Ty &type) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *print = mod_.getFunction("printf");
  llvm::BasicBlock *ok = llvm::BasicBlock::Create(ctx_, nextLabel("result.ok"), fn);
  llvm::BasicBlock *err = llvm::BasicBlock::Create(ctx_, nextLabel("result.err"), fn);
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("result.print.end"), fn);
  llvm::Value *tag = builder_.CreateExtractValue(value, 0);
  builder_.CreateCondBr(builder_.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), ok, err);
  builder_.SetInsertPoint(ok);
  builder_.CreateCall(print, {rawStringConstant("Ok(")});
  emitTestScalar(builder_.CreateExtractValue(value, 1), *type.ok, "Result 的负载");
  builder_.CreateCall(print, {rawStringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(err);
  builder_.CreateCall(print, {rawStringConstant("Err(")});
  emitTestScalar(builder_.CreateExtractValue(value, 2), *type.err, "Result 的负载");
  builder_.CreateCall(print, {rawStringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(end);
}

void Emitter::emitOptionValue(llvm::Value *value, const Ty &type) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *print = mod_.getFunction("printf");
  llvm::BasicBlock *some = llvm::BasicBlock::Create(ctx_, nextLabel("option.some"), fn);
  llvm::BasicBlock *none = llvm::BasicBlock::Create(ctx_, nextLabel("option.none"), fn);
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("option.print.end"), fn);
  llvm::Value *tag = builder_.CreateExtractValue(value, 0);
  builder_.CreateCondBr(builder_.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), some, none);
  builder_.SetInsertPoint(none);
  builder_.CreateCall(print, {rawStringConstant("None")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(some);
  builder_.CreateCall(print, {rawStringConstant("Some(")});
  llvm::Value *payload = builder_.CreateExtractValue(value, 1);
  emitTestScalar(payload, *type.element, "Option 的负载");
  builder_.CreateCall(print, {rawStringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(end);
}

void Emitter::emitListTestValue(llvm::Value *list, const Ty &listTy,
                                  const std::string &prefix, bool newline) {
  const Ty elem = (listTy.element && !listTy.elementUnknown) ? *listTy.element : Ty(Ty::Int);
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *printfFn = mod_.getFunction("printf");
  builder_.CreateCall(printfFn, {rawStringConstant(prefix + "[")});
  llvm::Value *count = listCount(list);
  llvm::Value *data = listData(list);
  llvm::Value *i = createEntryAlloca(i64_, "list.print.i");
  builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), i);
  llvm::BasicBlock *cond = llvm::BasicBlock::Create(ctx_, nextLabel("list.print.cond"), fn);
  llvm::BasicBlock *body = llvm::BasicBlock::Create(ctx_, nextLabel("list.print.body"), fn);
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("list.print.end"), fn);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(cond);
  llvm::Value *iv = builder_.CreateLoad(i64_, i, "list.print.index");
  builder_.CreateCondBr(builder_.CreateICmpULT(iv, count), body, end);
  builder_.SetInsertPoint(body);
  llvm::Value *at = builder_.CreateGEP(llvmType(elem), data, iv, "list.print.at");
  llvm::Value *v = builder_.CreateLoad(llvmType(elem), at, "list.print.value");
  llvm::Value *sep = builder_.CreateSelect(builder_.CreateICmpEQ(iv, llvm::ConstantInt::get(i64_, 0)),
                                           rawStringConstant(""), rawStringConstant(", "));
  builder_.CreateCall(printfFn, {rawStringConstant("%s"), sep});
  if (elem.kind == Ty::Option) {
    emitOptionValue(v, elem);
  } else if (elem.kind == Ty::List) {
    emitListTestValue(v, elem, "", false);
  } else if (elem.kind == Ty::Text || elem.kind == Ty::Path) {
    builder_.CreateCall(printfFn, {rawStringConstant("\"%s\""), textData(v)});
  } else if (elem.kind == Ty::Float) {
    builder_.CreateCall(printfFn, {rawStringConstant("%.17g"), v});
  } else if (elem.kind == Ty::Bool) {
    builder_.CreateCall(printfFn, {rawStringConstant("%s"), builder_.CreateSelect(v, rawStringConstant("true"), rawStringConstant("false"))});
  } else if (elem.kind == Ty::Int || elem.kind == Ty::Variant || elem.kind == Ty::Payload) {
    llvm::Value *n = v;
    if (elem.kind == Ty::Variant || elem.kind == Ty::Payload) n = builder_.CreateExtractValue(v, 0);
    builder_.CreateCall(printfFn, {rawStringConstant("%lld"), n});
  } else {
    throw ThesisError("不支持打印 List 元素 " + elem.displayName())
        .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file).at(currentLine_, 1)
        .withHint("List 的元素只能是 Int / Bool / Text / Float / Unit 以及它们的 Option / Result 组合");
  }
  builder_.CreateStore(builder_.CreateAdd(iv, llvm::ConstantInt::get(i64_, 1)), i);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(end);
  builder_.CreateCall(printfFn, {rawStringConstant(newline ? "]\n" : "]")});
}

void Emitter::emitTestDriver(const std::vector<ExampleSpec> &examples, const std::string &path) {
  auto *driver = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {}, false),
      llvm::GlobalValue::InternalLinkage, "__thesis_test", mod_);
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", driver));
  beginLifetime();
  auto *writer = builder_.CreateCall(mod_.getFunction(leakCheck_ ? "thesis_test_open_leak" : "thesis_test_open"),
      {rawStringConstant(path), llvm::ConstantInt::get(i64_, examples.size())});
  auto *only = builder_.CreateCall(mod_.getFunction("thesis_test_only"), {});
  for (size_t i = 0; i < examples.size(); ++i) {
    // 只跑某个 example 时（陷阱后逐例重跑），其余 example 整段跳过。
    auto *run = llvm::BasicBlock::Create(ctx_, "example.run", driver);
    auto *next = llvm::BasicBlock::Create(ctx_, "example.next", driver);
    auto *anyAll = builder_.CreateICmpSLT(only, llvm::ConstantInt::get(i64_, 0));
    auto *match = builder_.CreateICmpEQ(only, llvm::ConstantInt::get(i64_, static_cast<long long>(i)));
    builder_.CreateCondBr(builder_.CreateOr(anyAll, match), run, next);
    builder_.SetInsertPoint(run);
    llvm::Value *beforeObjects = nullptr, *beforeBytes = nullptr;
    if (leakCheck_) { builder_.CreateCall(mod_.getFunction("thesis_drain"), {});
      beforeObjects = builder_.CreateCall(mod_.getFunction("thesis_live_objects"), {});
      beforeBytes = builder_.CreateCall(mod_.getFunction("thesis_live_bytes"), {}); }
    beginLifetime();
    const auto &example = examples[i];
    if (!example.call || !example.expected || !example.call->hasTy || !example.expected->hasTy)
      bug("example missing concrete types");
    const Ty &type = example.call->ty; auto *storage = type.isUnit() ? i8_ : llvmType(type);
    auto *actualSlot = createEntryAlloca(storage, "example.actual");
    auto *expectedSlot = createEntryAlloca(storage, "example.expected");
    registerOwnedSlot(actualSlot, type); registerOwnedSlot(expectedSlot, type);
    beginLifetime(true); auto actual = emitValue(*example.call);
    if (type.isUnit()) builder_.CreateStore(llvm::ConstantInt::get(i8_, 0), actualSlot);
    else storeOwned(actualSlot, type, actual);
    endLifetime();
    beginLifetime(true); auto expected = emitValue(*example.expected);
    if (type.isUnit()) builder_.CreateStore(llvm::ConstantInt::get(i8_, 0), expectedSlot);
    else storeOwned(expectedSlot, type, expected);
    endLifetime();
    llvm::Value *same = llvm::ConstantInt::getTrue(ctx_);
    if (!type.isUnit()) same = builder_.CreateCall(equalityFor(type),
        {builder_.CreateLoad(storage, actualSlot), builder_.CreateLoad(storage, expectedSlot)});
    builder_.CreateCall(mod_.getFunction("thesis_test_record"),
        {writer, llvm::ConstantInt::get(i64_, i), builder_.CreateZExt(same, i64_),
         valueDescriptor(type), actualSlot, expectedSlot});
    endLifetime();
    if (leakCheck_) {
      builder_.CreateCall(mod_.getFunction("thesis_drain"), {});
      auto *afterObjects = builder_.CreateCall(mod_.getFunction("thesis_live_objects"), {});
      auto *afterBytes = builder_.CreateCall(mod_.getFunction("thesis_live_bytes"), {});
      builder_.CreateCall(mod_.getFunction("thesis_test_leaks"), {writer, llvm::ConstantInt::get(i64_, i),
          beforeObjects, afterObjects, beforeBytes, afterBytes});
    }
    builder_.CreateBr(next);
    builder_.SetInsertPoint(next);
  }
  builder_.CreateCall(mod_.getFunction("thesis_test_close"), {writer});
  endLifetime(); builder_.CreateRetVoid();
}

void Emitter::emitCFunctions() {
  if (mod_.getFunction("main")) return;
  auto *main = llvm::Function::Create(llvm::FunctionType::get(i32_, {}, false),
      llvm::GlobalValue::ExternalLinkage, "main", mod_);
  llvm::IRBuilderBase::InsertPointGuard insertion(builder_);
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", main));
  if (llvm::Function *stackInit = mod_.getFunction("thesis_stack_init")) {
    auto *marker = builder_.CreateAlloca(i8_, nullptr, "stack.marker");
    builder_.CreateCall(stackInit, {marker});
  }
  auto *target = mod_.getFunction("__thesis_test");
  std::string entry = program_.entryFunction.empty() ? "main" : program_.entryFunction;
  if (!target) { auto found = fns_.find(entry); if (found != fns_.end()) target = found->second; }
  if (target) {
    auto *result = builder_.CreateCall(target, {});
    if (!target->getReturnType()->isVoidTy()) {
      const size_t declaration = functionIndex(entry);
      auto found = typed_.fnRet.find(declaration);
      if (found != typed_.fnRet.end() && needsRc(found->second)) {
        dropValue(result, found->second); builder_.CreateCall(mod_.getFunction("thesis_drain"), {});
      }
    }
  }
  builder_.CreateRet(llvm::ConstantInt::get(i32_, 0));
}

}  // namespace thesis::emit_detail
