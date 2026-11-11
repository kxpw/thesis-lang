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

void Emitter::emitTestDriver(const std::vector<const Expr *> &calls) {
  // `thesis test` 不能逐条求值 —— 程序只能整体编译、整体运行一次。
  // 做法是往同一个 Module 里多发一个驱动:每条 example 生成
  // 「调那个函数 → printf "<下标>\t<格式串>\n"」。
  llvm::FunctionType *ft = llvm::FunctionType::get(voidTy_, {}, false);
  llvm::Function *driver =
      llvm::Function::Create(ft, llvm::GlobalValue::InternalLinkage, "__thesis_test", mod_);
  llvm::BasicBlock *entry = llvm::BasicBlock::Create(ctx_, "entry", driver);
  builder_.SetInsertPoint(entry);
  llvm::Function *printfFn = mod_.getFunction("printf");
  for (size_t i = 0; i < calls.size(); ++i) {
    const Expr &call = *calls[i];
    const Ty ty = call.hasTy ? call.ty : Ty(Ty::Unit);
    llvm::Value *v = emitExpr(call);
    std::string fmt = std::to_string(i) + "\t";
    if (ty.kind == Ty::Option) {
      builder_.CreateCall(printfFn, {stringConstant(fmt)});
      emitOptionValue(v, ty);
      builder_.CreateCall(printfFn, {stringConstant("\n")});
    } else if (ty.kind == Ty::Int || ty.kind == Ty::Variant || ty.kind == Ty::Payload) {
      fmt += "%lld\n";
      builder_.CreateCall(printfFn, {stringConstant(fmt),
                                     coerceSlot(v, ty, Ty(Ty::Int))});
    } else if (ty.kind == Ty::Bool) {
      fmt += "%s\n";
      llvm::Value *pick =
          builder_.CreateSelect(v, stringConstant("true"), stringConstant("false"));
      builder_.CreateCall(printfFn, {stringConstant(fmt), pick});
    } else if (ty.kind == Ty::Text) {
      fmt += "%s\n";
      builder_.CreateCall(printfFn, {stringConstant(fmt), v});
    } else if (ty.kind == Ty::List) {
      emitListTestValue(v, ty, fmt);
    } else if (ty.kind == Ty::Result) {
      // `Ok(2)` / `Err(0)`:标签在运行期真的存在,所以打印要带上;
      // 括号里按那一支自己的类型打印。
      builder_.CreateCall(printfFn, {stringConstant(fmt)});
      emitResultValue(v, ty);
      builder_.CreateCall(printfFn, {stringConstant("\n")});
    } else {
      fmt += "\n";
      builder_.CreateCall(printfFn, {stringConstant(fmt)});
    }
  }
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
