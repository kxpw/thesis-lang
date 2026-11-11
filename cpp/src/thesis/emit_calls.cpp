// Constructors, function calls, iterators and builtins.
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

llvm::Value *Emitter::emitCtor(const Expr &e, bool isOk) {
  // The checker resolves constructor context before emission, including call arguments.
  const Ty &target = e.ty;
  if (target.kind != Ty::Result) bug("Ok / Err 的类型不是 Result");
  llvm::StructType *st = resultStruct(target);  // 半成品在这里报错
  const Ty branch = isOk ? *target.ok : *target.err;
  // 存进去的那一份自己占一份引用(R2):Result 会被返回、被存进别处。
  llvm::Value *v = take(emitArgument(e.argAt(0)));
  // 另一支的位置清零,而不是 undef:它是合法的「空」,以后按类型释放时读到的是 null。
  llvm::Value *out = llvm::Constant::getNullValue(st);
  // tag 1 = Ok,0 = Err。
  out = builder_.CreateInsertValue(out, llvm::ConstantInt::get(i8_, isOk ? 1 : 0), 0, "tag");
  if (!branch.isUnit()) {
    const unsigned lane = isOk ? 1 : 2;
    if (v == nullptr || v->getType() != st->getElementType(lane))
      bug("Result 这一支的值和声明的类型对不上:" + branch.displayName());
    out = builder_.CreateInsertValue(out, v, lane, isOk ? "ok" : "err");
  }
  return out;
}

llvm::Value *Emitter::emitCall(const Expr &e) {
  auto *value = emitCallRaw(e);
  if (needsRc(e.ty) && !evalFrames_.back().result) return ownedResult(value, e.ty);
  return value;
}

