// Closures, bindings, loops and function bodies.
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

llvm::Value *Emitter::emitClosure(const Expr &e) {
  // 发一个闭包走三步,顺序不能换:
  //   1. 在当前块里 alloca 环境结构体,逐个 store 捕获值;
  //   2. 发 thunk —— 它是另一个函数,会把插入点搬走;
  //   3. 填充 `{ fn, env }` 两个字段。
  // 两条 insertvalue 必须在 thunk 之后成对处理,否则第二条会落进 thunk 的终结块。
  if (e.captureTypes.size() != e.captures.size()) bug("闭包捕获类型与名字数量不一致");
  std::vector<llvm::Type *> captureTys;
  for (const Ty &type : e.captureTypes) captureTys.push_back(llvmType(type));
  std::vector<llvm::Value *> capturedValues;
  capturedValues.reserve(e.captures.size());
  for (size_t i = 0; i < e.captures.size(); ++i) {
    // 捕获可写名字时,捕获的是**执行到那一刻**的值(重新读一次栈槽),
    // 而不是声明处的初值。env 持有自己的一份引用,原名字之后被重新赋值也不会悬垂。
    // `ownValue` 而不是 `ownText`:被捕获的列表缓冲和集合句柄同样要各占一份计数,
    // 否则造闭包的函数一退出(或者原名字被重新赋值),环境里就只剩一个野句柄。
    capturedValues.push_back(ownValue(emitIdentValue(makeIdent(e.captures[i], e.line)), e.captureTypes[i]));
  }

  llvm::Type *envTy = nullptr;
  llvm::Value *env = nullptr;
  if (!e.captures.empty()) {
    std::vector<llvm::Type *> parts;
    for (llvm::Type *t : captureTys) parts.push_back(t);
    envTy = llvm::StructType::get(ctx_, parts);
    // 堆上分配,不是 alloca:`fn mk(n) → |k| → n + k` 返回之后,调用方还要读这块环境。
    env = builder_.CreateCall(mod_.getFunction("thesis_env_new"),
                              {llvm::ConstantExpr::getSizeOf(envTy)}, "closure.env");
    for (size_t i = 0; i < capturedValues.size(); ++i) {
      llvm::Value *at = builder_.CreateStructGEP(envTy, env, static_cast<unsigned>(i),
                                                 e.captures[i] + ".slot");
      builder_.CreateStore(capturedValues[i], at);
    }
  }

  llvm::Function *thunk = thunkFor(e);

  llvm::Value *value = llvm::UndefValue::get(closureTy_);
  value = builder_.CreateInsertValue(value, thunk, 0, "closure.fn");
  value = builder_.CreateInsertValue(value, env == nullptr ? llvm::Constant::getNullValue(ptr_)
                                                         : builder_.CreateBitCast(env, ptr_),
                                     1, "closure.env");
  return value;
}

