#include "thesis/emit_internal.h"
#include "thesis/last_use.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {
void Emitter::emitAssign(const Expr &e) {
  const auto savedTransfer = assignmentTransfer_;
  assignmentTransfer_ = {};
  const Expr &rhs = e.childAt(0);
  auto found = slots_.find(e.text);
  if (isCollectionUpdate(rhs) && rhs.argCount() && rhs.argAt(0).kind == ExprKind::Ident &&
      rhs.argAt(0).text == e.text && found != slots_.end()) {
    auto *slot = llvm::dyn_cast<llvm::AllocaInst>(found->second);
    auto owner = slot ? ownedSlots_.find(slot) : ownedSlots_.end();
    if (owner != ownedSlots_.end()) assignmentTransfer_ = {&rhs, slot, owner->second};
  }
  // `s = s + x`（Text，ROADMAP 2.4）：把槽的所有权移给最左边那一次追加。
  // 左脊柱（`s + a + b` 一直往左）的叶子就是被赋名的那个本地绑定。
  if (found != slots_.end() && rhs.hasTy && rhs.ty.kind == Ty::Text) {
    const Expr *leftmost = &rhs;
    while (leftmost->kind == ExprKind::Binary && leftmost->text == "+" && !leftmost->children.empty())
      leftmost = &leftmost->childAt(0);
    if (leftmost->kind == ExprKind::Ident && leftmost->text == e.text) {
      auto *slot = llvm::dyn_cast<llvm::AllocaInst>(found->second);
      auto owner = slot ? ownedSlots_.find(slot) : ownedSlots_.end();
      if (owner != ownedSlots_.end()) assignmentTransfer_ = {leftmost, slot, owner->second};
    }
  }
  // 这一次赋值是否把槽的所有权移给了更新调用。`takeUpdateSource` 消费它时会把
  // `assignmentTransfer_` 清空，所以「武装过、现在空了」就是「已经移走」。
  const bool armed = assignmentTransfer_.update != nullptr;
  auto value = emitValue(rhs);
  const bool transferred = armed && assignmentTransfer_.update == nullptr;
  assignmentTransfer_ = savedTransfer;
  const Ty type = slotTy_.at(e.text); if (type.isUnit()) return;
  found = slots_.find(e.text);
  if (found == slots_.end()) bug("assignment missing slot " + e.text);
  auto *slot = llvm::cast<llvm::AllocaInst>(found->second);
  // 移走的槽已经被置空、owner 也已经停用：那份引用归运行期的更新调用所有，
  // 本帧不再持有任何旧值。此处再读一次槽得到的是 null，读出来的 null 又喂给
  // 一次 `release` 和一次 `drain` —— 两次调用纯属白跑。
  if (transferred) { storeOwned(slot, type, value); return; }
  llvm::Value *old = needsRc(type) ? builder_.CreateLoad(llvmType(type), slot) : nullptr;
  storeOwned(slot, type, value);
  if (old) dropValue(old, type);
}
void Emitter::emitBind(const Expr &e) {
  auto value = emitBindingInitializer(e.childAt(0)); const Ty type = e.childAt(0).ty;
  slotTy_[e.text] = type; writable_.insert(e.text);
  if (type.isUnit()) { scope_[e.text] = nullptr; return; }
  auto *slot = createEntryAlloca(llvmType(type), e.text); registerOwnedSlot(slot, type);
  storeOwned(slot, type, value); slots_[e.text] = slot;
  declareLocal(e.text, slot, type, e.line);
}
void Emitter::emitStmt(const Expr &e) {
  if (e.kind == ExprKind::Break || e.kind == ExprKind::Continue) {
    const bool breaking = e.kind == ExprKind::Break;
    if (breakStack_.empty()) bug("loop exit without loop");
    unwindLifetimes(breaking ? breakOwned_.back() : loopOwned_.back());
    builder_.CreateBr(breaking ? breakStack_.back() : continueStack_.back()); return;
  }
  if (isLoopExpr(e.kind)) emitLoop(e); else emitExpr(e);
}
void Emitter::emitBlock(const Expr &block) {
  if (block.kind != ExprKind::Block) { beginLifetime(true); emitStmt(block); endLifetime(); return; }
  for (const Expr &item : block.children) {
    if (builder_.GetInsertBlock()->getTerminatorOrNull()) break;
    beginLifetime(true); emitStmt(item); endLifetime();
  }
}
void Emitter::emitLoop(const Expr &e) { if (e.kind == ExprKind::While) emitWhile(e); else emitFor(e); }
void Emitter::emitWhile(const Expr &e) {
  const size_t loop = beginLifetime();
  auto *fn = builder_.GetInsertBlock()->getParent();
  auto *condition = llvm::BasicBlock::Create(ctx_, nextLabel("while.cond"), fn);
  auto *body = llvm::BasicBlock::Create(ctx_, nextLabel("while.body"), fn);
  auto *end = llvm::BasicBlock::Create(ctx_, nextLabel("while.end"), fn);
  builder_.CreateBr(condition); builder_.SetInsertPoint(condition);
  beginLifetime(true); auto *test = emitExpr(e.childAt(0)); endLifetime();
  builder_.CreateCondBr(test, body, end); builder_.SetInsertPoint(body);
  pushScope(); const size_t depth = beginLifetime();
  loopOwned_.push_back(depth); breakOwned_.push_back(loop);
  breakStack_.push_back(end); continueStack_.push_back(condition);
  emitBlock(e.loopBody()); endLifetime(); popScope();
  loopOwned_.pop_back(); breakOwned_.pop_back(); breakStack_.pop_back(); continueStack_.pop_back();
  // 6.3 安全点②：`while` 的回边（体结束 → 条件），按 §4 的逃生方案采样。
  emitBackedgeSafepoint();
  closeTo(condition); builder_.SetInsertPoint(end); endLifetime();
}
void Emitter::emitFor(const Expr &e) {
  const size_t loop = beginLifetime();
  beginLifetime(true); auto source = emitValue(e.childAt(0));
  llvm::Value *from = llvm::ConstantInt::get(i64_, 0), *to = nullptr, *snapshot = nullptr;
  const Ty &sourceType = e.childAt(0).ty;
  const bool collection = e.boolValue && sourceType.kind == Ty::Collection;
  const bool map = collection && sourceType.enumName == "Map";
  Ty element(Ty::Int), second(Ty::Unit);
  if (e.boolValue) {
    if (collection) {
      if (!map && sourceType.enumName != "Set") bug("unsupported for collection type");
      element = sourceType.fields.at(0);
      if (map) second = sourceType.fields.at(1);
    } else element = *sourceType.element;
    auto *hold = createEntryAlloca(ptr_, "for.source"); registerOwnedSlot(hold, source.type);
    storeOwned(hold, source.type, source); snapshot = builder_.CreateLoad(ptr_, hold);
    to = collection ? builder_.CreateCall(mod_.getFunction("thesis_collection_size"), {snapshot}) : listCount(snapshot);
  } else { from = source.ir; to = emitExpr(e.childAt(1)); }
  endLifetime();
  auto *fn = builder_.GetInsertBlock()->getParent();
  auto *condition = llvm::BasicBlock::Create(ctx_, nextLabel("for.cond"), fn);
  auto *body = llvm::BasicBlock::Create(ctx_, nextLabel("for.body"), fn);
  auto *step = llvm::BasicBlock::Create(ctx_, nextLabel("for.step"), fn);
  auto *end = llvm::BasicBlock::Create(ctx_, nextLabel("for.end"), fn);
  auto *index = createEntryAlloca(i64_, "for.index"); builder_.CreateStore(from, index);
  // 集合遍历另带一个游标：`index` 数的是第几项，游标是那一项在表里的位置。
  // 删除过键的表里两者不相等，运行期靠游标接着上一项往后走，不必每次从头数。
  auto *cursor = collection ? createEntryAlloca(i64_, "for.cursor") : nullptr;
  if (cursor) builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), cursor);
  auto *itemTy = element.isUnit() ? i8_ : llvmType(element);
  auto *item = createEntryAlloca(itemTy, e.text);
  auto *valueTy = second.isUnit() ? i8_ : llvmType(second);
  auto *mapValue = map ? createEntryAlloca(valueTy, e.forValueName) : nullptr;
  builder_.CreateBr(condition); builder_.SetInsertPoint(condition);
  auto *current = builder_.CreateLoad(i64_, index);
  auto *more = e.boolValue ? builder_.CreateICmpULT(current, to) : builder_.CreateICmpSLT(current, to);
  builder_.CreateCondBr(more, body, end); builder_.SetInsertPoint(body);
  pushScope(); const size_t depth = beginLifetime();
  auto bind = [&](llvm::AllocaInst *slot, const Ty &type, const std::string &name) {
    if (name == "_") return;
    slotTy_[name] = type;
    if (type.isUnit()) { scope_[name] = nullptr; return; }
    slots_[name] = slot; registerOwnedSlot(slot, type);
  };
  bind(item, element, e.text);
  if (map) bind(mapValue, second, e.forValueName);
  if (collection) {
    llvm::Value *outKey = llvm::Constant::getNullValue(ptr_);
    if (e.text != "_" && !element.isUnit()) outKey = item;
    llvm::Value *outValue = llvm::Constant::getNullValue(ptr_);
    if (map && e.forValueName != "_" && !second.isUnit()) outValue = mapValue;
    builder_.CreateCall(mod_.getFunction("thesis_collection_next_copy"), {snapshot, cursor, outKey, outValue});
    // Unlike read_copy, next_copy returns owned values. Activate their binding
    // roots directly: adding another retain here would leak each iteration.
    if (e.text != "_" && needsRc(element))
      builder_.CreateStore(llvm::ConstantInt::getTrue(ctx_), roots_.at(ownedSlots_.at(item)).active);
    if (map && e.forValueName != "_" && needsRc(second))
      builder_.CreateStore(llvm::ConstantInt::getTrue(ctx_), roots_.at(ownedSlots_.at(mapValue)).active);
  } else if (e.text != "_" && !element.isUnit()) {
    llvm::Value *value = e.boolValue ? builder_.CreateLoad(itemTy, listAt(snapshot, itemTy, current)) : current;
    storeOwned(item, element, {value, element, Ownership::Borrowed, 0, true});
  }
  loopOwned_.push_back(depth); breakOwned_.push_back(loop); breakStack_.push_back(end); continueStack_.push_back(step);
  emitBlock(e.loopBody()); endLifetime(); popScope();
  loopOwned_.pop_back(); breakOwned_.pop_back(); breakStack_.pop_back(); continueStack_.pop_back();
  closeTo(step); builder_.SetInsertPoint(step);
  builder_.CreateStore(builder_.CreateAdd(builder_.CreateLoad(i64_, index), llvm::ConstantInt::get(i64_, 1)), index);
  // 6.3 安全点②：`for` 的回边（step → 条件），同样按采样策略。
  emitBackedgeSafepoint();
  builder_.CreateBr(condition); builder_.SetInsertPoint(end); endLifetime();
}