llvm::Value *Emitter::emitCallRaw(const Expr &e) {
  const Expr &callee = e.callee();
  if (callee.kind == ExprKind::Field) {
    const Expr &enumNode = callee.childAt(0);
    if (enumNode.kind != ExprKind::Ident) bug("枚举构造器的左边不是类型名");
    const EnumLayout &layout = layoutOf(enumNode.text);
    auto tag = layout.tags.find(callee.text);
    if (tag == layout.tags.end()) bug("没有编号的变体 " + enumNode.text + "." + callee.text);
    const std::vector<Ty> &fields = layout.fields.at(callee.text);
    if (fields.size() != e.argCount()) bug("枚举构造器字段数与声明不一致");
    llvm::Value *slot = llvm::Constant::getNullValue(slotType(enumNode.text));
    slot = builder_.CreateInsertValue(slot, llvm::ConstantInt::get(i64_, tag->second), 0);
    llvm::Value *out = llvm::Constant::getNullValue(layout.type);
    out = builder_.CreateInsertValue(out, llvm::ConstantInt::get(i64_, tag->second), 0, "variant.tag");
    out = builder_.CreateInsertValue(out, slot, 1, "variant.payload");
    // Keep a fully typed parent root while subsequent field expressions execute.
    auto result = trackOwned(out, e.ty);
    for (size_t i = 0; i < fields.size(); ++i) {
      auto argument = emitArgument(e.argAt(i));
      llvm::Value *value = boxedField(enumNode.text, callee.text, i) ? boxValue(argument) : take(argument);
      if (fields[i].isUnit()) value = llvm::ConstantInt::get(i8_, 0);
      slot = builder_.CreateInsertValue(slot, value, layout.indices.at(callee.text).at(i), "variant.field");
      out = builder_.CreateInsertValue(out, slot, 1, "variant.payload");
      if (result.root) builder_.CreateStore(out, roots_.at(result.root).slot);
    }
    result.ir = out;
    return publish(result);
  }
  if (callee.kind == ExprKind::Ident) {
    const std::string &name = callee.text;
    if (name == "Ok" || name == "Err") return emitCtor(e, name == "Ok");
    if (name == "float_from_int" || name == "int_from_float" ||
        name == "text_from_float" || name == "text_to_float") return emitFloatBuiltin(e, name);
    if (name == "path_join" || name == "path_name" || name == "env_get") {
      llvm::Value *a = emitArgument(e.argAt(0)).ir;
      if (name == "path_name") return builder_.CreateCall(mod_.getFunction("thesis_path_name"), {a}, "path.name");
      llvm::Value *b = emitArgument(e.argAt(1)).ir;
      return builder_.CreateCall(mod_.getFunction(name == "path_join" ? "thesis_path_join" : "thesis_env_get"), {a, b}, "stdlib.text");
    }
    // These language runtime operations declare owned Text returns; scalar results are trivial.
    if (name == "text_len" || name == "text_slice" || name == "text_contains" ||
        name == "text_from_int" || name == "text_to_int") {
      llvm::Value *a = emitArgument(e.argAt(0)).ir;
      if (name == "text_len")
        return builder_.CreateCall(mod_.getFunction("thesis_text_len"), {a}, "text.len");
      if (name == "text_from_int")
        return builder_.CreateCall(mod_.getFunction("thesis_text_from_int"), {a}, "text.of.int");
      if (name == "text_contains") {
        llvm::Value *b = emitArgument(e.argAt(1)).ir;
        return builder_.CreateCall(mod_.getFunction("thesis_text_contains"), {a, b}, "text.has");
      }
      llvm::Value *b = emitArgument(e.argAt(1)).ir;
      if (name == "text_to_int")
        return builder_.CreateCall(mod_.getFunction("thesis_text_int"), {a, b}, "text.to.int");
      llvm::Value *c = emitArgument(e.argAt(2)).ir;
      return builder_.CreateCall(mod_.getFunction("thesis_text_slice"), {a, b, c}, "text.slice");
    }
    if (name == "println") {
      for (size_t i = 0; i < e.argCount(); ++i) {
        llvm::Value *v = emitArgument(e.argAt(i)).ir;
        const Ty t = e.argAt(i).ty;
        llvm::Function *printfFn = mod_.getFunction("printf");
        if (t.kind == Ty::Option) {
      emitOptionValue(v, t);
      builder_.CreateCall(printfFn, {rawStringConstant(i + 1 == e.argCount() ? "\n" : " ")});
    } else if (t.kind == Ty::Text || t.kind == Ty::Path) {
          llvm::Value *fmt =
              rawStringConstant(i + 1 == e.argCount() ? "%s\n" : "%s");
          builder_.CreateCall(printfFn, {fmt, textData(v)});
        } else if (t.kind == Ty::Float) {
          auto *format = rawStringConstant(i + 1 == e.argCount() ? "%.17g\n" : "%.17g ");
          builder_.CreateCall(printfFn, {format, v});
        } else if (t.kind == Ty::Bool) {
          llvm::Value *fmt = rawStringConstant(i + 1 == e.argCount() ? "%s\n" : "%s ");
          llvm::Value *pick = builder_.CreateSelect(
              v, rawStringConstant("true"), rawStringConstant("false"), "bool.text");
          builder_.CreateCall(printfFn, {fmt, pick});
        } else {
          // Int 用 `%lld`:Int 是 i64,而 MSVC CRT 的 long 只有 32 位。
          llvm::Value *fmt = rawStringConstant(i + 1 == e.argCount() ? "%lld\n" : "%lld ");
          builder_.CreateCall(printfFn, {fmt, v});
        }
      }
      return nullptr;
    }
    if (name == "len" || name == "list_get" || name == "list_append" || name == "text") {
      return emitBuiltin(e, name);
    }
    if (name == "iter" || name == "_iterator_next" || name == "_iterator_collect") return emitIterator(e, name);
    if (collectionBuiltin(name) != nullptr) return emitBuiltin(e, name);

    // 调用作用域里的闭包值:`extractvalue; extractvalue; call` 三条,
    // 不需要知道这个闭包捕获了什么。
    auto closureIt = scope_.find(name);
    const bool closureInSlot = slots_.find(name) != slots_.end();
    if ((closureIt != scope_.end() || closureInSlot) && e.callee().ty.kind == Ty::Closure) {
      llvm::Value *calleeValue = emitArgument(callee).ir;
      llvm::Value *fnPtr = builder_.CreateExtractValue(calleeValue, 0, "closure.call.fn");
      llvm::Value *envPtr = builder_.CreateExtractValue(calleeValue, 1, "closure.call.env");
      std::vector<llvm::Value *> args;
      args.push_back(envPtr);
      for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitArgument(e.argAt(i)).ir);
      const Ty sig = e.callee().ty;
      std::vector<llvm::Type *> params{ptr_};
      for (const Ty &p : sig.params) params.push_back(llvmType(p));
      llvm::Type *ret = (sig.ret != nullptr && !sig.ret->isUnit()) ? llvmType(*sig.ret) : voidTy_;
      return builder_.CreateCall(llvm::FunctionType::get(ret, params, false), fnPtr, args, "call");
    }
    auto fnIt = fns_.find(name);
    if (fnIt != fns_.end()) {
      llvm::Value *v = emitFunctionCall(e, fnIt->second);
      return v;
    }
    bug("没有定义的函数 " + name);
  }
  if (callee.kind == ExprKind::Closure) {
    // 立刻调用一个刚写出来的闭包:`(|x: Int| → x + 1)(2)`。
    llvm::Value *closureValue = emitValue(callee).ir;
    llvm::Value *fnPtr = builder_.CreateExtractValue(closureValue, 0, "closure.call.fn");
    llvm::Value *envPtr = builder_.CreateExtractValue(closureValue, 1, "closure.call.env");
    std::vector<llvm::Value *> args{envPtr};
    for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitArgument(e.argAt(i)).ir);
    const Ty sig = callee.ty;
    std::vector<llvm::Type *> params{ptr_};
    for (const Ty &p : sig.params) params.push_back(llvmType(p));
    llvm::Type *ret = (sig.ret != nullptr && !sig.ret->isUnit()) ? llvmType(*sig.ret) : voidTy_;
    return builder_.CreateCall(llvm::FunctionType::get(ret, params, false), fnPtr, args, "call");
  }
  bug("调用目标不是函数名");
}

