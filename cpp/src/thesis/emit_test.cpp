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
  else if (inner.kind == Ty::Unit) builder_.CreateCall(print, {stringConstant("()")});
  else if (inner.kind == Ty::Text || inner.kind == Ty::Path)
    builder_.CreateCall(print, {stringConstant("\"%s\""), payload});
  else if (inner.kind == Ty::Bool)
    builder_.CreateCall(print, {stringConstant("%s"), builder_.CreateSelect(payload, stringConstant("true"), stringConstant("false"))});
  else if (inner.kind == Ty::Int || inner.kind == Ty::Variant || inner.kind == Ty::Payload)
    builder_.CreateCall(print, {stringConstant("%lld"), coerceSlot(payload, inner, Ty(Ty::Int))});
  else throw ThesisError(std::string("不支持打印 ") + what + " " + inner.displayName())
      .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file);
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
  builder_.CreateCall(print, {stringConstant("Ok(")});
  emitTestScalar(builder_.CreateExtractValue(value, 1), *type.ok, "Result payload");
  builder_.CreateCall(print, {stringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(err);
  builder_.CreateCall(print, {stringConstant("Err(")});
  emitTestScalar(builder_.CreateExtractValue(value, 2), *type.err, "Result payload");
  builder_.CreateCall(print, {stringConstant(")")});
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
  builder_.CreateCall(print, {stringConstant("None")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(some);
  builder_.CreateCall(print, {stringConstant("Some(")});
  llvm::Value *payload = builder_.CreateExtractValue(value, 1);
  emitTestScalar(payload, *type.element, "Option payload");
  builder_.CreateCall(print, {stringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(end);
}

void Emitter::emitListTestValue(llvm::Value *list, const Ty &listTy,
                                  const std::string &prefix, bool newline) {
  const Ty elem = (listTy.element && !listTy.elementUnknown) ? *listTy.element : Ty(Ty::Int);
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *printfFn = mod_.getFunction("printf");
  builder_.CreateCall(printfFn, {stringConstant(prefix + "[")});
  llvm::Value *count = builder_.CreateExtractValue(list, 0, "list.print.len");
  llvm::Value *data = builder_.CreateExtractValue(list, 1, "list.print.data");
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
                                           stringConstant(""), stringConstant(", "));
  builder_.CreateCall(printfFn, {stringConstant("%s"), sep});
  if (elem.kind == Ty::Option) {
    emitOptionValue(v, elem);
  } else if (elem.kind == Ty::List) {
    emitListTestValue(v, elem, "", false);
  } else if (elem.kind == Ty::Text || elem.kind == Ty::Path) {
    builder_.CreateCall(printfFn, {stringConstant("\"%s\""), v});
  } else if (elem.kind == Ty::Bool) {
    builder_.CreateCall(printfFn, {stringConstant("%s"), builder_.CreateSelect(v, stringConstant("true"), stringConstant("false"))});
  } else if (elem.kind == Ty::Int || elem.kind == Ty::Variant || elem.kind == Ty::Payload) {
    llvm::Value *n = v;
    if (elem.kind == Ty::Variant || elem.kind == Ty::Payload) n = builder_.CreateExtractValue(v, 0);
    builder_.CreateCall(printfFn, {stringConstant("%lld"), n});
  } else {
    throw ThesisError("不支持打印 List 元素 " + elem.displayName())
        .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file);
  }
  builder_.CreateStore(builder_.CreateAdd(iv, llvm::ConstantInt::get(i64_, 1)), i);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(end);
  builder_.CreateCall(printfFn, {stringConstant(newline ? "]\n" : "]")});
}

void Emitter::emitTestDriver(const std::vector<ExampleSpec> &examples,
                             const std::string &testResultPath) {
  llvm::FunctionType *ft = llvm::FunctionType::get(voidTy_, {}, false);
  llvm::Function *driver =
      llvm::Function::Create(ft, llvm::GlobalValue::InternalLinkage, "__thesis_test", mod_);
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", driver));
  llvm::Value *file = builder_.CreateCall(mod_.getFunction("thesis_test_open"),
      {stringConstant(testResultPath), llvm::ConstantInt::get(i64_, examples.size())}, "test.file");
  for (size_t i = 0; i < examples.size(); ++i) {
    const ExampleSpec &example = examples[i];
    if (!example.call || !example.expected) bug("example缺少call或expected");
    const Expr &call = *example.call;
    const Expr &expected = *example.expected;
    if (!call.hasTy || !expected.hasTy) bug("example未完成类型检查");
    const Ty &type = call.ty;
    llvm::Type *storage = type.isUnit() ? i8_ : llvmType(type);
    auto *actualSlot = createEntryAlloca(storage, "test.actual");
    auto *expectedSlot = createEntryAlloca(storage, "test.expected");
    // Each expression is evaluated once. Expected is a frontend-validated constant
    // expression; both materialized values survive through comparison and printing.
    llvm::Value *actual = emitExpr(call);
    if (type.isUnit()) actual = llvm::ConstantInt::get(i8_, 0);
    if (!actual || actual->getType() != storage) bug("example实际值与返回类型表示不一致");
    builder_.CreateStore(actual, actualSlot);
    llvm::Value *wanted = emitExpr(expected);
    if (type.isUnit()) wanted = llvm::ConstantInt::get(i8_, 0);
    if (!wanted || wanted->getType() != storage) bug("example期望值与返回类型表示不一致");
    builder_.CreateStore(wanted, expectedSlot);
    llvm::Value *same = llvm::ConstantInt::getTrue(ctx_);
    if (!type.isUnit()) same = builder_.CreateCall(equalityFor(type), {actual, wanted}, "test.equal");
    builder_.CreateCall(mod_.getFunction("thesis_test_record"),
        {file, llvm::ConstantInt::get(i64_, i), builder_.CreateZExt(same, i64_),
         valueDescriptor(type), actualSlot, expectedSlot});
  }
  builder_.CreateCall(mod_.getFunction("thesis_test_close"), {file});
  builder_.CreateRetVoid();
}

void Emitter::emitCFunctions() {
  // `@main` 是 C 的入口:用户 `fn main` 叫 `@thesis_main`,这样
  // `thesis run` 出来的 exe 和普通程序一致(退出码 0)。
  llvm::FunctionType *mainTy = llvm::FunctionType::get(i32_, {}, false);
  if (mod_.getFunction("main") != nullptr) return;
  llvm::Function *main = llvm::Function::Create(mainTy, llvm::GlobalValue::ExternalLinkage,
                                                "main", mod_);
  llvm::BasicBlock *entry = llvm::BasicBlock::Create(ctx_, "entry", main);
  llvm::IRBuilderBase::InsertPointGuard guard(builder_);
  builder_.SetInsertPoint(entry);
  llvm::Function *target = mod_.getFunction("__thesis_test");
  if (target == nullptr) {
    const std::string name = program_.entryFunction.empty() ? "main" : program_.entryFunction;
    auto entry = fns_.find(name);
    if (entry != fns_.end()) target = entry->second;
  }
  if (target != nullptr) {
    builder_.CreateCall(target, {});
  }
  builder_.CreateRet(llvm::ConstantInt::get(i32_, 0));
}


}  // namespace thesis::emit_detail