llvm::Function *Emitter::thunkFor(const Expr &closure) {
  auto it = thunks_.find(&closure);
  if (it != thunks_.end()) return it->second;

  const Ty sig = closure.ty;
  std::vector<llvm::Type *> params;
  params.push_back(ptr_);  // 环境永远在第一位,哪怕捕获清单是空的
  for (const Ty &p : sig.params) params.push_back(llvmType(p));
  llvm::Type *ret = (sig.ret != nullptr && !sig.ret->isUnit()) ? llvmType(*sig.ret) : voidTy_;
  const std::string name = "f__closure_" + std::to_string(closureCounter_++);
  llvm::FunctionType *ft = llvm::FunctionType::get(ret, params, false);
  llvm::Function *thunk = llvm::Function::Create(ft, llvm::GlobalValue::InternalLinkage, name,
                                                 mod_);
  thunks_[&closure] = thunk;

  llvm::BasicBlock *entry = llvm::BasicBlock::Create(ctx_, "entry", thunk);
  // 发 thunk 会搬走插入点,还回来靠 InsertPointGuard(它析构时恢复)。
  llvm::IRBuilderBase::InsertPointGuard guard(builder_);

  /* ---- 保存外层四个 map,thunk 里是干净的 ---- */
  auto savedScope = scope_;
  auto savedSlots = slots_;
  auto savedSlotTy = slotTy_;
  auto savedWritable = writable_;
  auto savedBreaks = breakStack_;
  auto savedContinues = continueStack_;
  const CtorIntended *savedIntended = intended_;
  auto savedResultSlot = resultSlot_;
  auto savedResultTy = resultTy_;
  const Ty savedReturnType = returnType_;
  // thunk 也是**函数**,所以它和 emitFunction 一样要有一个 owned 作用域:
  // 体里的 `let`(Text / List / 集合句柄)在这里登记,返回前统一释放。
  // 早先这里把三张表清空、不建作用域,于是闭包体里的 `let` 全部泄漏 ——
  // `?` 的提前返回也走 `releaseScopes(0)`,所以那条路径同样覆盖。
  auto savedOwned = std::move(owned_);
  auto savedOwnedLists = std::move(ownedLists_);
  auto savedOwnedHandles = std::move(ownedHandles_);
  auto savedLoopOwned = std::move(loopOwned_);
  owned_.assign(1, {});
  ownedLists_.assign(1, {});
  ownedHandles_.assign(1, {});
  loopOwned_.clear();
  scope_.clear();
  slots_.clear();
  slotTy_.clear();
  writable_.clear();
  breakStack_.clear();
  continueStack_.clear();
  resultSlot_ = nullptr;
  resultTy_ = nullptr;
  returnType_ = sig.ret ? *sig.ret : Ty();

  builder_.SetInsertPoint(entry);

  /* ---- 环境:bitcast 回自己的结构体,再按捕获清单填进名字 ---- */
  std::vector<llvm::Type *> envParts;
  if (closure.captureTypes.size() != closure.captures.size()) bug("闭包捕获类型与名字数量不一致");
  for (const Ty &type : closure.captureTypes) envParts.push_back(llvmType(type));
  if (!closure.captures.empty()) {
    llvm::StructType *envTy = llvm::StructType::get(ctx_, envParts);
    llvm::Value *env = thunk->arg_begin();
    for (size_t i = 0; i < closure.captures.size(); ++i) {
      const std::string &cap = closure.captures[i];
      llvm::Value *at = builder_.CreateStructGEP(envTy, env, static_cast<unsigned>(i),
                                                 cap + ".p");
      const Ty &ct = closure.captureTypes[i];
      scope_[cap] = builder_.CreateLoad(llvmType(ct), at, cap);
      slotTy_[cap] = ct;
    }
  }

  /* ---- 形参:闭包参数不可赋值,所以进 scope 而不是 slots ---- */
  auto arg = thunk->arg_begin();
  ++arg;  // 跳过环境
  for (size_t i = 0; i < closure.closureParams.size(); ++i, ++arg) {
    arg->setName(closure.closureParams[i].name);
    scope_[closure.closureParams[i].name] = &*arg;
    slotTy_[closure.closureParams[i].name] = sig.params[i];
  }

  /* ---- 函数体:闭包体就是 `children[0]` ---- */
  llvm::Value *body = emitExpr(closure.childAt(0));
  // 体里最后一条可能是循环,插入点因此不在 `entry` 上 —— 以插入点为准。
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) {
    // 返回值在释放本作用域**之前**求好:闭包体里若返回一个绑定名字,
    // 先 release 会让返回的指针悬垂。`ret` 是 Text/List/句柄时,返回值的
    // 所有权交给调用方(与 emitFunction 一致,由调用点决定是否 retain)。
    if (ret == voidTy_) {
      releaseScopes(0);
      builder_.CreateRetVoid();
    } else {
      llvm::Value *out = body == nullptr ? llvm::Constant::getNullValue(ret) : body;
      releaseScopes(0);
      builder_.CreateRet(out);
    }
  }

  /* ---- 还原 ---- */
  scope_ = std::move(savedScope);
  slots_ = std::move(savedSlots);
  slotTy_ = std::move(savedSlotTy);
  writable_ = std::move(savedWritable);
  breakStack_ = std::move(savedBreaks);
  continueStack_ = std::move(savedContinues);
  intended_ = savedIntended;
  resultSlot_ = savedResultSlot;
  resultTy_ = savedResultTy;
  returnType_ = savedReturnType;
  owned_ = std::move(savedOwned);
  ownedLists_ = std::move(savedOwnedLists);
  ownedHandles_ = std::move(savedOwnedHandles);
  loopOwned_ = std::move(savedLoopOwned);
  return thunk;
}


