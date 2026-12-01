// Expression dispatch, scalar values and conditional expressions.
#include "thesis/emit_internal.h"
#include "thesis/sized_types.h"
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
/* 表达式                                                              */
/* ==================================================================== */

llvm::Value *Emitter::emitExprRaw(const Expr &e) {
  if (e.ty.kind == Ty::Option && (e.resultTag == 2 || e.resultTag == -2)) {
    llvm::Value *value = llvm::Constant::getNullValue(llvmType(e.ty));
    if (e.resultTag == 2) {
      llvm::Value *payload = take(emitValue(e.argAt(0)));
      value = builder_.CreateInsertValue(value, llvm::ConstantInt::get(i8_, 1), 0);
      if (!e.ty.element->isUnit()) value = builder_.CreateInsertValue(value, payload, 1);
    }
    return ownedResult(value, e.ty);
  }
  switch (e.kind) {
    case ExprKind::Int:
      return llvm::ConstantInt::get(i64_, static_cast<uint64_t>(e.intValue), true);
    case ExprKind::Float:
      return llvm::ConstantFP::get(doubleTy_, e.floatValue);
    case ExprKind::Text:
      return immortalResult(stringConstant(e.text), e.ty);
    case ExprKind::Bool:
      return llvm::ConstantInt::get(i1_, e.boolValue ? 1 : 0);
    case ExprKind::Unit:
      return nullptr;
    case ExprKind::List:
      return emitList(e);
    case ExprKind::Tuple: {
      // 逐个 `insertvalue` 造结构体。字段自己带所有权：`take` 把每个字段的
      // 那一份引用搬进元组，元组值本身再由调用点决定是拥有还是借用。
      llvm::Value *value = llvm::UndefValue::get(llvmType(e.ty));
      for (size_t i = 0; i < e.children.size(); ++i) {
        llvm::Value *field = take(emitValue(e.childAt(i)));
        if (e.ty.fields[i].isUnit())
          field = llvm::Constant::getNullValue(i8_);
        value = builder_.CreateInsertValue(value, field, static_cast<unsigned>(i));
      }
      return ownedResult(value, e.ty);
    }
    case ExprKind::Ident:
      return globals_.count(e.text) ? immortalResult(emitIdentValue(e), e.ty)
          : borrowedResult(emitIdentValue(e), e.ty, scope_.count(e.text));
    case ExprKind::Unary:
      return emitUnary(e);
    case ExprKind::Binary:
      return emitBinary(e);
    case ExprKind::Call:
      return emitCall(e);
    case ExprKind::Field:
      return emitField(e);
    case ExprKind::Closure:
      return emitClosure(e);
    case ExprKind::Assign:
      emitAssign(e);
      return nullptr;
    case ExprKind::Template:
      return emitTemplate(e);
    case ExprKind::Proj:
      return emitProj(e);
    case ExprKind::When:
      return emitWhen(e);
    case ExprKind::Match:
      return emitMatch(e);
    case ExprKind::While:
    case ExprKind::For:
      emitLoop(e);
      return nullptr;
    case ExprKind::Break:
    case ExprKind::Continue:
      emitStmt(e);
      return nullptr;
    case ExprKind::Block:
      emitBlock(e);
      return nullptr;
    case ExprKind::Bind:
      emitBind(e);
      return nullptr;
    case ExprKind::Spawn:
      // 6.1：启动任务，值是不透明句柄（`Task<T>` = ptr）。
      return emitSpawn(e);
  }
  bug("没有处理的表达式种类");
}

llvm::Value *Emitter::emitIdentValue(const Expr &e) {
  // 可写名字的权威值只在栈槽里:每条引用都发一条新的 load。
  // `scope_` 里那条是声明时拍下的快照,赋完值还指着旧值 —— 这就是「可赋值」
  // 引进之后最容易写错的一处。
  auto slot = slots_.find(e.text);
  if (slot != slots_.end()) {
    const Ty ty = slotTy_.count(e.text) ? slotTy_[e.text] : e.ty;
    if (llvmType(ty) == voidTy_) return nullptr;
    return builder_.CreateLoad(llvmType(ty), slot->second, e.text);
  }
  auto it = scope_.find(e.text);
  if (it != scope_.end()) return it->second;
  auto g = globals_.find(e.text);
  if (g != globals_.end()) {
    return builder_.CreateLoad(g->second->getValueType(), g->second, e.text);
  }
  bug("没有定义的值 " + e.text);
}

