// 6.1 A 期：`spawn` / `join` 的发射（一对一线程）。
//
// 形状与规则见 specs/concurrency-syntax-design.md 规则一/二/三/五/十，
// 内存侧的约定见 concurrency-memory-design.md §7（值怎么跨任务）与 §12 第 8 步。
//
// 每个 `spawn` 结点生成两个内部函数：
//
//   __thesis_task_body_N(ptr ctx, ptr result)   工作线程的入口
//   __thesis_task_drop_N(ptr result)            句柄销毁时释放缓存的结果
//
// 父任务在启动前做三件事：
//   1. 把实参按值拷进一块堆上的上下文（每一份都自有一份引用）；
//   2. 对每个跨界的实参对象图调用 `thesis_share`（6.1 一律标记，不做小对象拷贝）；
//   3. 调 `thesis_spawn`，拿到不透明句柄。
//
// 工作线程在返回前把**结果**也标成共享：结果里的对象是在工作线程上分配的，
// 如果直接交给父线程，记账还留在那个已经退出的线程上。标记之后结果在进程级
// 统计里，父线程的 `join` 用原子加一取一份引用，句柄销毁时原子减一。
#include "thesis/emit_internal.h"

#include <utility>

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

llvm::Function *Emitter::shareVisitor() {
  if (shareVisitor_ != nullptr) return shareVisitor_;
  auto *function = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false),
      llvm::GlobalValue::InternalLinkage, "__thesis_edge_share", mod_);
  shareVisitor_ = function;
  llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", function));
  out.CreateCall(runtimeFn("thesis_share", llvm::FunctionType::get(voidTy_, {ptr_}, false)),
                 {&*function->arg_begin()});
  out.CreateRetVoid();
  return function;
}

/// 把一个值（连同它指向的整张对象图）标成共享。
///
/// `address` 是**值的地址**（栈槽、上下文里的字段或结果槽），不是对象指针：
/// `valueVisitFor` 已经知道「怎么从一个值走到它的每一条托管边」，它对每条边
/// 调用一次 visitor；这里让 visitor 调 `thesis_share`，于是标记沿类型表往下走。
void Emitter::markShared(llvm::Value *address, const Ty &type) {
  if (!needsRc(type)) return;
  builder_.CreateCall(valueVisitFor(type),
                      {address, shareVisitor(), llvm::Constant::getNullValue(ptr_)});
}

llvm::Function *Emitter::taskResultDropFor(const Expr &spawn) {
  auto found = taskDrops_.find(&spawn);
  if (found != taskDrops_.end()) return found->second;
  const Ty result = *spawn.ty.element;
  if (!needsRc(result)) return nullptr;
  auto *function = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {ptr_}, false),
      llvm::GlobalValue::InternalLinkage, "__thesis_task_drop_" + std::to_string(taskCounter_), mod_);
  taskDrops_[&spawn] = function;
  llvm::IRBuilderBase::InsertPointGuard insertion(builder_);
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", function));
  llvm::Value *value = builder_.CreateLoad(llvmType(result), &*function->arg_begin(), "task.cached");
  // 缓存的那一份引用归句柄；销毁时按类型释放。结果在启动时已经被标成共享，
  // 所以这条释放走原子路径。
  dropValue(value, result);
  builder_.CreateRetVoid();
  return function;
}