void Emitter::emitAssign(const Expr &e) {
  llvm::Value *v = emitExpr(e.childAt(0));
  auto slot = slots_.find(e.text);
  if (slot == slots_.end()) bug("给不在栈槽里的名字赋值 " + e.text);
  const Ty ty = slotTy_.count(e.text) ? slotTy_[e.text] : e.ty;
  if (ty.kind == Ty::Collection) {
    // 句柄是引用语义:重赋值只换名字持有哪个对象,不影响旧对象本身。
    // 所以 R2(retain 新值)+ R3(release 旧值)必须成对 —— `g = g` 也就自然平衡。
    llvm::Function *retain = mod_.getFunction("thesis_collection_retain");
    llvm::Function *release = mod_.getFunction("thesis_collection_release");
    builder_.CreateCall(retain, {v}, "coll.own");
    llvm::Value *old = builder_.CreateLoad(ptr_, slot->second, e.text + ".old");
    builder_.CreateStore(v, slot->second);
    builder_.CreateCall(release, {old});
    return;
  }
  if (ty.kind == Ty::List) {
    // 同上,但列表是**值语义** `{len,data}`:换的是整个结构体,
    // 而计数挂在它的 `data` 缓冲区上,所以两边都要拆出 `data` 再动。
    llvm::Value *owned = ownList(v, ty);
    llvm::Value *old = builder_.CreateLoad(llvmType(ty), slot->second, e.text + ".old");
    builder_.CreateStore(owned, slot->second);
    releaseList(old, ty);
    return;
  }
  if (!isText(ty)) {
    builder_.CreateStore(v, slot->second);
    return;
  }
  // R3: the slot owns its old value (every let store went through ownText), so drop it
  // after the new one is owned. `x = x` stays balanced: retain, then release.
  v = ownText(v, ty);
  llvm::Value *old = builder_.CreateLoad(ptr_, slot->second, e.text + ".old");
  builder_.CreateStore(v, slot->second);
  builder_.CreateCall(mod_.getFunction("thesis_release"), {old});
}

void Emitter::emitBind(const Expr &e) {
  // 块里的绑定:每轮重新绑定一次,名字的生命期是那一轮。
  llvm::Value *v = emitExpr(e.childAt(0));
  const Ty ty = e.hasTy ? e.ty : e.childAt(0).ty;
  llvm::Type *lt = llvmType(ty);
  if (lt == voidTy_) return;
  llvm::AllocaInst *slot = createEntryAlloca(lt, e.text);
  if (isText(ty)) ownSlot(slot);
  if (ty.kind == Ty::List) ownListSlot(slot);
  // `Iterator` 不是 registry 句柄(见 `ownValue`),不能登记到这个表里。
  if (ty.kind == Ty::Collection && ty.enumName != "Iterator") ownHandleSlot(slot);
  builder_.CreateStore(ownValue(v, ty), slot);
  slots_[e.text] = slot;
  slotTy_[e.text] = ty;
  writable_.insert(e.text);
}

/* ==================================================================== */
/* 语句与循环                                                          */
/* ==================================================================== */