llvm::Value *Emitter::emitBinary(const Expr &e) {
  const std::string &op = e.text;
  // `and` / `or` 用两块 + phi 做真正的短路:右边只在需要时求值。
  if (op == "and" || op == "or") {
    llvm::Value *lhs = emitExpr(e.childAt(0));
    llvm::BasicBlock *here = builder_.GetInsertBlock();
    llvm::Function *fn = here->getParent();
    llvm::BasicBlock *rhs = llvm::BasicBlock::Create(ctx_, nextLabel(op + ".rhs"), fn);
    llvm::BasicBlock *join = llvm::BasicBlock::Create(ctx_, nextLabel(op + ".join"), fn);
    if (op == "and") {
      builder_.CreateCondBr(lhs, rhs, join);
    } else {
      builder_.CreateCondBr(lhs, join, rhs);
    }
    builder_.SetInsertPoint(rhs);
    llvm::Value *right = emitExpr(e.childAt(1));
    llvm::BasicBlock *rhsEnd = builder_.GetInsertBlock();
    builder_.CreateBr(join);
    builder_.SetInsertPoint(join);
    llvm::PHINode *phi = builder_.CreatePHI(i1_, 2, op);
    phi->addIncoming(lhs, here);
    phi->addIncoming(right, rhsEnd);
    return phi;
  }

  const Ty lt = e.childAt(0).ty;
  EmitValue leftValue = emitValue(e.childAt(0));
  llvm::Value *l = leftValue.ir;
  llvm::Value *r = emitExpr(e.childAt(1));
  if (op == "+" && lt.kind == Ty::Text) {
    // `s = s + x` 与链式拼接（ROADMAP 2.4）：左边那一份所有权如果只握在
    // 我们自己手里（赋值移交的槽，或者本表达式里刚拼出来的临时值），就把
    // 它移进追加调用 —— 容量够就地长大，循环里的拼接因此是摊销线性的。
    // 运行期仍然要查一次引用计数（`thesis_text_append_take`）：拿不准就另分配。
    const bool transferSlot = assignmentTransfer_.update == &e.childAt(0);
    if (transferSlot || leftValue.ownership == Ownership::OwnedTemp) {
      llvm::Value *owned = transferSlot ? takeUpdateSource(e.childAt(0), leftValue) : take(leftValue);
      return ownedResult(builder_.CreateCall(
          runtimeFn("thesis_text_append_take", llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false)),
          {owned, r}, "text.append"), e.ty);
    }
    llvm::Function *concat = mod_.getFunction("thesis_concat");
    if (concat == nullptr) bug("运行时还没有发 thesis_concat");
    return ownedResult(builder_.CreateCall(concat, {l, r}, "concat"), e.ty);
  }
  if (op == "==" || op == "!=") {
    // Both operands were evaluated exactly once above; helpers only borrow them.
    llvm::Value *same = llvm::ConstantInt::getTrue(ctx_);
    if (!lt.isUnit()) same = builder_.CreateCall(equalityFor(lt), {l, r}, "equal");
    return op == "==" ? same : builder_.CreateNot(same, "not.equal");
  }
  if (lt.kind == Ty::Float) {
    if (op == "+") return builder_.CreateFAdd(l, r, "float.add");
    if (op == "-") return builder_.CreateFSub(l, r, "float.sub");
    if (op == "*") return builder_.CreateFMul(l, r, "float.mul");
    if (op == "/") return builder_.CreateFDiv(l, r, "float.div");
    if (op == "<") return builder_.CreateFCmpOLT(l, r, "float.lt");
    if (op == "<=") return builder_.CreateFCmpOLE(l, r, "float.le");
    if (op == ">") return builder_.CreateFCmpOGT(l, r, "float.gt");
    if (op == ">=") return builder_.CreateFCmpOGE(l, r, "float.ge");
    bug("unsupported Float binary operator " + op);
  }
  if (lt.kind == Ty::Sized) {
    // 定宽标量：**先在 i64 / double 里算，再截回原宽度**。
    // 截断就是回绕，和 `Int` 的 wrapping 语义一致；这样加、减、乘、除都只有一条
    // 实现路径，不必为每个宽度各写一遍。比较用扩展后的值（`sext` / `zext`
    // 都保序），所以有符号/无符号各自正确。
    const SizedTypeInfo *info = findSizedType(lt.enumName);
    if (info == nullptr) bug("unregistered sized type " + lt.enumName);
    llvm::Type *narrow = llvmType(lt);
    if (info->floating) {
      if (op == "+") return builder_.CreateFAdd(l, r, "f32.add");
      if (op == "-") return builder_.CreateFSub(l, r, "f32.sub");
      if (op == "*") return builder_.CreateFMul(l, r, "f32.mul");
      if (op == "/") return builder_.CreateFDiv(l, r, "f32.div");
      if (op == "<") return builder_.CreateFCmpOLT(l, r, "f32.lt");
      if (op == "<=") return builder_.CreateFCmpOLE(l, r, "f32.le");
      if (op == ">") return builder_.CreateFCmpOGT(l, r, "f32.gt");
      if (op == ">=") return builder_.CreateFCmpOGE(l, r, "f32.ge");
      bug("unsupported F32 binary operator " + op);
    }
    const bool signedValue = info->isSigned;
    llvm::Value *pl = signedValue ? builder_.CreateSExt(l, i64_, "sized.sext.l")
                                  : builder_.CreateZExt(l, i64_, "sized.zext.l");
    llvm::Value *pr = signedValue ? builder_.CreateSExt(r, i64_, "sized.sext.r")
                                  : builder_.CreateZExt(r, i64_, "sized.zext.r");
    if (op == "<" || op == "<=" || op == ">" || op == ">=") {
      llvm::CmpInst::Predicate p =
          signedValue ? (op == "<" ? llvm::CmpInst::ICMP_SLT : op == "<=" ? llvm::CmpInst::ICMP_SLE
                                    : op == ">" ? llvm::CmpInst::ICMP_SGT : llvm::CmpInst::ICMP_SGE)
                      : (op == "<" ? llvm::CmpInst::ICMP_ULT : op == "<=" ? llvm::CmpInst::ICMP_ULE
                                    : op == ">" ? llvm::CmpInst::ICMP_UGT : llvm::CmpInst::ICMP_UGE);
      return builder_.CreateICmp(p, pl, pr, "sized.cmp");
    }
    if (op == "/" || op == "%") {
      // 除以零仍然是陷阱（和 `Int` 同一条）；`MIN / -1` 在扩展后的 i64 里不会溢出，
      // 截回去自然回绕，所以不需要额外守卫。
      llvm::Function *fn = builder_.GetInsertBlock()->getParent();
      auto *failed = llvm::BasicBlock::Create(ctx_, "sized.div0", fn);
      auto *ok = llvm::BasicBlock::Create(ctx_, "sized.div.ok", fn);
      builder_.CreateCondBr(builder_.CreateICmpEQ(pr, llvm::ConstantInt::get(i64_, 0)), failed, ok);
      builder_.SetInsertPoint(failed);
      if (llvm::Function *trap = mod_.getFunction("thesis_trap")) {
        builder_.CreateCall(trap, {rawStringConstant("除以零"), rawStringConstant(embeddedFile()),
            llvm::ConstantInt::get(i64_, static_cast<long long>(e.line)),
            rawStringConstant(currentFunction_.empty() ? std::string("main") : currentFunction_)});
      } else {
        builder_.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(&mod_, llvm::Intrinsic::trap));
      }
      builder_.CreateUnreachable();
      builder_.SetInsertPoint(ok);
      llvm::Value *quotient = signedValue ? (op == "/" ? builder_.CreateSDiv(pl, pr, "sized.div")
                                                       : builder_.CreateSRem(pl, pr, "sized.rem"))
                                          : (op == "/" ? builder_.CreateUDiv(pl, pr, "sized.div")
                                                       : builder_.CreateURem(pl, pr, "sized.rem"));
      return builder_.CreateTrunc(quotient, narrow, "sized.wrap");
    }
    llvm::Value *computed = op == "+" ? builder_.CreateAdd(pl, pr, "sized.add")
                           : op == "-" ? builder_.CreateSub(pl, pr, "sized.sub")
                           : op == "*" ? builder_.CreateMul(pl, pr, "sized.mul")
                                       : nullptr;
    if (computed == nullptr) bug("unsupported sized integer operator " + op);
    return builder_.CreateTrunc(computed, narrow, "sized.wrap");
  }
  if (lt.kind == Ty::Decimal) {
    // 四则与比较全部走运行期的原语：算数在 `runtime/numeric_ops.h`，前端常量求值
    // 用的是同一份。溢出和除零都是**运行期陷阱**。
    //
    // **全部走指针**：MSVC 对 16 字节结构体的返回值用隐藏指针 ABI，和 LLVM 的
    // 默认约定对不上（本包踩过：调用点直接段错误）。所以每个操作数落到栈上再
    // 传地址，结果也从 `out` 参数写回来。
    auto address = [&](llvm::Value *value, const char *name) {
      auto *slot = createEntryAlloca(decimalTy_, name);
      builder_.CreateStore(value, slot);
      return slot;
    };
    if (op == "<" || op == "<=" || op == ">" || op == ">=") {
      // Decimal 是 `{lo, hi}` 的二补码 128 位纯值。比较按「hi 有符号、
      // lo 无符号」拼出 128 位序：不需要落栈，也不需要调用运行期原语。
      auto *llo = builder_.CreateExtractValue(l, 0, "decimal.lo.l");
      auto *lhi = builder_.CreateExtractValue(l, 1, "decimal.hi.l");
      auto *rlo = builder_.CreateExtractValue(r, 0, "decimal.lo.r");
      auto *rhi = builder_.CreateExtractValue(r, 1, "decimal.hi.r");
      auto *hiEqual = builder_.CreateICmpEQ(lhi, rhi, "decimal.hi.eq");
      auto *hiLess = builder_.CreateICmpSLT(lhi, rhi, "decimal.hi.lt");
      auto *hiGreater = builder_.CreateICmpSGT(lhi, rhi, "decimal.hi.gt");
      auto *loLess = builder_.CreateICmpULT(llo, rlo, "decimal.lo.lt");
      auto *loGreater = builder_.CreateICmpUGT(llo, rlo, "decimal.lo.gt");
      if (op == "<") return builder_.CreateOr(hiLess, builder_.CreateAnd(hiEqual, loLess), "decimal.lt");
      if (op == ">") return builder_.CreateOr(hiGreater, builder_.CreateAnd(hiEqual, loGreater), "decimal.gt");
      auto *sameOrLess = builder_.CreateOr(loLess,
          builder_.CreateICmpEQ(llo, rlo, "decimal.lo.eq"), "decimal.lo.le");
      auto *sameOrGreater = builder_.CreateOr(loGreater,
          builder_.CreateICmpEQ(llo, rlo, "decimal.lo.eq2"), "decimal.lo.ge");
      if (op == "<=") return builder_.CreateOr(hiLess, builder_.CreateAnd(hiEqual, sameOrLess), "decimal.le");
      return builder_.CreateOr(hiGreater, builder_.CreateAnd(hiEqual, sameOrGreater), "decimal.ge");
    }
    const char *name = nullptr;
    if (op == "+") name = "thesis_decimal_add";
    else if (op == "-") name = "thesis_decimal_sub";
    else if (op == "*") name = "thesis_decimal_mul";
    else if (op == "/") name = "thesis_decimal_div";
    if (name == nullptr) bug("unsupported Decimal binary operator " + op);
    auto *out = createEntryAlloca(decimalTy_, "decimal.result");
    auto *fn = runtimeFn(name, llvm::FunctionType::get(voidTy_, {ptr_, ptr_, ptr_}, false));
    builder_.CreateCall(fn, {address(l, "decimal.a"), address(r, "decimal.b"), out});
    return builder_.CreateLoad(decimalTy_, out, "decimal.value");
  }
  if (op == "<" || op == "<=" || op == ">" || op == ">=") {
    if (lt.kind == Ty::Text) {
      llvm::Function *cmp = runtimeFn("thesis_text_compare",
                                      llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
      llvm::Value *c = builder_.CreateCall(cmp, {l, r}, "text.cmp");
      llvm::Value *zero = llvm::ConstantInt::get(i64_, 0);
      llvm::CmpInst::Predicate p = op == "<"   ? llvm::CmpInst::ICMP_SLT
                                   : op == "<=" ? llvm::CmpInst::ICMP_SLE
                                   : op == ">"  ? llvm::CmpInst::ICMP_SGT
                                                : llvm::CmpInst::ICMP_SGE;
      return builder_.CreateICmp(p, c, zero, "text.rel");
    }
    llvm::CmpInst::Predicate p = op == "<"   ? llvm::CmpInst::ICMP_SLT
                                 : op == "<=" ? llvm::CmpInst::ICMP_SLE
                                 : op == ">"  ? llvm::CmpInst::ICMP_SGT
                                              : llvm::CmpInst::ICMP_SGE;
    return builder_.CreateICmp(p, l, r, op);
  }
  // 算术:Int 溢出是 wrapping —— 没有 nsw,溢出静默回绕,和「错误是值」
  // 那条语言立场一致(溢出不是错误)。
  if (op == "+") return builder_.CreateAdd(l, r, "add");
  if (op == "-") return builder_.CreateSub(l, r, "sub");
  if (op == "*") return builder_.CreateMul(l, r, "mul");
  if (op == "/" || op == "%") {
    // ponytail: zero is a fatal trap, not an implicit Result; a checked division
    // API needs a named error type and explicit caller handling first.
    llvm::Function *fn = builder_.GetInsertBlock()->getParent();
    auto *failed = llvm::BasicBlock::Create(ctx_, "div.zero", fn);
    auto *ok = llvm::BasicBlock::Create(ctx_, "div.ok", fn);
    builder_.CreateCondBr(builder_.CreateICmpEQ(r, llvm::ConstantInt::get(i64_, 0)), failed, ok);
    builder_.SetInsertPoint(failed);
    if (llvm::Function *trap = mod_.getFunction("thesis_trap")) {
      builder_.CreateCall(trap, {rawStringConstant("除以零"), rawStringConstant(embeddedFile()),
          llvm::ConstantInt::get(i64_, static_cast<long long>(e.line)),
          rawStringConstant(currentFunction_.empty() ? std::string("main") : currentFunction_)});
    } else {
      builder_.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(&mod_, llvm::Intrinsic::trap));
    }
    builder_.CreateUnreachable();
    builder_.SetInsertPoint(ok);
    // LLVM sdiv AND srem are undefined for MIN / -1. Use MIN / 1 instead:
    // quotient wraps to MIN and remainder is zero, without executing unsafe IR.
    llvm::Value *overflow = builder_.CreateAnd(
        builder_.CreateICmpEQ(l, llvm::ConstantInt::get(ctx_, llvm::APInt::getSignedMinValue(64))),
        builder_.CreateICmpEQ(r, llvm::ConstantInt::getSigned(i64_, -1)), "div.overflow");
    llvm::Value *divisor = builder_.CreateSelect(overflow, llvm::ConstantInt::get(i64_, 1), r, "div.safe");
    return op == "/" ? builder_.CreateSDiv(l, divisor, "div") : builder_.CreateSRem(l, divisor, "rem");
  }
  bug("没有处理的二元运算符 " + op);
}