/// 回边采样间隔：每 N 次回边查一次安全点。
///
/// 为什么不是逐次：实测（`spawn` 存在的纯整数 while 循环，5 000 万次迭代）
/// 逐次调用 `thesis_safepoint` 把 157 ms 拖到 198 ms（+26%），越过设计 §4 的
/// 「纯标量循环退化 < 2%」这条门。调用点跨模块，优化器没法把那条读标志的
/// 分支折进来。按 §4 的逃生方案改成回边采样：每 256 次回边查一次，公平性上界
/// 是「64 次迭代」而不是「无限」，取消的响应也仍然在毫秒级。
constexpr uint64_t kSafepointStride = 256;

void Emitter::emitFunctionSafepoint() {
  if (!tasksUsed_) return;
  builder_.CreateCall(mod_.getFunction("thesis_safepoint"), {});
}

void Emitter::emitBackedgeSafepoint() {
  if (!tasksUsed_) return;
  // 计数器槽按**当前函数**缓存，第一次用到时在它自己的入口块里建好并清零。
  // （闭包 thunk / 任务入口是别的函数，共用一个槽会指向错误的栈帧。）
  llvm::Function *owner = builder_.GetInsertBlock()->getParent();
  llvm::AllocaInst *slot = nullptr;
  auto cached = safepointCounters_.find(owner);
  if (cached != safepointCounters_.end()) {
    slot = cached->second;
  } else {
    llvm::IRBuilder<> entryBuilder(&owner->getEntryBlock(), owner->getEntryBlock().begin());
    slot = entryBuilder.CreateAlloca(i32_, nullptr, "safepoint.tick");
    entryBuilder.CreateStore(llvm::ConstantInt::get(i32_, 0), slot);
    safepointCounters_[owner] = slot;
  }
  llvm::Value *tick = builder_.CreateAdd(builder_.CreateLoad(i32_, slot),
                                         llvm::ConstantInt::get(i32_, 1), "tick");
  builder_.CreateStore(tick, slot);
  llvm::Value *due = builder_.CreateICmpEQ(
      builder_.CreateAnd(tick, llvm::ConstantInt::get(i32_, kSafepointStride - 1)),
      llvm::ConstantInt::get(i32_, 0), "tick.due");
  auto *fn = builder_.GetInsertBlock()->getParent();
  auto *check = llvm::BasicBlock::Create(ctx_, nextLabel("safepoint"), fn);
  auto *after = llvm::BasicBlock::Create(ctx_, nextLabel("safepoint.after"), fn);
  builder_.CreateCondBr(due, check, after);
  builder_.SetInsertPoint(check);
  builder_.CreateCall(mod_.getFunction("thesis_safepoint"), {});
  builder_.CreateBr(after);
  builder_.SetInsertPoint(after);
}