void Emitter::emitStmt(const Expr &e) {
  if (e.kind == ExprKind::Break) {
    if (breakStack_.empty()) bug("break 不在循环里");
    releaseScopes(loopOwned_.back());
    builder_.CreateBr(breakStack_.back());
    return;
  }
  if (e.kind == ExprKind::Continue) {
    if (continueStack_.empty()) bug("continue 不在循环里");
    releaseScopes(loopOwned_.back());
    builder_.CreateBr(continueStack_.back());
    return;
  }
  if (isLoopExpr(e.kind)) {
    emitLoop(e);
    return;
  }
  emitExpr(e);
}

void Emitter::emitBlock(const Expr &block) {
  if (block.kind != ExprKind::Block) {
    emitStmt(block);
    return;
  }
  for (const Expr &item : block.children) {
    // 判「块有没有终结指令」只能用 `getTerminatorOrNull()`:空块上用裸
    // `getTerminator()` 会拿到垃圾指针,于是第一条语句被当成死码跳过,
    // 整个体一条指令也发不出来。
    if (builder_.GetInsertBlock()->getTerminatorOrNull() != nullptr) break;
    emitStmt(item);
  }
}

void Emitter::emitLoop(const Expr &e) {
  if (e.kind == ExprKind::While) {
    emitWhile(e);
  } else {
    emitFor(e);
  }
}

void Emitter::emitWhile(const Expr &e) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::BasicBlock *cond = llvm::BasicBlock::Create(ctx_, nextLabel("while.cond"), fn);
  llvm::BasicBlock *body = llvm::BasicBlock::Create(ctx_, nextLabel("while.body"), fn);
  llvm::BasicBlock *after = llvm::BasicBlock::Create(ctx_, nextLabel("while.end"), fn);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(cond);
  llvm::Value *test = emitExpr(e.childAt(0));
  // Short-circuit expressions leave the builder at their CFG exit.
  builder_.CreateCondBr(test, body, after);

  pushScope();
  owned_.emplace_back();
  loopOwned_.push_back(owned_.size() - 1);
  breakStack_.push_back(after);
  continueStack_.push_back(cond);
  builder_.SetInsertPoint(body);
  emitBlock(e.loopBody());
  // This round's bindings die here; break/continue released them on their own paths.
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) releaseScopes(loopOwned_.back());
  breakStack_.pop_back();
  continueStack_.pop_back();
  loopOwned_.pop_back();
  owned_.pop_back();
  popScope();

  closeTo(cond);
  builder_.SetInsertPoint(after);
}