llvm::Value *Emitter::emitUnary(const Expr &e) {
  llvm::Value *v = emitExpr(e.childAt(0));
  // 不加 nsw:`Int` 的溢出语义是 wrapping(见上面二元算术的注释)。
  // `nsw` 会把溢出变成 poison/UB,`-INT64_MIN` 在 -O2 下可能被折叠成任意值。
  if (e.text == "-") {
    if (e.ty.kind == Ty::Float) return builder_.CreateFNeg(v, "float.neg");
    if (e.ty.kind == Ty::Sized) {
      const SizedTypeInfo *info = findSizedType(e.ty.enumName);
      if (info == nullptr) bug("unregistered sized type " + e.ty.enumName);
      if (info->floating) return builder_.CreateFNeg(v, "f32.neg");
      // 取负同样「扩展、取负、截回」：`-INT8_MIN` 截回 8 位之后仍是 INT8_MIN。
      llvm::Value *wide = info->isSigned ? builder_.CreateSExt(v, i64_, "sized.neg.sext")
                                         : builder_.CreateZExt(v, i64_, "sized.neg.zext");
      return builder_.CreateTrunc(builder_.CreateNeg(wide, "sized.neg"), llvmType(e.ty), "sized.neg.wrap");
    }
    if (e.ty.kind == Ty::Decimal) {
      // 取负走运行期原语，理由同二元算术：`Decimal` 的 16 字节返回值必须走指针。
      auto *slot = createEntryAlloca(decimalTy_, "decimal.neg.arg");
      builder_.CreateStore(v, slot);
      auto *out = createEntryAlloca(decimalTy_, "decimal.neg.out");
      auto *fn = runtimeFn("thesis_decimal_negate",
          llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false));
      builder_.CreateCall(fn, {slot, out});
      return builder_.CreateLoad(decimalTy_, out, "decimal.negated");
    }
    return builder_.CreateNeg(v, "neg");
  }
  if (e.text == "not") return builder_.CreateNot(v, "not");
  bug("没有处理的一元运算符 " + e.text);
}