void Emitter::emitDerivedFunction(const FnDecl &fn) {
  auto found = fns_.find(fn.name);
  if (found == fns_.end()) return;
  auto *function = found->second;
  const size_t declaration = functionIndex(fn.name);
  const Ty target = typed_.fnParams.at(declaration).at(0);
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", function));
  currentFunction_ = fn.sourceName.empty() ? fn.name : fn.sourceName;
  currentFnKey_ = fn.name;
  currentLlvmFn_ = function;
  if (fn.derived == DerivedKind::Eq) {
    llvm::Value *self = function->getArg(0);
    llvm::Value *other = function->arg_size() > 1 ? function->getArg(1) : self;
    // 和 `==` 逐项相同：同一个结构相等 helper，同一套比较判据。
    builder_.CreateRet(builder_.CreateCall(equalityFor(target), {self, other}));
    return;
  }
  auto *fnTy = llvm::FunctionType::get(ptr_, {}, false);
  llvm::Value *sink = builder_.CreateCall(runtimeFn("thesis_format_sink_new", fnTy), {});
  if (fn.derived == DerivedKind::Json) {
    // P0-3：编码成 JSON 文本。和 Show 共用同一个 sink 类型，但写入的是
    // JSON 转义后的字节（`thesis_json_sink_*`），不是给人读的渲染器。
    auto *slot = createEntryAlloca(target.isUnit() ? i8_ : llvmType(target), "json.value");
    builder_.CreateStore(function->getArg(0), slot);
    builder_.CreateCall(jsonEncodeFor(target), {slot, sink});
    auto *finish = runtimeFn("thesis_format_sink_finish",
                             llvm::FunctionType::get(ptr_, {ptr_}, false));
    builder_.CreateRet(builder_.CreateCall(finish, {sink}));
    return;
  }
  // Show：借用一份 self 的地址交给 example 报告用的那个渲染器，把它的
  // 输出收成 Text。两条路径共用一个渲染器，`Show.show` 与报告里的值一模一样。
  auto *slot = createEntryAlloca(target.isUnit() ? i8_ : llvmType(target), "show.value");
  builder_.CreateStore(function->getArg(0), slot);
  builder_.CreateCall(valuePrinterFor(target), {slot, sink});
  auto *finish = runtimeFn("thesis_format_sink_finish", llvm::FunctionType::get(ptr_, {ptr_}, false));
  builder_.CreateRet(builder_.CreateCall(finish, {sink}));
}