llvm::Value *Emitter::emitFunctionCall(const Expr &e, llvm::Function *fn) {
  std::vector<llvm::Value *> args;
  const FnDecl *decl = nullptr;
  for (const Decl &d : program_.decls) {
    if (d.kind == Decl::Fn && d.fn.name == e.callee().text) {
      decl = &d.fn;
      break;
    }
  }
  for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitArgument(e.argAt(i)).ir);
  if (decl && args.size() < decl->params.size()) {
    pushScope();
    scope_.clear();
    slots_.clear();
    slotTy_.clear();
    writable_.clear();
    const auto &params = typed_.fnParams.at(functionIndex(decl->name));
    for (size_t i = 0; i < decl->params.size(); ++i) {
      const Param &param = decl->params[i];
      if (i >= args.size()) {
        if (!param.hasDefault) bug("缺少必填参数 " + param.name);
        args.push_back(emitExpr(param.defaultExpr));
      }
      scope_[param.name] = args[i];
      slotTy_[param.name] = params[i];
    }
    popScope();
  }
  if (fn->getFunctionType()->getNumParams() != args.size()) {
    bug("调用 " + e.callee().text + " 的实参个数和签名不一致");
  }
  (void)decl;
  if (fn->getReturnType() == voidTy_) {
    builder_.CreateCall(fn, args);
    return nullptr;
  }
  return builder_.CreateCall(fn, args, "calltmp");
}