llvm::Value *Emitter::emitField(const Expr &e) {
  // `E.V` 是个常量:编号加零负载。字段由 `E.V(args)` 那条路径填。
  const Expr &target = e.childAt(0);
  if (target.kind != ExprKind::Ident) bug("枚举变体路径的左边不是类型名");
  const EnumLayout &layout = layoutOf(target.text);
  auto tag = layout.tags.find(e.text);
  if (tag == layout.tags.end()) bug("没有编号的变体 " + target.text + "." + e.text);
  llvm::Value *v = llvm::UndefValue::get(layout.type);
  v = builder_.CreateInsertValue(v, llvm::ConstantInt::get(i64_, tag->second), 0, "variant");
  v = builder_.CreateInsertValue(v, llvm::Constant::getNullValue(slotType(target.text)), 1,
                                 "variant");
  return immortalResult(v, e.ty);
}

llvm::Value *Emitter::emitProj(const Expr &e) {
  // `x.f`:推断层把字段下标写在 `intValue` 上,这里直接用,不再查名字表。
  llvm::Value *base = emitExpr(e.childAt(0));
  const EnumLayout &layout = layoutOf(e.childAt(0).ty.enumName);
  // Keep the 1.5 single-variant and declaration-index checks; unwrap only fields
  // explicitly marked boxed, never arbitrary pointer-typed fields.
  (void)fieldIndex(e, layout);
  auto *value = fieldValue(builder_, base, e.childAt(0).ty.enumName,
      layout.fields.begin()->first, static_cast<size_t>(e.intValue));
  return ownedResult(copyValue(value, e.ty), e.ty);
}