llvm::Function *Emitter::taskBodyFor(const Expr &spawn) {
  auto found = taskBodies_.find(&spawn);
  if (found != taskBodies_.end()) return found->second;
  const Expr &call = spawn.childAt(0);
  const std::string name = call.callee().text;
  auto callee = fns_.find(name);
  if (callee == fns_.end()) bug("spawn 的目标不是用户函数 " + name);
  const size_t index = functionIndex(name);
  const std::vector<Ty> &params = typed_.fnParams.at(index);
  const Ty result = *spawn.ty.element;

  std::vector<llvm::Type *> fields;
  for (const Ty &parameter : params) fields.push_back(parameter.isUnit() ? i8_ : llvmType(parameter));
  auto *contextTy = llvm::StructType::get(ctx_, fields);

  auto *function = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false),
      llvm::GlobalValue::InternalLinkage, "__thesis_task_body_" + std::to_string(taskCounter_++), mod_);
  taskBodies_[&spawn] = function;
  llvm::IRBuilderBase::InsertPointGuard insertion(builder_);
  // 入口 thunk 是**另一个函数**：作用域、可转移读、形参 root 都不能漏进去。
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
  movableReads_.clear(); returnType_ = Ty(Ty::Unit);

  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", function));
  llvm::Value *context = &*function->arg_begin();
  llvm::Value *resultSlot = &*std::next(function->arg_begin());
  std::vector<llvm::Value *> values;
  for (size_t i = 0; i < params.size(); ++i) {
    if (params[i].isUnit()) { values.push_back(llvm::ConstantInt::get(i8_, 0)); continue; }
    llvm::Value *address = builder_.CreateStructGEP(contextTy, context, i);
    values.push_back(builder_.CreateLoad(llvmType(params[i]), address, "task.arg"));
  }
  llvm::Value *returned = builder_.CreateCall(callee->second, values, "task.call");
  if (!result.isUnit()) builder_.CreateStore(returned, resultSlot);
  // 结果跨回父任务：先标共享，父线程的 join / 句柄销毁都走原子路径。
  markShared(resultSlot, result);
  // 上下文里的实参归工作线程：被调方收养的不动（它会在自己出口释放），
  // 其余在这里释放。共享对象上的这两次加减都是原子的。
  for (size_t i = 0; i < params.size(); ++i) {
    if (params[i].isUnit() || !needsRc(params[i])) continue;
    if (adoptedParams_.count({name, i})) continue;
    dropValue(values[i], params[i]);
  }
  builder_.CreateRetVoid();

  scope_ = std::move(savedScope); slots_ = std::move(savedSlots); slotTy_ = std::move(savedTypes);
  writable_ = std::move(savedWritable); scopeStack_ = std::move(savedScopes);
  lifetimeFrames_ = std::move(savedFrames); evalFrames_ = std::move(savedEvals);
  breakStack_ = std::move(savedBreaks); continueStack_ = std::move(savedContinues);
  loopOwned_ = std::move(savedLoop); breakOwned_ = std::move(savedBreakOwned); returnType_ = savedReturn;
  movableReads_ = std::move(savedMovable); paramRoots_ = std::move(savedParamRoots);
  taskHandleSlots_ = std::move(savedHandles);
  channelSlots_ = std::move(savedChannels);
  return function;
}

