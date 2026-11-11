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
  llvm::Value *v = ownValue(emitExpr(e.argAt(0)), branch);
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
    for (size_t i = 0; i < fields.size(); ++i) {
      auto *value = ownValue(emitExpr(e.argAt(i)), fields[i]);
      if (fields[i].isUnit()) value = llvm::ConstantInt::get(i8_, 0);
      slot = builder_.CreateInsertValue(slot, value, layout.indices.at(callee.text).at(i), "variant.field");
    }
    llvm::Value *out = llvm::Constant::getNullValue(layout.type);
    out = builder_.CreateInsertValue(out, llvm::ConstantInt::get(i64_, tag->second), 0, "variant.tag");
    out = builder_.CreateInsertValue(out, slot, 1, "variant.payload");
    return out;
  }
  if (callee.kind == ExprKind::Ident) {
    const std::string &name = callee.text;
    if (name == "Ok" || name == "Err") return emitCtor(e, name == "Ok");
    if (name == "path_join" || name == "path_name" || name == "env_get") {
      llvm::Value *a = emitExpr(e.argAt(0));
      if (name == "path_name") return builder_.CreateCall(mod_.getFunction("thesis_path_name"), {a}, "path.name");
      llvm::Value *b = emitExpr(e.argAt(1));
      return builder_.CreateCall(mod_.getFunction(name == "path_join" ? "thesis_path_join" : "thesis_env_get"), {a, b}, "stdlib.text");
    }
    // Text 操作。全部返回**新鲜**值(text_* 都走 textNew,
    // text_contains / text_len / text_to_int 是标量),所以调用方不用再 own
    // ——`ownText` 里那条「新鲜调用」清单要把它们列进去。
    if (name == "text_len" || name == "text_slice" || name == "text_contains" ||
        name == "text_from_int" || name == "text_to_int") {
      llvm::Value *a = emitExpr(e.argAt(0));
      if (name == "text_len")
        return builder_.CreateCall(mod_.getFunction("thesis_text_len"), {a}, "text.len");
      if (name == "text_from_int")
        return builder_.CreateCall(mod_.getFunction("thesis_text_from_int"), {a}, "text.of.int");
      if (name == "text_contains") {
        llvm::Value *b = emitExpr(e.argAt(1));
        return builder_.CreateCall(mod_.getFunction("thesis_text_contains"), {a, b}, "text.has");
      }
      llvm::Value *b = emitExpr(e.argAt(1));
      if (name == "text_to_int")
        return builder_.CreateCall(mod_.getFunction("thesis_text_int"), {a, b}, "text.to.int");
      llvm::Value *c = emitExpr(e.argAt(2));
      return builder_.CreateCall(mod_.getFunction("thesis_text_slice"), {a, b, c}, "text.slice");
    }
    if (name == "println") {
      for (size_t i = 0; i < e.argCount(); ++i) {
        llvm::Value *v = emitExpr(e.argAt(i));
        const Ty t = e.argAt(i).ty;
        llvm::Function *printfFn = mod_.getFunction("printf");
        if (t.kind == Ty::Option) {
      emitOptionValue(v, t);
      builder_.CreateCall(printfFn, {stringConstant(i + 1 == e.argCount() ? "\n" : " ")});
    } else if (t.kind == Ty::Text || t.kind == Ty::Path) {
          llvm::Value *fmt =
              stringConstant(i + 1 == e.argCount() ? "%s\n" : "%s");
          builder_.CreateCall(printfFn, {fmt, v});
        } else if (t.kind == Ty::Bool) {
          llvm::Value *fmt = stringConstant(i + 1 == e.argCount() ? "%s\n" : "%s ");
          llvm::Value *pick = builder_.CreateSelect(
              v, stringConstant("true"), stringConstant("false"), "bool.text");
          builder_.CreateCall(printfFn, {fmt, pick});
        } else {
          // Int 用 `%lld`:Int 是 i64,而 MSVC CRT 的 long 只有 32 位。
          llvm::Value *fmt = stringConstant(i + 1 == e.argCount() ? "%lld\n" : "%lld ");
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
      llvm::Value *calleeValue = closureInSlot ? emitIdentValue(callee) : closureIt->second;
      llvm::Value *fnPtr = builder_.CreateExtractValue(calleeValue, 0, "closure.call.fn");
      llvm::Value *envPtr = builder_.CreateExtractValue(calleeValue, 1, "closure.call.env");
      std::vector<llvm::Value *> args;
      args.push_back(envPtr);
      for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitExpr(e.argAt(i)));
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
    llvm::Value *closureValue = emitClosure(callee);
    llvm::Value *fnPtr = builder_.CreateExtractValue(closureValue, 0, "closure.call.fn");
    llvm::Value *envPtr = builder_.CreateExtractValue(closureValue, 1, "closure.call.env");
    std::vector<llvm::Value *> args{envPtr};
    for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitExpr(e.argAt(i)));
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
  for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitExpr(e.argAt(i)));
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

// Iterator state is heap-owned {count, typed buffer, cursor}; aliases share the cursor.
// ponytail: eager shallow snapshots; add streaming only after closure environments can escape.
llvm::Value *Emitter::emitIterator(const Expr &e, const std::string &name) {
  const Ty &input = e.argAt(0).ty;
  const Ty &element = name == "iter" ? e.ty.fields.at(0) : input.fields.at(0);
  llvm::Type *itemTy = llvmType(element);
  auto *stateTy = llvm::StructType::get(ctx_, {i64_, ptr_, i64_});
  auto constant = [&](uint64_t n) { return llvm::ConstantInt::get(i64_, n); };
  llvm::Value *source = emitExpr(e.argAt(0));
  if (name != "iter") {
    auto *count = builder_.CreateLoad(i64_, builder_.CreateStructGEP(stateTy, source, 0));
    auto *data = builder_.CreateLoad(ptr_, builder_.CreateStructGEP(stateTy, source, 1));
    auto *cursorPtr = builder_.CreateStructGEP(stateTy, source, 2);
    auto *cursor = builder_.CreateLoad(i64_, cursorPtr);
    if (name == "_iterator_collect") {
      // 返回「剩余元素」的列表。以前这是**指向原缓冲区中间的视图**
      // (`data + cursor`),长度是 `count - cursor`。那在新内存模型下不成立:
      // 引用计数把头放在 payload 前面,视图的「头」算出来是原缓冲区的第 cursor 个
      // 元素,减一读到的就是垃圾 —— release 会把任意字节当计数。
      // 而且 `count - cursor` 不是那个缓冲区原本的长度,无法靠偏移修正。
      // 所以改成拷贝:语义上仍然是「不推进游标的只读快照」,
      // 代价是多一次 malloc,换来所有权干净。
      auto *remaining = builder_.CreateSub(count, cursor, "collect.n");
      auto *copy = builder_.CreateCall(
          mod_.getFunction("thesis_list_new"),
          {remaining, llvm::ConstantExpr::getSizeOf(itemTy), listElemKind(element)},
          "collect.buf");
      auto *fn = builder_.GetInsertBlock()->getParent();
      auto *before = builder_.GetInsertBlock();
      auto *cond = llvm::BasicBlock::Create(ctx_, nextLabel("collect.cond"), fn);
      auto *body = llvm::BasicBlock::Create(ctx_, nextLabel("collect.body"), fn);
      auto *done = llvm::BasicBlock::Create(ctx_, nextLabel("collect.done"), fn);
      builder_.CreateBr(cond);
      builder_.SetInsertPoint(cond);
      auto *j = builder_.CreatePHI(i64_, 2);
      j->addIncoming(constant(0), before);
      builder_.CreateCondBr(builder_.CreateICmpULT(j, remaining), body, done);
      builder_.SetInsertPoint(body);
      auto *srcAt = builder_.CreateGEP(itemTy, data, builder_.CreateAdd(cursor, j));
      auto *dstAt = builder_.CreateGEP(itemTy, copy, j);
      // R2: 拷进新缓冲区的元素各持一份 —— 两个缓冲区会各自独立释放。
      // Text 直接 retain 字符串,List 要拆出内层的 `data` 再加一。
      llvm::Value *elem = builder_.CreateLoad(itemTy, srcAt);
      elem = ownValue(elem, element);
      builder_.CreateStore(elem, dstAt);
      // 自增必须在 `CreateBr` **之前**算好:IRBuilder 把新指令插在当前指令后面,
      // 先发 br 再发 add 就会把 add 放到终结指令后面 —— 那个块的 br 不再是指令列的
      // 最后一条,verifier 报 “does not have terminator”。
      auto *nextJ = builder_.CreateAdd(j, constant(1));
      builder_.CreateBr(cond);
      j->addIncoming(nextJ, body);
      builder_.SetInsertPoint(done);
      llvm::Value *list = llvm::Constant::getNullValue(listTy_);
      list = builder_.CreateInsertValue(list, remaining, 0);
      return builder_.CreateInsertValue(list, copy, 1);
    }
    auto *fn = builder_.GetInsertBlock()->getParent();
    auto *hit = llvm::BasicBlock::Create(ctx_, nextLabel("next.hit"), fn);
    auto *done = llvm::BasicBlock::Create(ctx_, nextLabel("next.done"), fn);
    auto *before = builder_.GetInsertBlock();
    builder_.CreateCondBr(builder_.CreateICmpULT(cursor, count), hit, done);
    builder_.SetInsertPoint(hit);
    auto *item = builder_.CreateLoad(itemTy, builder_.CreateGEP(itemTy, data, cursor));
    builder_.CreateStore(builder_.CreateAdd(cursor, constant(1)), cursorPtr);
    llvm::Value *some = llvm::Constant::getNullValue(llvmType(e.ty));
    some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0);
    some = builder_.CreateInsertValue(some, item, 1);
    builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
    auto *result = builder_.CreatePHI(llvmType(e.ty), 2);
    result->addIncoming(llvm::Constant::getNullValue(llvmType(e.ty)), before);
    result->addIncoming(some, hit);
    return result;
  }
  const bool listInput = input.kind == Ty::List;
  llvm::Value *count;
  if (listInput) count = builder_.CreateExtractValue(source, 0);
  else count = builder_.CreateCall(mod_.getFunction("thesis_collection_size"), {source});
  auto *allocate = mod_.getFunction("thesis_list_new");
  auto *buffer = builder_.CreateCall(
      allocate, {count, llvm::ConstantExpr::getSizeOf(itemTy), listElemKind(element)});
  auto *fn = builder_.GetInsertBlock()->getParent();
  auto *before = builder_.GetInsertBlock();
  auto *cond = llvm::BasicBlock::Create(ctx_, nextLabel("snapshot.cond"), fn);
  auto *body = llvm::BasicBlock::Create(ctx_, nextLabel("snapshot.body"), fn);
  auto *done = llvm::BasicBlock::Create(ctx_, nextLabel("snapshot.done"), fn);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(cond);
  auto *i = builder_.CreatePHI(i64_, 2);
  i->addIncoming(constant(0), before);
  builder_.CreateCondBr(builder_.CreateICmpULT(i, count), body, done);
  builder_.SetInsertPoint(body);
  llvm::Value *item;
  if (listInput) {
    auto *data = builder_.CreateExtractValue(source, 1);
    item = builder_.CreateLoad(itemTy, builder_.CreateGEP(itemTy, data, i));
  } else if (usesBoxedCollection(input)) {
    if (input.enumName != "Set") bug("boxed快照只支持Set");
    auto *at = builder_.CreateGEP(itemTy, buffer, i);
    builder_.CreateCall(mod_.getFunction("thesis_value_collection_at"),
        {source, i, at, llvm::Constant::getNullValue(ptr_)});
    // at copies borrowed bytes. The snapshot buffer owns an independent reference.
    builder_.CreateCall(valueOwnershipFor(element, true), {at});
    item = builder_.CreateLoad(itemTy, at);
  } else if (element.kind == Ty::Text) {
    item = builder_.CreateCall(mod_.getFunction("thesis_collection_read_text"),
        {source, constant(0), i, llvm::Constant::getNullValue(ptr_), stringConstant("")});
  } else {
    if (element.kind != Ty::Int && element.kind != Ty::Bool) bug("unsupported collection snapshot ABI");
    item = builder_.CreateCall(mod_.getFunction("thesis_collection_read_int"),
        {source, constant(0), i, llvm::Constant::getNullValue(ptr_), constant(0)});
    if (element.kind == Ty::Bool) item = builder_.CreateICmpNE(item, constant(0));
  }
  builder_.CreateStore(item, builder_.CreateGEP(itemTy, buffer, i));
  auto *next = builder_.CreateAdd(i, constant(1));
  builder_.CreateBr(cond);
  i->addIncoming(next, body);
  builder_.SetInsertPoint(done);
  // 迭代器状态本身也是堆对象,但它装的是 `{count, buffer, cursor}`,不是用户元素;
  // 它由 `iter()` 拥有、由 `next()` 共享,生命周期由 iterators.h 那层决定,
  // 不在本次 RC 范围内 —— 所以这里照样走 `thesis_list_new`,元素种类填 0
  // (即使被误放也不会误递归)。ponytail: give Iter its own refcount later.
  auto *state = builder_.CreateCall(
      allocate, {constant(1), llvm::ConstantExpr::getSizeOf(stateTy), constant(0)});
  builder_.CreateStore(count, builder_.CreateStructGEP(stateTy, state, 0));
  builder_.CreateStore(buffer, builder_.CreateStructGEP(stateTy, state, 1));
  builder_.CreateStore(constant(0), builder_.CreateStructGEP(stateTy, state, 2));
  return state;
}