llvm::Value *Emitter::emitList(const Expr &e) {
  const Ty &type = e.ty;
  if (e.children.empty()) return immortalResult(emptyListConstant(), type);
  const Ty &element = *type.element;
  llvm::Type *itemTy = element.isUnit() ? i8_ : llvmType(element);
  auto *list = builder_.CreateCall(mod_.getFunction("thesis_list_alloc"),
      {llvm::ConstantInt::get(i32_, listHeapType(element)),
       llvm::ConstantInt::get(i64_, e.children.size()), llvm::ConstantExpr::getSizeOf(itemTy)}, "list");
  EmitValue result = trackOwned(list, type);
  const bool managedElements = needsRc(element);
  llvm::Value *data = listData(list);
  llvm::Value *countAt = list;
  // Keep large, pure integer literals as compact read-only data rather than a
  // giant straight-line store sequence for LLVM's scalar memory passes.
  if (!managedElements && element.kind == Ty::Int && e.children.size() >= 64 &&
      std::all_of(e.children.begin(), e.children.end(),
                  [](const Expr &child) { return child.kind == ExprKind::Int; })) {
    std::vector<uint64_t> words;
    words.reserve(e.children.size());
    for (const Expr &child : e.children) words.push_back(static_cast<uint64_t>(child.intValue));
    auto *literal = llvm::ConstantDataArray::get(ctx_, llvm::ArrayRef<uint64_t>(words));
    auto *source = new llvm::GlobalVariable(mod_, literal->getType(), true,
        llvm::GlobalValue::PrivateLinkage, literal, ".list.literal");
    source->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
    source->setAlignment(llvm::Align(8));
    builder_.CreateMemCpy(data, llvm::Align(8), source, llvm::Align(8),
        static_cast<uint64_t>(words.size()) * uint64_t{8});
    builder_.CreateStore(llvm::ConstantInt::get(i64_, words.size()), countAt);
    return publish(result);
  }
  for (size_t i = 0; i < e.children.size(); ++i) {
    auto value = emitValue(e.childAt(i));
    llvm::Value *item = element.isUnit() ? llvm::ConstantInt::get(i8_, 0) : take(value);
    auto *at = builder_.CreateGEP(itemTy, data, llvm::ConstantInt::get(i64_, i));
    builder_.CreateStore(item, at);
    // Only managed elements require a progressively initialized ownership prefix.
    if (managedElements) builder_.CreateStore(llvm::ConstantInt::get(i64_, i + 1), countAt);
  }
  if (!managedElements)
    builder_.CreateStore(llvm::ConstantInt::get(i64_, e.children.size()), countAt);
  return publish(result);
}