llvm::Value *Emitter::emitSpawn(const Expr &e) {
  const Expr &call = e.childAt(0);
  const std::string name = call.callee().text;
  auto callee = fns_.find(name);
  if (callee == fns_.end()) bug("spawn 的目标不是用户函数 " + name);
  const FnDecl *decl = nullptr;
  for (const Decl &d : program_.decls)
    if (d.kind == Decl::Fn && d.fn.name == name) { decl = &d.fn; break; }
  if (decl == nullptr) bug("找不到被 spawn 的函数的声明 " + name);
  const size_t index = functionIndex(name);
  const std::vector<Ty> &params = typed_.fnParams.at(index);
  const Ty result = *e.ty.element;

  std::vector<llvm::Type *> fields;
  for (const Ty &parameter : params) fields.push_back(parameter.isUnit() ? i8_ : llvmType(parameter));
  auto *contextTy = llvm::StructType::get(ctx_, fields);
  llvm::Value *context = builder_.CreateCall(
      runtimeFn("thesis_task_context_new", llvm::FunctionType::get(ptr_, {i64_}, false)),
      {llvm::ConstantExpr::getSizeOf(contextTy)}, "task.context");

  // 实参按值拷进上下文。缺省参数在这里（父任务里）求值，和普通调用的时刻一致。
  std::vector<llvm::Value *> values;
  for (size_t i = 0; i < params.size(); ++i) {
    llvm::Value *owned = nullptr;
    if (i < call.argCount()) {
      owned = take(emitArgument(call.argAt(i)));
      if (params[i].isUnit()) owned = llvm::ConstantInt::get(i8_, 0);
      else if (owned == nullptr) bug("spawn 的实参求值失败:" + name);
    } else {
      if (i >= decl->params.size() || !decl->params[i].hasDefault)
        bug("spawn 调用缺少必填参数 " + name);
      pushScope();
      for (size_t j = 0; j < values.size(); ++j) {
        scope_[decl->params[j].name] = values[j];
        slotTy_[decl->params[j].name] = params[j];
      }
      beginLifetime(true);
      EmitValue fallback = emitArgument(decl->params[i].defaultExpr);
      owned = take(fallback);
      endLifetime();
      popScope();
      if (params[i].isUnit()) owned = llvm::ConstantInt::get(i8_, 0);
    }
    auto *address = builder_.CreateStructGEP(contextTy, context, i);
    builder_.CreateStore(owned, address);
    values.push_back(owned);
    // 规则十一：值过口子之前一定经过标记（§7）。6.1 不做小对象拷贝优化。
    markShared(address, params[i]);
  }

  llvm::Function *body = taskBodyFor(e);
  llvm::Function *drop = taskResultDropFor(e);
  llvm::Value *handle = builder_.CreateCall(
      runtimeFn("thesis_spawn", llvm::FunctionType::get(ptr_, {ptr_, ptr_, i64_, ptr_}, false)),
      {body, context, llvm::ConstantExpr::getSizeOf(llvmType(result)),
       drop != nullptr ? static_cast<llvm::Value *>(drop) : llvm::Constant::getNullValue(ptr_)},
      "task.handle");
  return handle;
}

llvm::Value *Emitter::emitJoin(const Expr &e) {
  llvm::Value *handle = emitArgument(e.argAt(0)).ir;
  llvm::Value *address = builder_.CreateCall(
      runtimeFn("thesis_join", llvm::FunctionType::get(ptr_, {ptr_}, false)), {handle}, "task.result");
  if (e.ty.isUnit()) return nullptr;
  llvm::Value *value = builder_.CreateLoad(llvmType(e.ty), address, "task.value");
  // 句柄缓存着结果的那一份引用，销毁时才释放；`join` 交出的这一份要自己 retain。
  if (needsRc(e.ty)) value = copyValue(value, e.ty);
  return value;
}

llvm::Value *Emitter::emitJoinUntil(const Expr &e) {
  llvm::Value *handle = emitArgument(e.argAt(0)).ir;
  llvm::Value *clock = emitArgument(e.argAt(1)).ir;
  llvm::Value *deadline = emitArgument(e.argAt(2)).ir;
  // 运行期返回 1 = 任务已结束（结果槽有效）、0 = 到点了（任务已被取消并收尾）。
  // 两种结局任务都已收尾，所以这里不需要等第二轮。
  llvm::Value *status = builder_.CreateCall(
      runtimeFn("thesis_join_until", llvm::FunctionType::get(i64_, {ptr_, ptr_, i64_}, false)),
      {handle, clock, deadline}, "join.until");
  const Ty &result = *e.ty.element;
  llvm::StructType *optionTy = llvm::cast<llvm::StructType>(llvmType(e.ty));
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *someBlock = llvm::BasicBlock::Create(ctx_, "join.some", fn);
  auto *noneBlock = llvm::BasicBlock::Create(ctx_, "join.none", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "join.done", fn);
  builder_.CreateCondBr(builder_.CreateICmpNE(status, llvm::ConstantInt::get(i64_, 0)), someBlock,
                        noneBlock);
  builder_.SetInsertPoint(someBlock);
  llvm::Value *some = llvm::Constant::getNullValue(optionTy);
  some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0, "some.tag");
  if (!result.isUnit()) {
    // `join_until` 内部已经 join 过（必要时置取消位并等收尾），这里再取一次
    // 缓存的结果槽：`thesis_join` 是幂等的，第二次只返回指针。
    llvm::Value *address = builder_.CreateCall(
        runtimeFn("thesis_join", llvm::FunctionType::get(ptr_, {ptr_}, false)), {handle},
        "join.until.result");
    llvm::Value *value = builder_.CreateLoad(llvmType(result), address, "join.until.value");
    if (needsRc(result)) value = copyValue(value, result);
    some = builder_.CreateInsertValue(some, value, 1, "some.value");
  }
  builder_.CreateBr(done);
  llvm::BasicBlock *someEnd = builder_.GetInsertBlock();
  builder_.SetInsertPoint(noneBlock);
  llvm::Value *none = llvm::Constant::getNullValue(optionTy);
  none = builder_.CreateInsertValue(none, llvm::ConstantInt::get(i8_, 0), 0, "none.tag");
  builder_.CreateBr(done);
  llvm::BasicBlock *noneEnd = builder_.GetInsertBlock();
  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(optionTy, 2, "join.until.option");
  phi->addIncoming(some, someEnd);
  phi->addIncoming(none, noneEnd);
  return ownedResult(phi, e.ty);
}

