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
  scope_.clear(); slots_.clear(); slotTy_.clear(); writable_.clear(); scopeStack_.clear();
  lifetimeFrames_.clear(); evalFrames_.clear(); breakStack_.clear(); continueStack_.clear();
  loopOwned_.clear(); breakOwned_.clear(); paramRoots_.clear(); taskHandleSlots_.clear();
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

}  // namespace thesis::emit_detail
