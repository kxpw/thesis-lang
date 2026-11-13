// Constructors, function calls and builtins.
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
      if (name == "env_get") {
        // 运行时用 null 表示「未设置」;这里包成 Option<Text>,空串仍是 Some。
        auto *value = builder_.CreateCall(mod_.getFunction("thesis_env_get"), {a}, "env.value");
        auto *present = builder_.CreateICmpNE(value, llvm::Constant::getNullValue(ptr_));
        llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
        result = builder_.CreateInsertValue(result, builder_.CreateZExt(present, i8_), 0);
        return builder_.CreateInsertValue(result, value, 1);
      }
      llvm::Value *b = emitArgument(e.argAt(1)).ir;
      return builder_.CreateCall(mod_.getFunction("thesis_path_join"), {a, b}, "stdlib.text");
    }
    // These language runtime operations declare owned Text returns; scalar results are trivial.
    if (name == "text_len" || name == "text_slice" || name == "text_contains" ||
        name == "text_from_int" || name == "text_to_int") {
      llvm::Value *a = emitArgument(e.argAt(0)).ir;
      if (name == "text_len")
        return builder_.CreateCall(mod_.getFunction("thesis_text_len"), {a}, "text.len");
      if (name == "text_from_int")
        return builder_.CreateCall(mod_.getFunction("thesis_text_from_int"), {a}, "text.of.int");
      if (name == "text_to_int") {
        auto *out = createEntryAlloca(i64_, "parse.int");
        builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), out);
        auto *success = builder_.CreateCall(mod_.getFunction("thesis_text_parse_int"), {a, out});
        auto *present = builder_.CreateICmpNE(success, llvm::ConstantInt::get(i64_, 0));
        llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
        result = builder_.CreateInsertValue(result, builder_.CreateZExt(present, i8_), 0);
        return builder_.CreateInsertValue(result, builder_.CreateLoad(i64_, out), 1);
      }
      llvm::Value *b = emitArgument(e.argAt(1)).ir;
      if (name == "text_contains")
        return builder_.CreateCall(mod_.getFunction("thesis_text_contains"), {a, b}, "text.has");
      llvm::Value *c = emitArgument(e.argAt(2)).ir;
      return builder_.CreateCall(mod_.getFunction("thesis_text_slice"), {a, b, c}, "text.slice");
    }
    if (!fns_.count(name) && name == "println") {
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
    if (!fns_.count(name) &&
        (name == "len" || name == "list_get" || name == "list_append" || name == "list_set" ||
         name == "text")) {
      return emitBuiltin(e, name);
    }
    if (!fns_.count(name) && collectionBuiltin(name) != nullptr) return emitBuiltin(e, name);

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
  // 直接递归才探栈：每函数都探会改变所有函数的 IR 形状（也拖慢纯函数），
  // 而标准③要钉的就是「递归十万层」这一类。位置指向这条递归调用。
  if (fn == currentLlvmFn_ && mod_.getFunction("thesis_stack_check") != nullptr) {
    builder_.CreateCall(mod_.getFunction("thesis_stack_check"),
        {rawStringConstant(program_.file),
         llvm::ConstantInt::get(i64_, static_cast<long long>(e.line)),
         rawStringConstant(currentFunction_)});
  }
  if (fn->getReturnType() == voidTy_) {
    builder_.CreateCall(fn, args);
    return nullptr;
  }
  return builder_.CreateCall(fn, args, "calltmp");
}

llvm::Value *Emitter::emitBuiltin(const Expr &e, const std::string &name) {
  if (name == "text") return publish(emitValue(e.argAt(0)));
  if (name == "len") {
    auto value = emitValue(e.argAt(0));
    if (e.argAt(0).ty.kind == Ty::Collection) return builder_.CreateCall(mod_.getFunction("thesis_collection_size"), {value.ir}, "size");
    return listCount(value.ir);
  }
  if (name == "list_get") {
    const Ty &element = *e.ty.element;
    auto list = emitValue(e.argAt(0));
    auto index = emitArgument(e.argAt(1));
    auto *fn = builder_.GetInsertBlock()->getParent();
    const bool managed = needsRc(element);
    auto *hit = llvm::BasicBlock::Create(ctx_, "get.hit", fn);
    auto *miss = llvm::BasicBlock::Create(ctx_, "get.miss", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "get.done", fn);
    // 负下标按无符号比较落在界外:越界(含负数)是 None,不是陷阱。
    builder_.CreateCondBr(builder_.CreateICmpULT(index.ir, listCount(list.ir)), hit, miss);
    builder_.SetInsertPoint(hit);
    llvm::Value *loaded = builder_.CreateLoad(llvmType(element), listAt(list.ir, llvmType(element), index.ir));
    // 列表元素是借来的;Some 负载自己占一份引用,列表之后被释放也不影响它。
    if (managed) loaded = copyValue(loaded, element);
    llvm::Value *some = llvm::Constant::getNullValue(llvmType(e.ty));
    some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0);
    some = builder_.CreateInsertValue(some, loaded, 1);
    auto *hitEnd = builder_.GetInsertBlock(); builder_.CreateBr(done);
    builder_.SetInsertPoint(miss);
    auto *none = llvm::Constant::getNullValue(llvmType(e.ty));
    auto *missEnd = builder_.GetInsertBlock(); builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
    auto *phi = builder_.CreatePHI(llvmType(e.ty), 2);
    phi->addIncoming(some, hitEnd); phi->addIncoming(none, missEnd);
    return phi;
  }
  if (name == "list_append" || name == "list_set") {
    const Ty &element = *e.ty.element;
    auto source = emitValue(e.argAt(0));
    llvm::Value *index = nullptr;
    if (name == "list_set") index = emitArgument(e.argAt(1)).ir;
    auto item = emitArgument(e.argAt(name == "list_set" ? 2 : 1));
    auto *itemAt = valueAddress(item, "list.item");
    auto *owned = takeUpdateSource(e, source);
    auto *heap = llvm::ConstantInt::get(i32_, listHeapType(element));
    auto *size = llvm::ConstantExpr::getSizeOf(element.isUnit() ? i8_ : llvmType(element));
    llvm::Value *updated;
    if (name == "list_set") updated = builder_.CreateCall(mod_.getFunction("thesis_list_set_take"),
        {owned, index, heap, size, itemAt}, "list.updated");
    else updated = builder_.CreateCall(mod_.getFunction("thesis_list_append_take"),
        {owned, heap, size, itemAt}, "list.updated");
    noteReleaseEffect();
    return updated;
  }
  return emitBoxedBuiltin(e, name);
}

}  // namespace thesis::emit_detail