llvm::Function *Emitter::channelDropFor(const Ty &element) {
  if (!needsRc(element)) return nullptr;
  const std::string key = valueTypeKey(element);
  auto found = channelDrops_.find(key);
  if (found != channelDrops_.end()) return found->second;
  auto *function = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {ptr_}, false),
      llvm::GlobalValue::InternalLinkage,
      "__thesis_channel_drop_" + std::to_string(channelDrops_.size()), mod_);
  channelDrops_[key] = function;
  llvm::IRBuilderBase::InsertPointGuard insertion(builder_);
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", function));
  // `slot` 指向缓冲里的一项；那一项的引用归通道，销毁时释放。
  llvm::Value *value = builder_.CreateLoad(llvmType(element), &*function->arg_begin(), "channel.slot");
  dropValue(value, element);
  builder_.CreateRetVoid();
  return function;
}

llvm::Value *Emitter::emitChannelNew(const Expr &e) {
  const Ty &channel = e.ty;
  if (!channel.isChannel() || !channel.element) bug("channel 调用没有通道类型");
  const Ty &element = *channel.element;
  llvm::Value *capacity = emitArgument(e.argAt(0)).ir;
  llvm::Type *slotTy = element.isUnit() ? i8_ : llvmType(element);
  llvm::Function *drop = channelDropFor(element);
  return builder_.CreateCall(
      runtimeFn("thesis_channel_new", llvm::FunctionType::get(ptr_, {i64_, i64_, ptr_}, false)),
      {capacity, llvm::ConstantExpr::getSizeOf(slotTy),
       drop != nullptr ? static_cast<llvm::Value *>(drop) : llvm::Constant::getNullValue(ptr_)},
      "channel");
}

llvm::Value *Emitter::emitChannelSend(const Expr &e) {
  llvm::Value *channel = emitArgument(e.argAt(0)).ir;
  const Ty &channelTy = e.argAt(0).ty;
  if (!channelTy.isChannel() || !channelTy.element) bug("send 的第一个实参不是通道");
  const Ty &element = *channelTy.element;
  llvm::Type *slotTy = element.isUnit() ? i8_ : llvmType(element);
  EmitValue argument = emitArgument(e.argAt(1));
  llvm::Value *value = nullptr;
  if (element.isUnit()) {
    value = llvm::ConstantInt::get(i8_, 0);
  } else if (!needsRc(element)) {
    value = argument.ir;
  } else if (argument.ownership == Ownership::OwnedTemp) {
    // 这一份引用直接交给通道；失败路径再还回来（下面）。
    value = take(argument);
  } else {
    // 借来的值要自己持有一份：通道（和它的接收者）可能活得比这个表达式长。
    value = copyValue(argument.ir, element);
  }
  auto *slot = createEntryAlloca(slotTy, "send.value");
  builder_.CreateStore(value, slot);
  // 值要跨线程交给接收者：先标共享（§7），之后两边的加减都走原子路径。
  // 同线程的自送自收也走这条，语义上只是多一次「已共享」标记。
  markShared(slot, element);
  llvm::Value *sent = builder_.CreateCall(
      runtimeFn("thesis_channel_send", llvm::FunctionType::get(i64_, {ptr_, ptr_}, false)),
      {channel, slot}, "channel.sent");
  llvm::Value *accepted = builder_.CreateICmpNE(sent, llvm::ConstantInt::get(i64_, 0), "channel.accepted");
  if (needsRc(element) && !element.isUnit()) {
    // 通道已关 / 任务被取消：值没被收下，那一份引用还在我们手上，得释放。
    llvm::Function *fn = builder_.GetInsertBlock()->getParent();
    auto *rejected = llvm::BasicBlock::Create(ctx_, "send.rejected", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "send.done", fn);
    builder_.CreateCondBr(accepted, done, rejected);
    builder_.SetInsertPoint(rejected);
    dropValue(builder_.CreateLoad(slotTy, slot, "send.rejected.value"), element);
    builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
  }
  return accepted;
}