llvm::Value *Emitter::emitBuiltin(const Expr &e, const std::string &name) {
  if (name == "text") return publish(emitValue(e.argAt(0)));
  if (name == "len") {
    auto value = emitArgument(e.argAt(0));
    if (e.argAt(0).ty.kind == Ty::Collection) return builder_.CreateCall(mod_.getFunction("thesis_collection_size"), {value.ir}, "size");
    return listCount(value.ir);
  }
  if (name == "list_get") {
    const Ty &element = e.ty; auto list = emitArgument(e.argAt(0));
    auto index = emitArgument(e.argAt(1)); auto fallback = emitArgument(e.argAt(2));
    auto *fn = builder_.GetInsertBlock()->getParent();
    const bool managed = needsRc(element); const TempId result = managed ? createJoinRoot(element) : 0;
    auto *hit = llvm::BasicBlock::Create(ctx_, "get.hit", fn);
    auto *miss = llvm::BasicBlock::Create(ctx_, "get.miss", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "get.done", fn);
    builder_.CreateCondBr(builder_.CreateICmpULT(index.ir, listCount(list.ir)), hit, miss);
    builder_.SetInsertPoint(hit);
    auto *loaded = builder_.CreateLoad(llvmType(element), listAt(list.ir, llvmType(element), index.ir));
    if (managed) storeRoot(result, {loaded, element, Ownership::Borrowed, 0, true});
    auto *hitEnd = builder_.GetInsertBlock(); builder_.CreateBr(done);
    builder_.SetInsertPoint(miss);
    if (managed) storeRoot(result, {fallback.ir, element, Ownership::Borrowed, 0, true});
    auto *missEnd = builder_.GetInsertBlock(); builder_.CreateBr(done); builder_.SetInsertPoint(done);
    if (managed) return publish(loadRoot(result));
    auto *phi = builder_.CreatePHI(llvmType(element), 2); phi->addIncoming(loaded, hitEnd); phi->addIncoming(fallback.ir, missEnd); return phi;
  }
  if (name == "list_append") {
    const Ty &element = *e.ty.element; auto list = emitArgument(e.argAt(0));
    auto item = emitArgument(e.argAt(1)); auto *count = listCount(list.ir);
    auto *itemTy = llvmType(element); auto *capacity = builder_.CreateAdd(count, llvm::ConstantInt::get(i64_, 1));
    auto *copy = builder_.CreateCall(mod_.getFunction("thesis_list_alloc"),
        {llvm::ConstantInt::get(i32_, listHeapType(element)), capacity, llvm::ConstantExpr::getSizeOf(itemTy)});
    auto result = trackOwned(copy, e.ty);
    auto *fn = builder_.GetInsertBlock()->getParent(); auto *before = builder_.GetInsertBlock();
    auto *loop = llvm::BasicBlock::Create(ctx_, "append.loop", fn);
    auto *body = llvm::BasicBlock::Create(ctx_, "append.item", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "append.done", fn);
    builder_.CreateBr(loop); builder_.SetInsertPoint(loop);
    auto *index = builder_.CreatePHI(i64_, 2); index->addIncoming(llvm::ConstantInt::get(i64_, 0), before);
    builder_.CreateCondBr(builder_.CreateICmpULT(index, count), body, done); builder_.SetInsertPoint(body);
    auto *old = builder_.CreateLoad(itemTy, listAt(list.ir, itemTy, index));
    builder_.CreateStore(copyValue(old, element), listAt(copy, itemTy, index));
    auto *next = builder_.CreateAdd(index, llvm::ConstantInt::get(i64_, 1)); setListCount(copy, next);
    builder_.CreateBr(loop); index->addIncoming(next, builder_.GetInsertBlock());
    builder_.SetInsertPoint(done); builder_.CreateStore(take(item), listAt(copy, itemTy, count));
    setListCount(copy, capacity); return publish(result);
  }
  // 集合:句柄 + 标量参数。类型参数只在推断层用到,运行期只传 tag。
  const CollectionBuiltin *b = collectionBuiltin(name);
  if (b == nullptr) bug("没有处理的内置函数 " + name);
  const bool creating = b->action == 'n' || b->action == 'e';
  if (usesBoxedCollection(creating ? e.ty : e.argAt(0).ty)) return emitBoxedBuiltin(e, name);
  std::vector<Ty> argTys;
  for (size_t i = 0; i < e.argCount(); ++i) argTys.push_back(e.argAt(i).ty);

  auto i64c = [&](long long v) { return llvm::ConstantInt::get(i64_, v); };
  auto tyTag = [](const Ty &t) -> long long {
    return t.kind == Ty::Text ? 2 : t.kind == Ty::Bool ? 1 : 0;
  };
  if (b->action == 'n' || b->action == 'e') {
    std::vector<llvm::Value *> samples;
    for (size_t i = 0; i < e.argCount(); ++i) samples.push_back(emitArgument(e.argAt(i)).ir);
    llvm::Value *keyTag = i64c(b->kind == 0 ? tyTag(argTys[0])
                                            : tyTag(argTys.back()));
    llvm::Value *valueTag = i64c(tyTag(argTys.back()));
    llvm::Value *handle = builder_.CreateCall(mod_.getFunction("thesis_collection_new"),
                                              {i64c(b->kind), keyTag, valueTag}, "coll");
    // Both forms evaluate samples once, left to right; only new inserts them.
    if (b->action == 'n') {
      llvm::Value *first = samples[0];
      auto number = [&](llvm::Value *v, const Ty &t) -> llvm::Value * {
        if (t.kind == Ty::Text) return i64c(0);
        return t.kind == Ty::Bool ? builder_.CreateZExt(v, i64_, "new.bool") : v;
      };
      llvm::Value *a0 = number(first, argTys[0]);
      llvm::Value *at0 = argTys[0].kind == Ty::Text ? first : llvm::Constant::getNullValue(ptr_);
      llvm::Value *b0 = i64c(0);
      llvm::Value *bt0 = llvm::Constant::getNullValue(ptr_);
      if (b->kind == 0) {
        llvm::Value *second = samples[1];
        b0 = number(second, argTys[1]);
        bt0 = argTys[1].kind == Ty::Text ? second : bt0;
      }
      builder_.CreateCall(mod_.getFunction("thesis_collection_write"),
                          {handle, i64c(0), a0, at0, b0, bt0});
    }
    return handle;
  }
  llvm::Value *handle = emitArgument(e.argAt(0)).ir;
  // 第一个参数之后的都按「(a, at, b, bt)」摊平:运行时的签名是这样,
  // 而具体哪几个是键、哪几个是值由 `builtin->action` 决定。
  llvm::Value *a = i64c(0);
  llvm::Value *at = llvm::Constant::getNullValue(ptr_);
  llvm::Value *bv = i64c(0);
  llvm::Value *bt = llvm::Constant::getNullValue(ptr_);
  auto setRuntimeValue = [&](size_t index, llvm::Value *value, const Ty &type) {
    llvm::Value *number = value;
    if (type.kind == Ty::Bool) number = builder_.CreateZExt(value, i64_, "bool.value");
    if (index == 1) {
      if (type.kind == Ty::Text) at = value; else a = number;
    } else {
      if (type.kind == Ty::Text) bt = value; else bv = number;
    }
  };
  std::vector<llvm::Value *> arguments{handle};
  for (size_t i = 1; i < e.argCount(); ++i) {
    llvm::Value *value = emitArgument(e.argAt(i)).ir;
    arguments.push_back(value);
    setRuntimeValue(i, value, argTys[i]);
  }
  if (b->action == 'r') {
    const Ty valueTy = argTys.back();
    if (valueTy.kind == Ty::Text) {
      // 读文本要一个非空 fallback —— 越界时原样返回它。
      llvm::Value *fb = arguments.back();
      return builder_.CreateCall(mod_.getFunction("thesis_collection_read_text"),
                                 {handle, i64c(b->op), a, at, fb}, "read.text");
    }
    llvm::Value *fb = arguments.back();
    if (valueTy.kind == Ty::Bool) fb = builder_.CreateZExt(fb, i64_, "fallback.bool");
    llvm::Value *raw = builder_.CreateCall(mod_.getFunction("thesis_collection_read_int"),
                                           {handle, i64c(b->op), a, at, fb}, "read.int");
    if (valueTy.kind == Ty::Bool) return builder_.CreateICmpNE(raw, i64c(0), "read.bool");
    return raw;
  }
  if (b->action == 'q') {
    llvm::Value *raw = builder_.CreateCall(mod_.getFunction("thesis_collection_query"),
                                           {handle, i64c(b->op), a, at, bv, bt}, "query");
    if (e.ty.kind == Ty::Int) return raw;  // graph_degree is a count, not a predicate.
    return builder_.CreateICmpNE(raw, i64c(0), "query.bool");
  }
  noteReleaseEffect();
  if (b->kind == 0 || b->kind == 1 || b->kind == 5 || b->kind == 6 || b->kind == 7) {
    builder_.CreateCall(mod_.getFunction("thesis_collection_write"),
                        {handle, i64c(b->op), a, at, bv, bt});
  } else {
    builder_.CreateCall(mod_.getFunction("thesis_collection_write"),
                        {handle, i64c(b->op), a, at, bv, bt});
  }
  return nullptr;
}


}  // namespace thesis::emit_detail