void Emitter::emitFunction(const FnDecl &fn) {
  auto found = fns_.find(fn.name); if (found == fns_.end()) return;
  auto savedScope = std::move(scope_), savedSlots = std::move(slots_);
  auto savedTypes = std::move(slotTy_); auto savedWritable = std::move(writable_);
  auto savedScopes = std::move(scopeStack_); auto savedFrames = std::move(lifetimeFrames_);
  auto savedEvals = std::move(evalFrames_); auto savedBreaks = std::move(breakStack_);
  auto savedContinues = std::move(continueStack_); auto savedLoop = std::move(loopOwned_);
  auto savedBreakOwned = std::move(breakOwned_); const Ty savedReturn = returnType_;
  auto savedMovable = std::move(movableReads_); auto savedParamRoots = std::move(paramRoots_);
  auto savedHandles = std::move(taskHandleSlots_);
  auto savedChannels = std::move(channelSlots_);
  scope_.clear(); slots_.clear(); slotTy_.clear(); writable_.clear(); scopeStack_.clear();
  lifetimeFrames_.clear(); evalFrames_.clear(); breakStack_.clear(); continueStack_.clear();
  loopOwned_.clear(); breakOwned_.clear(); paramRoots_.clear(); taskHandleSlots_.clear();
  channelSlots_.clear();
  // 判据只依赖推断层写好的类型，所以在这里一次算完；发射期只查集合。
  movableReads_ = movableReads(fn);
  const bool savedEmittingBody = emittingFunctionBody_;
  emittingFunctionBody_ = true;
  auto *function = found->second;
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", function)); beginLifetime();
  currentFunction_ = fn.sourceName.empty() ? fn.name : fn.sourceName;
  currentFnKey_ = fn.name;
  currentLlvmFn_ = function;
  // P0-4：函数入口先挂 subprogram 与第一行的位置，后面每条语句/调用点再推进行号。
  attachSubprogram(function, currentFunction_, fn.line);
  setDebugLoc(fn.line);
  // 调用链（4.6 / 6.5）：入口登记一帧。文件是 `Program.file`，和陷阱的「位置」
  // 行同一个来源；函数名用**源码名**（泛型实例显示用户写的那个名字）。
  builder_.CreateCall(mod_.getFunction("thesis_frame_push"),
                      {rawStringConstant(embeddedFile()), rawStringConstant(currentFunction_)});
  // 6.3 B 期安全点①：函数入口。它覆盖「递归不让出」；循环回边覆盖「长循环
  // 不让出」。没有 `spawn` 的程序一条都不发（`tasksUsed_` 是程序级判据）。
  emitFunctionSafepoint();
  const size_t declaration = functionIndex(fn.name);
  const Ty result = typed_.fnRet.count(declaration) ? typed_.fnRet.at(declaration) : Ty(Ty::Unit);
  returnType_ = result; auto argument = function->arg_begin();
  for (size_t i = 0; i < fn.params.size(); ++i, ++argument) {
    const std::string &name = fn.params[i].name;
    argument->setName(name); scope_[name] = &*argument;
    const Ty &type = typed_.fnParams.at(declaration).at(i);
    slotTy_[name] = type;
    if (!adoptedParams_.count({fn.name, i}) || !needsRc(type)) continue;
    // 形参收养：这一份引用归本帧所有。调用点在 `handOverArgument` 里已经把它
    // 交过来了（可转移读交出捐赠者的那一份，其余 retain），所以这里只登记
    // 释放点、不再 retain。帧退出时 `unwindLifetimes(0)` 释放它；若某次可转移
    // 读又把它交了出去，`takeDonor` 已经把 `active` 清零，这里就会跳过。
    auto *holder = createEntryAlloca(llvmType(type), "param.owned");
    registerOwnedSlot(holder, type);
    builder_.CreateStore(&*argument, holder);
    builder_.CreateStore(llvm::ConstantInt::getTrue(ctx_), roots_.at(ownedSlots_.at(holder)).active);
    paramRoots_[name] = ownedSlots_.at(holder);
  }
  for (const Stmt &statement : fn.prelude) {
    beginLifetime(true);
    setDebugLoc(statement.line);
    if (statement.isBinding() && !statement.tupleNames.empty()) {
      // 解构：先把元组整份落到一个临时槽，再按位置取出每个字段，各自建一个
      // 具名槽位（和普通 `let` 一样有自己的所有权根）。
      const Ty &tupleTy = statement.expr.ty;
      const EmitValue whole = emitBindingInitializer(statement.expr);
      auto *holder = createEntryAlloca(llvmType(tupleTy), "tuple.whole");
      registerOwnedSlot(holder, tupleTy);
      storeOwned(holder, tupleTy, whole);
      for (size_t i = 0; i < statement.tupleNames.size(); ++i) {
        const std::string &name = statement.tupleNames[i];
        if (name == "_") continue;
        const Ty &fieldTy = tupleTy.fields[i];
        slotTy_[name] = fieldTy; writable_.insert(name);
        auto *slot = createEntryAlloca(llvmType(fieldTy), name);
        registerOwnedSlot(slot, fieldTy);
        slots_[name] = slot;
        declareLocal(name, slot, fieldTy, statement.line);
        builder_.CreateStore(builder_.CreateExtractValue(builder_.CreateLoad(llvmType(tupleTy), holder),
                                                        static_cast<unsigned>(i)), slot);
      }
      endLifetime();
      continue;
    }
    if (statement.isBinding()) {
      auto value = emitBindingInitializer(statement.expr); const Ty &type = statement.expr.ty;
      slotTy_[statement.name] = type; writable_.insert(statement.name);
      if (type.isUnit()) scope_[statement.name] = nullptr;
      else { auto *slot = createEntryAlloca(llvmType(type), statement.name);
        registerOwnedSlot(slot, type); storeOwned(slot, type, value); slots_[statement.name] = slot;
        declareLocal(statement.name, slot, type, statement.line);
        // 6.1：任务句柄的寿命就是函数体。出口逐条销毁（必要时等待），
        // 缓存的结果由类型感知的析构函数释放。
        if (statement.expr.kind == ExprKind::Spawn && type.kind == Ty::Task)
          taskHandleSlots_.push_back({slot, taskResultDropFor(statement.expr)});
        // 并发 B 期切片：通道的寿命也是函数体。出口先 close（叫醒阻塞的
        // send / recv），等任务都收尾之后再销毁缓冲（规则九）。
        if (type.isChannel() && statement.expr.kind == ExprKind::Call &&
            statement.expr.callee().kind == ExprKind::Ident &&
            statement.expr.callee().text == "channel")
          channelSlots_.push_back({slot, type}); }
    } else emitExpr(statement.expr);
    endLifetime();
  }
  auto *exit = llvm::BasicBlock::Create(ctx_, "fn.return", function);
  auto *resultSlot = result.isUnit() ? nullptr : createEntryAlloca(llvmType(result), "fn.result");
  for (const Clause &clause : fn.clauses) {
    auto *hit = llvm::BasicBlock::Create(ctx_, nextLabel("when.hit"), function);
    llvm::BasicBlock *next = nullptr;
    setDebugLoc(clause.line);
    if (clause.kind == Clause::When) {
      next = llvm::BasicBlock::Create(ctx_, nextLabel("when.next"), function);
      beginLifetime(true); auto *condition = emitExpr(clause.cond); endLifetime();
      builder_.CreateCondBr(condition, hit, next);
    } else builder_.CreateBr(hit);
    builder_.SetInsertPoint(hit); beginLifetime(true); auto value = emitValue(clause.body);
    if (!builder_.GetInsertBlock()->getTerminatorOrNull() && !result.isUnit())
      builder_.CreateStore(prepareReturn(value, result), resultSlot);
    endLifetime(); closeTo(exit);
    if (next) builder_.SetInsertPoint(next); else break;
  }
  closeTo(exit); builder_.SetInsertPoint(exit); unwindLifetimes(0);
  // 并发 B 期切片：出口先关闭本函数的通道，让阻塞在 send / recv 上的子任务
  // 看见「关了」而不是等着；然后才逐个收尾任务（销毁会先置取消位再等待）。
  for (const auto &channel : channelSlots_) {
    llvm::Value *value = builder_.CreateLoad(ptr_, channel.first, "channel.handle");
    builder_.CreateCall(runtimeFn("thesis_channel_close",
                                  llvm::FunctionType::get(voidTy_, {ptr_}, false)),
                        {value});
  }
  // 6.1 规则三/五：函数返回前把本函数启动的任务全部收尾。句柄逃不出去
  // （T0475），所以这里看到的就是全部任务。先广播取消，再逐个等待；
  // 否则先等的任务可能依赖另一个尚未收到取消请求的任务。
  for (const auto &handle : taskHandleSlots_) {
    auto *value = builder_.CreateLoad(ptr_, handle.first, "task.cancel.handle");
    builder_.CreateCall(runtimeFn("thesis_task_cancel",
                                  llvm::FunctionType::get(voidTy_, {ptr_}, false)), {value});
  }
  for (const auto &handle : taskHandleSlots_) {
    llvm::Value *value = builder_.CreateLoad(ptr_, handle.first, "task.handle");
    builder_.CreateCall(runtimeFn("thesis_task_destroy",
                                  llvm::FunctionType::get(voidTy_, {ptr_}, false)),
                        {value});
  }
  // 子任务都收尾之后，通道不会再有别人碰：取空缓冲、释放残留值、销毁句柄。
  for (const auto &channel : channelSlots_) {
    llvm::Value *value = builder_.CreateLoad(ptr_, channel.first, "channel.handle");
    builder_.CreateCall(runtimeFn("thesis_channel_destroy",
                                  llvm::FunctionType::get(voidTy_, {ptr_}, false)),
                        {value});
  }
  if (result.isUnit()) {
    builder_.CreateCall(mod_.getFunction("thesis_frame_pop"), {});
    builder_.CreateRetVoid();
  } else {
    auto *value = builder_.CreateLoad(llvmType(result), resultSlot);
    // `Result` 函数的出口：Err 时把当前帧表记成「最近一次错误的调用链」。
    // 记在这里而不是构造 `Err` 时，是因为「返回 Err」才是错误往上走的时刻；
    // 内层的记录更深，`thesis_err_note` 只让更深的赢，外层转手不会覆盖它。
    if (result.kind == Ty::Result && result.ok && result.err && !result.resultPartial) {
      auto *tag = builder_.CreateExtractValue(value, 0, "result.tag");
      builder_.CreateCall(mod_.getFunction("thesis_err_note"),
                          {builder_.CreateZExt(tag, i32_, "result.tag.i32")});
    }
    builder_.CreateCall(mod_.getFunction("thesis_frame_pop"), {});
    builder_.CreateRet(value);
  }
  lifetimeFrames_.clear();
  scope_ = std::move(savedScope); slots_ = std::move(savedSlots); slotTy_ = std::move(savedTypes);
  writable_ = std::move(savedWritable); scopeStack_ = std::move(savedScopes);
  lifetimeFrames_ = std::move(savedFrames); evalFrames_ = std::move(savedEvals);
  breakStack_ = std::move(savedBreaks); continueStack_ = std::move(savedContinues);
  loopOwned_ = std::move(savedLoop); breakOwned_ = std::move(savedBreakOwned); returnType_ = savedReturn;
  movableReads_ = std::move(savedMovable); paramRoots_ = std::move(savedParamRoots);
  emittingFunctionBody_ = savedEmittingBody;
  taskHandleSlots_ = std::move(savedHandles);
  channelSlots_ = std::move(savedChannels);
}
}  // namespace thesis::emit_detail