void Emitter::emitFor(const Expr &e) {
  const std::string &name = e.text;
  const bool listLoop = e.boolValue;
  llvm::Value *source = emitExpr(e.childAt(0));
  llvm::Value *from = llvm::ConstantInt::get(i64_, 0);
  llvm::Value *to = nullptr;
  llvm::Value *listData = nullptr;
  Ty itemTy(Ty::Int);
  if (listLoop) {
    if (e.childAt(0).ty.kind != Ty::List || !e.childAt(0).ty.element)
      bug("列表循环缺少元素类型");
    itemTy = *e.childAt(0).ty.element;
    to = builder_.CreateExtractValue(source, 0, "for.list.len");
    listData = builder_.CreateExtractValue(source, 1, "for.list.data");
  } else {
    from = source;
    to = emitExpr(e.childAt(1));
  }

  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::BasicBlock *cond = llvm::BasicBlock::Create(ctx_, nextLabel("for.cond"), fn);
  llvm::BasicBlock *body = llvm::BasicBlock::Create(ctx_, nextLabel("for.body"), fn);
  llvm::BasicBlock *step = llvm::BasicBlock::Create(ctx_, nextLabel("for.step"), fn);
  llvm::BasicBlock *after = llvm::BasicBlock::Create(ctx_, nextLabel("for.end"), fn);
  llvm::Value *iv = createEntryAlloca(i64_, name + ".index");
  llvm::Value *itemSlot = createEntryAlloca(llvmType(itemTy), name);
  builder_.CreateStore(from, iv);
  builder_.CreateBr(cond);

  builder_.SetInsertPoint(cond);
  llvm::Value *cur = builder_.CreateLoad(i64_, iv, name + ".index.v");
  llvm::Value *more = listLoop ? builder_.CreateICmpULT(cur, to, "for.more")
                               : builder_.CreateICmpSLT(cur, to, "for.more");
  builder_.CreateCondBr(more, body, after);

  pushScope();
  owned_.emplace_back();
  loopOwned_.push_back(owned_.size() - 1);
  slots_[name] = itemSlot;
  slotTy_[name] = itemTy;
  breakStack_.push_back(after);
  continueStack_.push_back(step);
  builder_.SetInsertPoint(body);
  if (listLoop) {
    llvm::Value *itemPtr = builder_.CreateGEP(llvmType(itemTy), listData, cur, "for.item.ptr");
    builder_.CreateStore(builder_.CreateLoad(llvmType(itemTy), itemPtr, "for.item"), itemSlot);
  } else {
    builder_.CreateStore(cur, itemSlot);
  }
  emitBlock(e.loopBody());
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) releaseScopes(loopOwned_.back());
  breakStack_.pop_back();
  continueStack_.pop_back();
  loopOwned_.pop_back();
  owned_.pop_back();
  popScope();

  closeTo(step);
  builder_.SetInsertPoint(step);
  llvm::Value *last = builder_.CreateLoad(i64_, iv, name + ".last");
  builder_.CreateStore(builder_.CreateAdd(last, llvm::ConstantInt::get(i64_, 1), "for.inc"), iv);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(after);
}

/* ==================================================================== */
/* 函数体                                                              */
/* ==================================================================== */

void Emitter::emitBody(const FnDecl &fn, llvm::Function *fnLLVM, const CtorIntended &intended) {
  const Ty retTy = typed_.fnRet.count(functionIndex(fn.name))
                       ? typed_.fnRet.at(functionIndex(fn.name))
                       : Ty(Ty::Unit);
  resultTy_ = retTy.isUnit() ? nullptr : llvmType(retTy);
  if (resultTy_ != nullptr) {
    // 分支各自算出值,统一存进一个栈槽,出口块读一次 —— 这就是 phi 的
    // alloca 版本。用 alloca 而不是 phi,是因为 `prelude` 里的赋值也要
    // 参与「最后是什么值」,而赋值落在中间块里。
    resultSlot_ = createEntryAlloca(resultTy_, "result");
  }

  /* ---- prelude:let / const / 赋值 / 循环,按书写顺序 ---- */
  std::vector<const Stmt *> binds;
  for (const Stmt &s : fn.prelude) {
    if (s.kind == Stmt::Loop) {
      emitStmt(stmtToExpr(s));
      continue;
    }
    // let / const / 普通语句:先只登记名字,再按顺序发 store。
    emitExpr(stmtToExpr(s));
  }

  /* ---- 分支表 ---- */
  llvm::Function *f = builder_.GetInsertBlock()->getParent();
  (void)f;
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("fn.end"), fnLLVM);
  llvm::Value *lastValue = nullptr;
  llvm::BasicBlock *lastBlock = nullptr;
  for (const Clause &c : fn.clauses) {
    llvm::BasicBlock *hit = llvm::BasicBlock::Create(ctx_, nextLabel("when.hit"), fnLLVM);
    llvm::BasicBlock *next =
        c.kind == Clause::When ? llvm::BasicBlock::Create(ctx_, nextLabel("when.next"), fnLLVM)
                               : nullptr;
    if (c.kind == Clause::When) {
      llvm::Value *cond = emitExpr(c.cond);
      builder_.SetInsertPoint(hit->getPrevNode() != nullptr
                                  ? llvm::cast<llvm::BasicBlock>(hit->getPrevNode())
                                  : hit);
      builder_.CreateCondBr(cond, hit, next);
    } else {
      builder_.CreateBr(hit);
    }
    builder_.SetInsertPoint(hit);
    llvm::Value *v = emitExpr(c.body);
    llvm::BasicBlock *hitEnd = builder_.GetInsertBlock();
    if (hitEnd->getTerminatorOrNull() == nullptr) {
      if (retTy.isUnit()) {
        builder_.CreateBr(end);
      } else {
        // 每支的值先进结果槽,最后一个到达 `end` 的值就是返回值。
        llvm::Value *stored =
            v == nullptr ? llvm::Constant::getNullValue(resultTy_) : coerceSlot(v, c.body.ty, retTy);
        builder_.CreateStore(stored, resultSlot_);
        builder_.CreateBr(end);
      }
    }
    lastValue = v;
    lastBlock = hitEnd;
    if (next != nullptr) builder_.SetInsertPoint(next);
  }
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) builder_.CreateBr(end);

  builder_.SetInsertPoint(end);
  if (!retTy.isUnit()) {
    builder_.CreateRet(builder_.CreateLoad(resultTy_, resultSlot_, "result.v"));
  } else {
    builder_.CreateRetVoid();
  }
  (void)lastValue;
  (void)lastBlock;
  (void)binds;
}