llvm::Value *Emitter::emitChannelRecv(const Expr &e) {
  llvm::Value *channel = emitArgument(e.argAt(0)).ir;
  const Ty &channelTy = e.argAt(0).ty;
  if (!channelTy.isChannel() || !channelTy.element) bug("recv 的实参不是通道");
  const Ty &element = *channelTy.element;
  llvm::Type *slotTy = element.isUnit() ? i8_ : llvmType(element);
  auto *slot = createEntryAlloca(slotTy, "recv.value");
  llvm::Value *received = builder_.CreateCall(
      runtimeFn("thesis_channel_recv", llvm::FunctionType::get(i64_, {ptr_, ptr_}, false)),
      {channel, slot}, "channel.received");
  llvm::StructType *optionTy = llvm::cast<llvm::StructType>(llvmType(e.ty));
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *someBlock = llvm::BasicBlock::Create(ctx_, "recv.some", fn);
  auto *noneBlock = llvm::BasicBlock::Create(ctx_, "recv.none", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "recv.done", fn);
  builder_.CreateCondBr(builder_.CreateICmpNE(received, llvm::ConstantInt::get(i64_, 0)), someBlock,
                        noneBlock);
  builder_.SetInsertPoint(someBlock);
  llvm::Value *some = llvm::Constant::getNullValue(optionTy);
  some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0, "some.tag");
  if (!element.isUnit()) {
    // 缓冲里的那一项把引用**搬**给了我们：通道已经把它从计数里去掉，
    // 不会在 destroy 时再释放一次。
    llvm::Value *value = builder_.CreateLoad(slotTy, slot, "recv.value.load");
    some = builder_.CreateInsertValue(some, value, 1, "some.value");
  }
  builder_.CreateBr(done);
  llvm::BasicBlock *someEnd = builder_.GetInsertBlock();
  builder_.SetInsertPoint(noneBlock);
  // `None` 的负载填 null：ptr 槽里留垃圾会让一个写得松的 `match` 拿到野指针。
  llvm::Value *none = llvm::Constant::getNullValue(optionTy);
  none = builder_.CreateInsertValue(none, llvm::ConstantInt::get(i8_, 0), 0, "none.tag");
  builder_.CreateBr(done);
  llvm::BasicBlock *noneEnd = builder_.GetInsertBlock();
  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(optionTy, 2, "recv.option");
  phi->addIncoming(some, someEnd);
  phi->addIncoming(none, noneEnd);
  return ownedResult(phi, e.ty);
}

llvm::Value *Emitter::emitChannelClose(const Expr &e) {
  llvm::Value *channel = emitArgument(e.argAt(0)).ir;
  builder_.CreateCall(runtimeFn("thesis_channel_close",
                                llvm::FunctionType::get(voidTy_, {ptr_}, false)),
                      {channel});
  return nullptr;
}

}  // namespace thesis::emit_detail
