#include "thesis/emit_internal.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {
llvm::Value *Emitter::emitClosure(const Expr &e) {
  if (e.captureTypes.size() != e.captures.size()) bug("closure capture layout mismatch");
  auto *thunk = thunkFor(e);
  llvm::Value *closure = llvm::Constant::getNullValue(closureTy_);
  closure = builder_.CreateInsertValue(closure, thunk, 0);
  if (e.captures.empty()) return immortalResult(closure, e.ty);
  std::vector<llvm::Type *> fields;
  for (const Ty &type : e.captureTypes) fields.push_back(type.isUnit() ? i8_ : llvmType(type));
  auto *envTy = llvm::StructType::get(ctx_, fields);
  auto *env = builder_.CreateCall(mod_.getFunction("thesis_alloc"),
      {llvm::ConstantInt::get(i32_, environmentHeapType(e.captureTypes)), llvm::ConstantExpr::getSizeOf(envTy)}, "closure.env");
  builder_.CreateStore(llvm::Constant::getNullValue(envTy), env);
  closure = builder_.CreateInsertValue(closure, env, 1);
  auto result = trackOwned(closure, e.ty);
  for (size_t i = 0; i < e.captures.size(); ++i) {
    const Ty &type = e.captureTypes[i];
    llvm::Value *value = type.isUnit() ? llvm::ConstantInt::get(i8_, 0)
        : copyValue(emitIdentValue(makeIdent(e.captures[i], e.line)), type);
    builder_.CreateStore(value, builder_.CreateStructGEP(envTy, env, i));
  }
  return publish(result);
}

llvm::Function *Emitter::thunkFor(const Expr &closure) {
  auto found = thunks_.find(&closure); if (found != thunks_.end()) return found->second;
  const Ty &signature = closure.ty; const Ty result = signature.ret ? *signature.ret : Ty(Ty::Unit);
  std::vector<llvm::Type *> parameters{ptr_};
  for (const Ty &parameter : signature.params) parameters.push_back(llvmType(parameter));
  auto *function = llvm::Function::Create(llvm::FunctionType::get(result.isUnit() ? voidTy_ : llvmType(result), parameters, false),
      llvm::GlobalValue::InternalLinkage, "__thesis_closure_" + std::to_string(closureCounter_++), mod_);
  thunks_[&closure] = function; llvm::IRBuilderBase::InsertPointGuard insertion(builder_);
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
  loopOwned_.clear(); breakOwned_.clear(); returnType_ = result; taskHandleSlots_.clear();
  channelSlots_.clear();
  // 闭包体是**另一个函数**：捕获没有出让方（环境里那一份归闭包所有），
  // 形参也不是收养来的。所以 thunk 里不转移，两个集合清空更省得推理。
  movableReads_.clear(); paramRoots_.clear();
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", function)); beginLifetime();
  // 调用链（4.6 / 6.5）：闭包体也是函数，崩在里面时链上要看得见它。
  // 它是编译器造出来的，没有自己的源码名，所以挂到外层函数名下加「的闭包」。
  // 例子里的闭包（`list_sort_by` 之类）落在驱动器里，没有外层可挂。
  const std::string frameName =
      emittingFunctionBody_ && !currentFunction_.empty() ? currentFunction_ + " 的闭包" : "闭包";
  builder_.CreateCall(mod_.getFunction("thesis_frame_push"),
                      {rawStringConstant(embeddedFile()), rawStringConstant(frameName)});
  std::vector<llvm::Type *> fields;
  for (const Ty &type : closure.captureTypes) fields.push_back(type.isUnit() ? i8_ : llvmType(type));
  auto *envTy = llvm::StructType::get(ctx_, fields);
  llvm::Value *env = &*function->arg_begin();
  for (size_t i = 0; i < closure.captures.size(); ++i) {
    const Ty &type = closure.captureTypes[i];
    scope_[closure.captures[i]] = type.isUnit() ? nullptr
        : builder_.CreateLoad(llvmType(type), builder_.CreateStructGEP(envTy, env, i), closure.captures[i]);
    slotTy_[closure.captures[i]] = type;
  }
  auto parameter = function->arg_begin(); ++parameter;
  for (size_t i = 0; i < closure.closureParams.size(); ++i, ++parameter) {
    parameter->setName(closure.closureParams[i].name);
    scope_[closure.closureParams[i].name] = &*parameter; slotTy_[closure.closureParams[i].name] = signature.params[i];
  }
  beginLifetime(true); auto body = emitValue(closure.childAt(0));
  llvm::Value *out = nullptr;
  if (!builder_.GetInsertBlock()->getTerminatorOrNull() && !result.isUnit()) out = prepareReturn(body, result);
  endLifetime();
  if (!builder_.GetInsertBlock()->getTerminatorOrNull()) {
    unwindLifetimes(0);
    builder_.CreateCall(mod_.getFunction("thesis_frame_pop"), {});
    if (result.isUnit()) builder_.CreateRetVoid(); else builder_.CreateRet(out);
  }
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
}  // namespace thesis::emit_detail
