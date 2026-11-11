// Expression dispatch, scalar values and conditional expressions.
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
/* 表达式                                                              */
/* ==================================================================== */

llvm::Value *Emitter::emitExpr(const Expr &e) {
  if (e.ty.kind == Ty::Option && (e.resultTag == 2 || e.resultTag == -2)) {
    llvm::Value *value = llvm::Constant::getNullValue(llvmType(e.ty));
    if (e.resultTag == 2) {
      llvm::Value *payload = ownValue(emitExpr(e.argAt(0)), *e.ty.element);
      value = builder_.CreateInsertValue(value, llvm::ConstantInt::get(i8_, 1), 0);
      if (!e.ty.element->isUnit()) value = builder_.CreateInsertValue(value, payload, 1);
    }
    return value;
  }
  switch (e.kind) {
    case ExprKind::Int:
      return llvm::ConstantInt::get(i64_, static_cast<uint64_t>(e.intValue), true);
    case ExprKind::Text:
      return stringConstant(e.text);
    case ExprKind::Bool:
      return llvm::ConstantInt::get(i1_, e.boolValue ? 1 : 0);
    case ExprKind::Unit:
      return nullptr;
    case ExprKind::List:
      return emitList(e);
    case ExprKind::Ident:
      return emitIdentValue(e);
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
  llvm::Value *l = emitExpr(e.childAt(0));
  llvm::Value *r = emitExpr(e.childAt(1));
  if (op == "+" && lt.kind == Ty::Text) {
    llvm::Function *concat = mod_.getFunction("thesis_concat");
    if (concat == nullptr) bug("运行时还没有发 thesis_concat");
    return builder_.CreateCall(concat, {l, r}, "concat");
  }
  // 枚举比较只比编号:字段不参与比较(看签名只知道它是哪个枚举,不知道哪一支)。
  auto asInt = [&](llvm::Value *v, const Ty &t) -> llvm::Value * {
    if (v == nullptr) return nullptr;
    if (t.kind == Ty::Variant || t.kind == Ty::Payload) {
      return builder_.CreateExtractValue(v, 0, "tag");
    }
    if (t.kind == Ty::Bool && v->getType() != i64_) {
      return builder_.CreateZExt(v, i64_, "bool.wide");
    }
    return v;
  };

  if (op == "==" || op == "!=") {
    bool eq = op == "==";
    if (lt.kind == Ty::Text) {
      // 文本按内容比较,不按地址:两个相同内容要相等的字符串可能在不同地址上。
      llvm::Function *streq = runtimeFn("thesis_text_equal",
                                        llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
      llvm::Value *same = builder_.CreateCall(streq, {l, r}, "text.eq");
      llvm::Value *asBool = builder_.CreateICmpNE(same, llvm::ConstantInt::get(i64_, 0), "text.eqb");
      return eq ? asBool
                : builder_.CreateNot(asBool, "text.ne");
    }
    llvm::Value *li = asInt(l, lt);
    llvm::Value *ri = asInt(r, e.childAt(1).ty);
    if (li->getType() != ri->getType()) {
      if (li->getType() == i1_) ri = builder_.CreateICmpNE(ri, llvm::ConstantInt::get(i64_, 0));
      else if (ri->getType() == i1_) li = builder_.CreateICmpNE(li, llvm::ConstantInt::get(i64_, 0));
    }
    llvm::CmpInst::Predicate p = eq ? llvm::CmpInst::ICMP_EQ : llvm::CmpInst::ICMP_NE;
    return builder_.CreateICmp(p, li, ri, eq ? "eq" : "ne");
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
    builder_.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(&mod_, llvm::Intrinsic::trap));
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
  if (e.text == "-") return builder_.CreateNeg(v, "neg");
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
  return v;
}

llvm::Value *Emitter::emitProj(const Expr &e) {
  // `x.f`:推断层把字段下标写在 `intValue` 上,这里直接用,不再查名字表。
  llvm::Value *base = emitExpr(e.childAt(0));
  const EnumLayout &layout = layoutOf(e.childAt(0).ty.enumName);
  llvm::Value *payload = builder_.CreateExtractValue(base, 1, "payload");
  // 负载是同构结构体 `{ i64, fields... }`;字段从下标 1 开始。
  return builder_.CreateExtractValue(payload, fieldIndex(e, layout), e.text);
}

llvm::Value *Emitter::emitList(const Expr &e) {
  const Ty ty = e.hasTy ? e.ty : Ty::emptyList();
  const Ty elem = (ty.element != nullptr && !ty.elementUnknown) ? *ty.element : Ty(Ty::Int);
  llvm::Type *elemTy = llvmType(elem);
  const size_t n = e.children.size();
  llvm::Value *count = llvm::ConstantInt::get(i64_, n);
  llvm::Value *buffer = llvm::Constant::getNullValue(ptr_);
  if (n > 0) {
    llvm::Function *alloc = mod_.getFunction("thesis_list_new");
    if (alloc == nullptr) bug("运行时还没有发 thesis_list_new");
    llvm::Constant *elemSize = llvm::ConstantExpr::getSizeOf(elemTy);
    buffer = builder_.CreateCall(alloc, {count, elemSize, listElemKind(elem)}, "list.buf");
    // `[a, b, c]` 发一次 malloc,再逐元素 store。
    // 每个元素在存进去之前 own 一次(R2):缓冲区活得比求值临时值久。
    llvm::Value *ptr = buffer;
    for (size_t i = 0; i < n; ++i) {
      llvm::Value *raw = emitExpr(e.childAt(i));
      llvm::Value *item = ownValue(raw, elem);
      llvm::Value *at = builder_.CreateGEP(
          elemTy, ptr, llvm::ConstantInt::get(i64_, i), "list.at");
      builder_.CreateStore(item, at);
    }
  }
  llvm::Value *out = llvm::UndefValue::get(listTy_);
  out = builder_.CreateInsertValue(out, count, 0, "list.len");
  out = builder_.CreateInsertValue(out, buffer, 1, "list.data");
  return out;
}

llvm::Value *Emitter::emitTemplate(const Expr &e) {
  // 按 TemplatePart 的原始顺序拼接:文本段和表达式段不能分开两趟处理。
  llvm::Value *acc = nullptr;
  size_t exprIdx = 0;
  for (const TemplatePart &part : e.parts) {
    llvm::Value *piece = part.isExpr ? emitExpr(e.childAt(exprIdx++))
                                     : stringConstant(part.text);
    acc = acc == nullptr ? piece
                         : builder_.CreateCall(mod_.getFunction("thesis_concat"),
                                               {acc, piece}, "concat");
  }
  return acc == nullptr ? stringConstant("") : acc;
}

llvm::Value *Emitter::emitWhen(const Expr &e) {
  const Ty ty = e.hasTy ? e.ty : Ty(Ty::Unit);
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("when.end"), fn);
  struct Incoming { llvm::Value *value; llvm::BasicBlock *block; Ty type; };
  std::vector<Incoming> incoming;
  llvm::BasicBlock *current = builder_.GetInsertBlock();

  for (size_t i = 0; i < e.whenArms.size(); ++i) {
    const Expr::WhenArm &arm = e.whenArms[i];
    llvm::BasicBlock *hit = llvm::BasicBlock::Create(ctx_, nextLabel("when.hit"), fn);
    if (arm.isOtherwise) {
      if (current->getTerminatorOrNull() == nullptr) {
        builder_.SetInsertPoint(current);
        builder_.CreateBr(hit);
      }
      builder_.SetInsertPoint(hit);
      llvm::Value *value = emitExpr(e.childAt(2 * i + 1));
      llvm::BasicBlock *valueEnd = builder_.GetInsertBlock();
      if (valueEnd->getTerminatorOrNull() == nullptr) {
        if (!ty.isUnit() && value != nullptr) incoming.push_back({coerceSlot(value, e.childAt(2*i+1).ty, ty), valueEnd, ty});
        builder_.CreateBr(end);
      }
      current = end;
      break;
    }

    llvm::BasicBlock *next = llvm::BasicBlock::Create(ctx_, nextLabel("when.next"), fn);
    builder_.SetInsertPoint(current);
    llvm::Value *condition = emitExpr(e.childAt(2 * i));
    llvm::BasicBlock *conditionEnd = builder_.GetInsertBlock();
    if (conditionEnd->getTerminatorOrNull() == nullptr)
      builder_.CreateCondBr(condition, hit, next);
    builder_.SetInsertPoint(hit);
    llvm::Value *value = emitExpr(e.childAt(2 * i + 1));
    llvm::BasicBlock *valueEnd = builder_.GetInsertBlock();
    if (valueEnd->getTerminatorOrNull() == nullptr) {
      if (!ty.isUnit() && value != nullptr) incoming.push_back({coerceSlot(value, e.childAt(2*i+1).ty, ty), valueEnd, ty});
      builder_.CreateBr(end);
    }
    current = next;
  }

  // Type checking guarantees an otherwise arm. Keep malformed ASTs verifiable too.
  if (current != end && current->getTerminatorOrNull() == nullptr) builder_.SetInsertPoint(current), builder_.CreateBr(end);
  builder_.SetInsertPoint(end);
  if (ty.isUnit()) return nullptr;
  llvm::PHINode *phi = builder_.CreatePHI(llvmType(ty), incoming.size(), "when");
  for (const auto &entry : incoming)
    phi->addIncoming(entry.value, entry.block);
  return phi;
}

llvm::Value *Emitter::emitMatch(const Expr &e) {
  // `match` 拆开带字段的变体:按 tag 走 switch,每支把字段绑到名字上,
  // 最后 phi 归一 —— 和 `when` 是同一套形状,只是条件换成编号。
  const Ty subjTy = e.childAt(0).ty;
  const bool option = subjTy.kind == Ty::Option;
  // `Result` 的布局是 `{ i8 tag, 值槽 }`,tag 1 = Ok、0 = Err(见 emitCtor)。
  // 和 Option 一样没有 EnumLayout,所以分支编号和字段类型在这里直接给。
  const bool isResult = subjTy.kind == Ty::Result;
  const bool builtin = option || isResult;
  const EnumLayout *layout = builtin ? nullptr : &layoutOf(subjTy.enumName);
  llvm::Value *subject = emitExpr(e.childAt(0));
  llvm::Value *tag = builder_.CreateExtractValue(subject, 0, "tag");
  // 带字段的值要能读字段,所以放一份到栈槽里,再按字段下标取。
  llvm::AllocaInst *subjSlot = createEntryAlloca(llvmType(subjTy), "match.subject");
  builder_.CreateStore(subject, subjSlot);

  const Ty ty = e.hasTy ? e.ty : Ty(Ty::Unit);
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("match.end"), fn);
  std::vector<std::pair<llvm::BasicBlock *, int>> cases;
  llvm::BasicBlock *otherwise = nullptr;
  std::vector<llvm::BasicBlock *> arms;
  for (size_t i = 0; i < e.matchArms.size(); ++i) {
    const MatchArm &arm = e.matchArms[i];
    llvm::BasicBlock *bb = llvm::BasicBlock::Create(ctx_, nextLabel("match.arm"), fn);
    arms.push_back(bb);
    if (arm.isOtherwise) {
      otherwise = bb;
    } else {
      const int tagValue = option ? (arm.variant == "Some" ? 1 : 0)
          : isResult ? (arm.variant == "Ok" ? 1 : 0)
          : static_cast<int>(layout->tags.at(arm.variant));
      cases.push_back({bb, tagValue});
    }
  }
  llvm::BasicBlock *miss = otherwise != nullptr
                              ? otherwise
                              : llvm::BasicBlock::Create(ctx_, nextLabel("match.miss"), fn);
  llvm::SwitchInst *sw = builder_.CreateSwitch(tag, miss, cases.size());
  for (const auto &c : cases) sw->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(builtin ? i8_ : i64_, c.second)), c.first);
  if (otherwise == nullptr) {
    builder_.SetInsertPoint(miss);
    builder_.CreateUnreachable();
  }

  llvm::PHINode *phi = ty.isUnit() ? nullptr : llvm::PHINode::Create(llvmType(ty), 0, "match");
  if (phi != nullptr) phi->insertInto(end, end->end());
  for (size_t i = 0; i < e.matchArms.size(); ++i) {
    const MatchArm &arm = e.matchArms[i];
    builder_.SetInsertPoint(arms[i]);
    if (!arm.isOtherwise) {
      // 先把要用的字段读出来,再绑定名字 —— 体里那些名字是值,不是栈槽。
      const std::vector<Ty> fields = option ? (arm.variant == "Some" ? std::vector<Ty>{*subjTy.element} : std::vector<Ty>{})
          : isResult ? std::vector<Ty>{arm.variant == "Ok" ? *subjTy.ok : *subjTy.err}
          : layout->fields.at(arm.variant);
      llvm::Value *payload = builder_.CreateLoad(llvmType(subjTy), subjSlot, "match.v");
      llvm::Value *pl = builder_.CreateExtractValue(payload, 1, "match.payload");
      for (size_t f = 0; f < arm.binders.size() && f < fields.size(); ++f) {
        if (arm.binders[f] == "_") continue;
        // Result 的两支各有自己的位置:Ok 在下标 1,Err 在下标 2,取出来就是那一支的类型。
        llvm::Value *fv = option ? pl
            : isResult ? builder_.CreateExtractValue(payload, arm.variant == "Ok" ? 1 : 2, "result.field")
            : builder_.CreateExtractValue(pl, layout->indices.at(arm.variant).at(f), "field");
        if (fields[f].isUnit()) continue;
        llvm::Value *slot = createEntryAlloca(llvmType(fields[f]), arm.binders[f]);
        builder_.CreateStore(fv, slot);
        slots_[arm.binders[f]] = slot;
        slotTy_[arm.binders[f]] = fields[f];
      }
    }
    llvm::Value *v = emitExpr(e.childAt(1 + i));
    llvm::BasicBlock *armEnd = builder_.GetInsertBlock();
    if (armEnd->getTerminatorOrNull() == nullptr) {
      if (phi != nullptr && v != nullptr) phi->addIncoming(coerceSlot(v, e.childAt(1+i).ty, ty), armEnd);
      builder_.CreateBr(end);
    }
  }
  builder_.SetInsertPoint(end);
  return phi;
}


}  // namespace thesis::emit_detail