void Emitter::emitFunction(const FnDecl &fn) {
  auto it = fns_.find(fn.name);
  if (it == fns_.end()) return;
  llvm::Function *f = it->second;
  llvm::BasicBlock *entry = llvm::BasicBlock::Create(ctx_, "entry", f);
  builder_.SetInsertPoint(entry);

  // 保存外层状态(闭包 thunk 会递归进这里,虽然拓扑上不会嵌套,
  // 但 `emitBody` 内部会调 `thunkFor`,那里自己保存)。
  auto savedScope = scope_;
  auto savedSlots = slots_;
  auto savedSlotTy = slotTy_;
  auto savedWritable = writable_;
  auto savedBreaks = breakStack_;
  auto savedContinues = continueStack_;
  auto savedResultSlot = resultSlot_;
  auto savedResultTy = resultTy_;
  auto savedOwned = std::move(owned_);
  auto savedOwnedLists = std::move(ownedLists_);
  auto savedOwnedHandles = std::move(ownedHandles_);
  auto savedLoopOwned = std::move(loopOwned_);
  scope_.clear();
  slots_.clear();
  slotTy_.clear();
  writable_.clear();
  owned_.assign(1, {});
  ownedLists_.assign(1, {});
  ownedHandles_.assign(1, {});
  loopOwned_.clear();

  // 形参不可赋值(T0427),所以进 `scope_` 而不是 `slots_`。
  auto arg = f->arg_begin();
  for (const Param &p : fn.params) {
    arg->setName(p.name);
    scope_[p.name] = &*arg;
    slotTy_[p.name] = resolveTypeRef(p.ty);
    ++arg;
  }

  /* ---- Ok / Err:先扫一遍函数体,把签名上的 Result 记进目标类型表 ---- */
  CtorIntended intended;
  const Ty ret = typed_.fnRet.count(functionIndex(fn.name))
                     ? typed_.fnRet.at(functionIndex(fn.name))
                     : Ty(Ty::Unit);
  const Ty savedReturnType = returnType_;
  returnType_ = ret;
  intended_ = &intended;

  /* ---- prelude ---- */
  for (const Stmt &s : fn.prelude) {
    Expr asExpr = stmtToExpr(s);
    if (s.kind == Stmt::Let || s.kind == Stmt::Const) {
      // 函数体顶层的 Stmt 保留初值在 `s.expr`；`stmtToExpr` 在非块上下文
      // 会有意只返回初值，不能再从它取 childAt(0)。
      llvm::Value *v = emitExpr(s.expr);
      const Ty ty = s.expr.hasTy ? s.expr.ty : s.expr.ty;
      llvm::Type *lt = llvmType(ty);
      if (lt == voidTy_) continue;
      llvm::AllocaInst *slot = createEntryAlloca(lt, s.name);
      if (isText(ty)) ownSlot(slot);
      if (ty.kind == Ty::List) ownListSlot(slot);
      if (ty.kind == Ty::Collection && ty.enumName != "Iterator") ownHandleSlot(slot);
      builder_.CreateStore(ownValue(v, ty), slot);
      slots_[s.name] = slot;
      slotTy_[s.name] = ty;
      writable_.insert(s.name);
      continue;
    }
    emitExpr(asExpr);
  }

  /* ---- 分支表 ---- */
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("fn.ret"), f);
  const bool unitRet = ret.isUnit();
  llvm::AllocaInst *resSlot = nullptr;
  if (!unitRet) {
    resSlot = createEntryAlloca(llvmType(ret), "fn.result");
  }
  for (const Clause &c : fn.clauses) {
    llvm::BasicBlock *hit = llvm::BasicBlock::Create(ctx_, nextLabel("when.hit"), f);
    if (c.kind == Clause::When) {
      llvm::BasicBlock *next = llvm::BasicBlock::Create(ctx_, nextLabel("when.next"), f);
      llvm::Value *cond = emitExpr(c.cond);
      // 条件求值可能自己开块 —— 插入点要钉回「刚发完条件的那个块」。
      llvm::BasicBlock *condEnd = builder_.GetInsertBlock();
      builder_.SetInsertPoint(condEnd);
      builder_.CreateCondBr(cond, hit, next);
      builder_.SetInsertPoint(hit);
      llvm::Value *v = emitExpr(c.body);
      if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) {
        if (!unitRet) {
          llvm::Value *stored = nullptr;
          if (ret.kind == Ty::Result && c.body.ty.kind != Ty::Result) {
            stored = llvm::Constant::getNullValue(llvmType(ret));
            stored = builder_.CreateInsertValue(stored, llvm::ConstantInt::get(i8_, 0), 0);
            stored = builder_.CreateInsertValue(stored,
                coerceSlot(v, c.body.ty, *ret.err), 2);
          } else {
            stored = ownValue(coerceSlot(v, c.body.ty, ret), ret);
          }
          builder_.CreateStore(stored, resSlot);
        }
        builder_.CreateBr(end);
      }
      builder_.SetInsertPoint(next);
      continue;
    }
    // otherwise
    builder_.CreateBr(hit);
    builder_.SetInsertPoint(hit);
    llvm::Value *v = emitExpr(c.body);
    if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) {
      if (!unitRet)
        builder_.CreateStore(ownValue(coerceSlot(v, c.body.ty, ret), ret), resSlot);
      builder_.CreateBr(end);
    }
  }
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) builder_.CreateBr(end);

  builder_.SetInsertPoint(end);
  // A Text result was owned above, so the caller gets its own reference (ownText trusts
  // user calls); every let of this function dies here.
  // ponytail: Text inside a returned Result/Option/enum, call results used only as
  // temporaries, list buffers and env are still not released (memory-design.md §3.6 steps 3-4).
  releaseScopes(0);
  if (unitRet) {
    builder_.CreateRetVoid();
  } else {
    builder_.CreateRet(builder_.CreateLoad(llvmType(ret), resSlot, "ret.v"));
  }

  scope_ = std::move(savedScope);
  slots_ = std::move(savedSlots);
  slotTy_ = std::move(savedSlotTy);
  writable_ = std::move(savedWritable);
  breakStack_ = std::move(savedBreaks);
  continueStack_ = std::move(savedContinues);
  resultSlot_ = savedResultSlot;
  resultTy_ = savedResultTy;
  returnType_ = savedReturnType;
  owned_ = std::move(savedOwned);
  ownedLists_ = std::move(savedOwnedLists);
  ownedHandles_ = std::move(savedOwnedHandles);
  loopOwned_ = std::move(savedLoopOwned);
  intended_ = nullptr;
}


}  // namespace thesis::emit_detail