llvm::Value *Emitter::emitBuiltin(const Expr &e, const std::string &name) {
  if (name == "text") {
    return emitExpr(e.argAt(0));
  }
  if (name == "len") {
    const Ty at = e.argAt(0).ty;
    llvm::Value *v = emitExpr(e.argAt(0));
    if (at.kind == Ty::Collection) {
      return builder_.CreateCall(mod_.getFunction("thesis_collection_size"), {v}, "size");
    }
    return builder_.CreateExtractValue(v, 0, "list.len");
  }
  if (name == "list_get") {
    // 越界由**调用者给的 fallback** 兜底:这正是「错误是值」那条语言立场
    // 在列表上的落点 —— 没有异常,没有 panic,没有 null。
    const Ty ty = e.argAt(0).ty;
    const Ty elem = (ty.element != nullptr && !ty.elementUnknown) ? *ty.element : e.ty;
    llvm::Value *list = emitExpr(e.argAt(0));
    llvm::Value *index = emitExpr(e.argAt(1));
    llvm::Value *fallback = emitExpr(e.argAt(2));
    llvm::Value *count = builder_.CreateExtractValue(list, 0, "list.len");
    llvm::Value *data = builder_.CreateExtractValue(list, 1, "list.data");
    llvm::Value *inRange = builder_.CreateICmpULT(index, count, "in.range");
    llvm::Function *fn = builder_.GetInsertBlock()->getParent();
    llvm::BasicBlock *hit = llvm::BasicBlock::Create(ctx_, nextLabel("get.hit"), fn);
    llvm::BasicBlock *miss = llvm::BasicBlock::Create(ctx_, nextLabel("get.miss"), fn);
    llvm::BasicBlock *join = llvm::BasicBlock::Create(ctx_, nextLabel("get.join"), fn);
    builder_.CreateCondBr(inRange, hit, miss);
    builder_.SetInsertPoint(hit);
    llvm::Value *at = builder_.CreateGEP(llvmType(elem), data, index, "get.at");
    llvm::Value *loaded = builder_.CreateLoad(llvmType(elem), at, "get.v");
    builder_.CreateBr(join);
    builder_.SetInsertPoint(miss);
    builder_.CreateBr(join);
    builder_.SetInsertPoint(join);
    llvm::PHINode *phi = builder_.CreatePHI(llvmType(elem), 2, "get");
    phi->addIncoming(loaded, hit);
    phi->addIncoming(fallback, miss);
    return phi;
  }
  if (name == "list_append") {
    // `list_append` 返回**新列表**,不修改旧值:列表是值语义,不是引用语义。
    const Ty ty = e.ty;
    const Ty elem = (ty.element != nullptr && !ty.elementUnknown) ? *ty.element : e.argAt(1).ty;
    llvm::Type *elemTy = llvmType(elem);
    llvm::Value *list = emitExpr(e.argAt(0));
    llvm::Value *item = ownValue(emitExpr(e.argAt(1)), elem);
    llvm::Value *count = builder_.CreateExtractValue(list, 0, "list.len");
    llvm::Value *data = builder_.CreateExtractValue(list, 1, "list.data");
    llvm::Value *newCount = builder_.CreateAdd(count, llvm::ConstantInt::get(i64_, 1), "list.n");
    llvm::Function *alloc = mod_.getFunction("thesis_list_new");
    llvm::Constant *elemSize = llvm::ConstantExpr::getSizeOf(elemTy);
    llvm::Value *buffer = builder_.CreateCall(alloc, {newCount, elemSize, listElemKind(elem)}, "list.buf");
    // 逐元素拷过去。这是 O(n),因为列表是连续的裸缓冲区 —— 换成 vector 的
    // 摊还 O(1) 需要「容量」这个概念,而列表的表示已经定为 `{ 个数, 指针 }`。
    llvm::Value *countIsZero = builder_.CreateICmpEQ(count, llvm::ConstantInt::get(i64_, 0));
    llvm::Function *fn = builder_.GetInsertBlock()->getParent();
    llvm::BasicBlock *copy = llvm::BasicBlock::Create(ctx_, nextLabel("append.copy"), fn);
    llvm::BasicBlock *put = llvm::BasicBlock::Create(ctx_, nextLabel("append.put"), fn);
    builder_.CreateCondBr(countIsZero, put, copy);
    builder_.SetInsertPoint(copy);
    {
      llvm::Value *i = createEntryAlloca(i64_, "append.i");
      builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), i);
      llvm::BasicBlock *cond = llvm::BasicBlock::Create(ctx_, nextLabel("append.cond"), fn);
      llvm::BasicBlock *body = llvm::BasicBlock::Create(ctx_, nextLabel("append.body"), fn);
      llvm::BasicBlock *done = llvm::BasicBlock::Create(ctx_, nextLabel("append.done"), fn);
      builder_.CreateBr(cond);
      builder_.SetInsertPoint(cond);
      llvm::Value *iv = builder_.CreateLoad(i64_, i, "i");
      builder_.CreateCondBr(builder_.CreateICmpULT(iv, count), body, done);
      builder_.SetInsertPoint(body);
      llvm::Value *src = builder_.CreateGEP(elemTy, data, iv, "src.at");
      llvm::Value *dst = builder_.CreateGEP(elemTy, buffer, iv, "dst.at");
      // R2: 逐元素拷过去时必须每个元素各持一份 —— 旧缓冲区和新缓冲区是两个
      // 独立的堆对象,会各自调 `thesis_list_release`。按位拷贝而不加一的话,
      // 同一份 Text / 内层列表会被降两次计数,变成双重释放。
      llvm::Value *moved = builder_.CreateLoad(elemTy, src);
      moved = ownValue(moved, elem);
      builder_.CreateStore(moved, dst);
      builder_.CreateStore(builder_.CreateAdd(iv, llvm::ConstantInt::get(i64_, 1)), i);
      builder_.CreateBr(cond);
      builder_.SetInsertPoint(done);
      builder_.CreateBr(put);
    }
    builder_.SetInsertPoint(put);
    llvm::Value *tailPtr = builder_.CreateGEP(elemTy, buffer, count, "append.at");
    builder_.CreateStore(item, tailPtr);
    llvm::Value *out = llvm::UndefValue::get(listTy_);
    out = builder_.CreateInsertValue(out, newCount, 0, "list.len");
    out = builder_.CreateInsertValue(out, buffer, 1, "list.data");
    return out;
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
    for (size_t i = 0; i < e.argCount(); ++i) samples.push_back(emitExpr(e.argAt(i)));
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
  llvm::Value *handle = emitExpr(e.argAt(0));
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
    llvm::Value *value = emitExpr(e.argAt(i));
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