llvm::Value *Emitter::emitTemplate(const Expr &e) {
  std::optional<EmitValue> accumulator; size_t index = 0;
  for (const TemplatePart &part : e.parts) {
    if (!part.isExpr && part.text.empty()) continue;
    EmitValue piece = part.isExpr ? emitValue(e.childAt(index++))
        : EmitValue{stringConstant(part.text), Ty(Ty::Text), Ownership::Immortal, 0, true};
    if (!accumulator) accumulator = piece;
    else accumulator = trackOwned(builder_.CreateCall(mod_.getFunction("thesis_concat"),
        {accumulator->ir, piece.ir}, "concat"), e.ty);
  }
  if (!accumulator) return immortalResult(stringConstant(""), e.ty);
  return publish(*accumulator);
}

llvm::Value *Emitter::emitWhen(const Expr &e) {
  const Ty &type = e.ty; bool managed = needsRc(type);
  const TempId result = managed ? createJoinRoot(type) : 0;
  auto *fn = builder_.GetInsertBlock()->getParent();
  auto *end = llvm::BasicBlock::Create(ctx_, nextLabel("when.end"), fn);
  std::vector<std::pair<llvm::Value *, llvm::BasicBlock *>> incoming;
  for (size_t i = 0; i < e.whenArms.size(); ++i) {
    const auto &arm = e.whenArms[i];
    auto *hit = llvm::BasicBlock::Create(ctx_, nextLabel("when.hit"), fn);
    llvm::BasicBlock *next = nullptr;
    if (arm.isOtherwise) builder_.CreateBr(hit);
    else {
      next = llvm::BasicBlock::Create(ctx_, nextLabel("when.next"), fn);
      beginLifetime(true); auto *condition = emitExpr(e.childAt(2 * i)); endLifetime();
      builder_.CreateCondBr(condition, hit, next);
    }
    builder_.SetInsertPoint(hit); pushScope(); beginLifetime(); beginLifetime(true);
    auto value = emitValue(e.childAt(2 * i + 1));
    if (!builder_.GetInsertBlock()->getTerminatorOrNull() && managed) storeRoot(result, value);
    endLifetime(); endLifetime(); popScope();
    if (!builder_.GetInsertBlock()->getTerminatorOrNull()) {
      if (!type.isUnit() && !managed) incoming.push_back({value.ir, builder_.GetInsertBlock()});
      builder_.CreateBr(end);
    }
    if (next) builder_.SetInsertPoint(next);
    else break;
  }
  if (!builder_.GetInsertBlock()->getTerminatorOrNull()) builder_.CreateUnreachable();
  builder_.SetInsertPoint(end);
  if (type.isUnit()) return nullptr;
  if (managed) return publish(loadRoot(result));
  auto *phi = builder_.CreatePHI(llvmType(type), incoming.size(), "when");
  for (const auto &entry : incoming) phi->addIncoming(entry.first, entry.second);
  return phi;
}

/// `match` 的被匹配值是不是「本函数的按值形参」。
///
/// 判据刻意窄到只看当前函数自己的形参：`scope_` 里参数登记成 `llvm::Argument`，
/// 而闭包捕获登记成从环境里 load 出来的值、`let` 绑定只在 `slots_` 里。同名
/// 的 `let` 会遮住形参，所以先查 `slots_`。形参不可赋值（`emitAssign` 只认
/// 槽），因此这份值在本次调用内不会变。
bool Emitter::borrowableMatchSubject(const Expr &e) const {
  if (e.kind != ExprKind::Ident) return false;
  if (slots_.count(e.text)) return false;
  auto it = scope_.find(e.text);
  return it != scope_.end() && it->second != nullptr && llvm::isa<llvm::Argument>(it->second);
}

llvm::Value *Emitter::emitMatch(const Expr &e) {
  const Ty &subjectTy = e.childAt(0).ty; const Ty &type = e.ty;
  auto subject = emitValue(e.childAt(0));
  // 被匹配值只有两种情况需要「本帧也持有一份」：表达式是临时值（已由
  // `emitValue` 发布所有权），或者它是一份借来的引用而所有权持有者可能先于
  // match 结束消失。按值形参不在此列：调用方把值按值交给我们，它自己的绑定/
  // 临时 root 活到帧出口 —— 一定晚于本次调用返回，而 match 的所有分支都在
  // 本次调用之内。所以形参被匹配时借它即可，不必 retain 一份再在出口 release
  // （递归树每节点因此少 1 次 40 字节拷贝与 2 次描述符间接调用）。
  if (subject.ownership == Ownership::Borrowed && !borrowableMatchSubject(e.childAt(0)))
    subject = trackOwned(copyValue(subject.ir, subjectTy), subjectTy);
  // 被匹配值仍然只是借来的（按值形参）：字段绑定也**只需要借**。值的主人 ——
  // 调用方那一份 —— 活得比整个 match 分支长，而真正的逃逸（返回、存进集合、
  // 交给被收养的形参）都会自己 `take()` 出一份引用（`take` 对 `Borrowed` 就是
  // `copyValue`）。所以这里不登记释放点：递归树每节点少一次深 retain 和一次
  // 深 release，而绑定仍然可以在分支里任意读。
  const bool borrowedSubject = subject.ownership == Ownership::Borrowed;
  const bool option = subjectTy.kind == Ty::Option, resultType = subjectTy.kind == Ty::Result;
  const bool builtin = option || resultType;
  const EnumLayout *layout = builtin ? nullptr : &layoutOf(subjectTy.enumName);
  auto *tag = builder_.CreateExtractValue(subject.ir, 0, "tag");
  auto *fn = builder_.GetInsertBlock()->getParent();
  auto *end = llvm::BasicBlock::Create(ctx_, nextLabel("match.end"), fn);
  bool managed = needsRc(type); TempId result = managed ? createJoinRoot(type) : 0;
  std::vector<llvm::BasicBlock *> arms; llvm::BasicBlock *otherwise = nullptr;
  for (const auto &arm : e.matchArms) {
    auto *block = llvm::BasicBlock::Create(ctx_, nextLabel("match.arm"), fn); arms.push_back(block);
    if (arm.isOtherwise) otherwise = block;
  }
  auto *miss = otherwise ? otherwise : llvm::BasicBlock::Create(ctx_, "match.miss", fn);
  auto *select = builder_.CreateSwitch(tag, miss, arms.size());
  for (size_t i = 0; i < arms.size(); ++i) if (!e.matchArms[i].isOtherwise) {
    const auto &arm = e.matchArms[i];
    long long number = option ? (arm.variant == "Some" ? 1 : 0)
        : resultType ? (arm.variant == "Ok" ? 1 : 0) : layout->tags.at(arm.variant);
    select->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(builtin ? i8_ : i64_, number)), arms[i]);
  }
  if (!otherwise) { builder_.SetInsertPoint(miss); builder_.CreateUnreachable(); }
  std::vector<std::pair<llvm::Value *, llvm::BasicBlock *>> incoming;
  for (size_t i = 0; i < arms.size(); ++i) {
    builder_.SetInsertPoint(arms[i]); pushScope(); beginLifetime();
    const auto &arm = e.matchArms[i];
    if (!arm.isOtherwise) {
      auto fields = option ? (arm.variant == "Some" ? std::vector<Ty>{*subjectTy.element} : std::vector<Ty>{})
          : resultType ? std::vector<Ty>{arm.variant == "Ok" ? *subjectTy.ok : *subjectTy.err}
          : layout->fields.at(arm.variant);
      for (size_t f = 0; f < arm.binders.size() && f < fields.size(); ++f) {
        if (arm.binders[f] == "_") continue;
        if (fields[f].isUnit()) { scope_[arm.binders[f]] = nullptr; slotTy_[arm.binders[f]] = fields[f]; continue; }
        llvm::Value *value = option ? builder_.CreateExtractValue(subject.ir, 1)
            : resultType ? builder_.CreateExtractValue(subject.ir, arm.variant == "Ok" ? 1 : 2)
            : fieldValue(builder_, subject.ir, subjectTy.enumName, arm.variant, f);
        auto *slot = createEntryAlloca(llvmType(fields[f]), arm.binders[f]);
        if (borrowedSubject) {
          builder_.CreateStore(value, slot);
        } else {
          registerOwnedSlot(slot, fields[f]);
          storeOwned(slot, fields[f], {value, fields[f], Ownership::Borrowed, 0, true});
        }
        slots_[arm.binders[f]] = slot; slotTy_[arm.binders[f]] = fields[f];
      }
    }
    beginLifetime(true); auto value = emitValue(e.childAt(i + 1));
    if (!builder_.GetInsertBlock()->getTerminatorOrNull() && managed) storeRoot(result, value);
    endLifetime(); endLifetime(); popScope();
    if (!builder_.GetInsertBlock()->getTerminatorOrNull()) {
      if (!type.isUnit() && !managed) incoming.push_back({value.ir, builder_.GetInsertBlock()});
      builder_.CreateBr(end);
    }
  }
  builder_.SetInsertPoint(end);
  if (type.isUnit()) return nullptr;
  if (managed) return publish(loadRoot(result));
  auto *phi = builder_.CreatePHI(llvmType(type), incoming.size(), "match");
  for (const auto &entry : incoming) phi->addIncoming(entry.first, entry.second);
  return phi;
}

}  // namespace thesis::emit_detail

