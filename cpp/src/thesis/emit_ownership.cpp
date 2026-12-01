#include "thesis/emit_internal.h"
#include <algorithm>
#include <functional>
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

bool Emitter::needsRc(const Ty &type) const {
  std::set<std::string> active;
  std::function<bool(const Ty &)> check = [&](const Ty &t) {
    switch (t.kind) {
      case Ty::Unit: case Ty::Int: case Ty::Float: case Ty::Bool: return false;
      case Ty::Text: case Ty::Path: case Ty::Bytes: case Ty::List: case Ty::Collection: case Ty::Closure: return true;
      // ROADMAP 7.4：`Decimal` 是 16 字节的**纯值**（`{ i64, i64 }`），和 `Float`
      // 同性质 —— 放进 List 元素、Map 值、枚举字段都不需要一条 RC 边。
      // `BigInt` 和 `FloatArray` 大小不定、只能上堆，所以它们是托管指针。
      // 这一处漏登记的后果是所有含它们的程序都漏内存，而 leak-check 会红。
      case Ty::Decimal: return false;
      case Ty::BigInt: case Ty::FloatArray: return true;
      // 能力是 null 或一个假能力句柄；两者都不归发射器所有，不参与引用计数。
      case Ty::Capability: return false;
      // Native network resources use separate evaluation/binding cleanup
      // records; they do not participate in value reference counting.
      case Ty::Resource: return false;
      // 6.1：任务句柄的寿命等于创建它的函数体，由出口序列 join + 销毁；
      // 它不是引用计数对象，所以没有 RC 边。
      case Ty::Task: return false;
      // specs/foreign-handle-design.md：C 句柄归 C 侧所有，运行时既不计数也不释放。
      // 释放的办法只有一个——把它传回 `free` / `destroy` 这样的 extern fn。
      case Ty::ForeignHandle: return false;
      case Ty::Sized: return false;
      case Ty::Tuple: {
        for (const Ty &field : t.fields)
          if (check(field)) return true;
        return false;
      }
      case Ty::Option: return t.element && check(*t.element);
      case Ty::Result: return (t.ok && check(*t.ok)) || (t.err && check(*t.err));
      case Ty::Variant: case Ty::Payload: {
        if (!active.insert(t.enumName).second) return false;
        auto found = enums_.find(t.enumName);
        if (found == enums_.end()) bug("missing ownership layout " + t.enumName);
        for (const auto &variant : found->second.fields)
          for (size_t i = 0; i < variant.second.size(); ++i)
            if (boxedField(t.enumName, variant.first, i) || check(variant.second[i])) return true;
        active.erase(t.enumName);
        return false;
      }
    }
    return false;
  };
  return check(type);
}

EmitValue Emitter::emitValue(const Expr &e) {
  // 后端诊断也要有行号（标准 ⑤）。表达式层是唯一知道「现在在发射哪一行」的地方，
  // 所以在这里记一个游标；emit_types 的文件布局诊断没有 Expr 可问，就用它。
  if (e.line != 0) currentLine_ = e.line;
  evalFrames_.push_back({});
  llvm::Value *value = emitExprRaw(e);
  auto result = evalFrames_.back().result;
  evalFrames_.pop_back();
  if (e.kind == ExprKind::Bind || isStmtExpr(e))
    return {value, Ty(Ty::Unit), Ownership::Trivial, 0, true};
  if (!needsRc(e.ty)) return {value, e.ty, Ownership::Trivial, 0, true};
  if (!result) bug(std::string("managed expression did not publish ownership: ") +
      exprKindName(e.kind) + " at line " + std::to_string(e.line));
  if (result->ir != value) bug("ownership result does not match expression");
  result->type = e.ty;
  return *result;
}

EmitValue Emitter::emitArgument(const Expr &e) {
  auto value = emitValue(e);
  if (value.ownership == Ownership::Borrowed && !value.stable && needsRc(value.type))
    value = trackOwned(copyValue(value.ir, value.type), value.type);
  return value;
}
llvm::Value *Emitter::emitExpr(const Expr &e) { return emitValue(e).ir; }
llvm::Value *Emitter::publish(const EmitValue &value) {
  if (evalFrames_.empty()) bug("publishing ownership outside an evaluation");
  evalFrames_.back().result = value;
  return value.ir;
}
llvm::Value *Emitter::borrowedResult(llvm::Value *v, const Ty &t, bool stable) {
  return publish({v, t, needsRc(t) ? Ownership::Borrowed : Ownership::Trivial, 0, stable});
}
llvm::Value *Emitter::immortalResult(llvm::Value *v, const Ty &t) {
  return publish({v, t, needsRc(t) ? Ownership::Immortal : Ownership::Trivial, 0, true});
}
llvm::Value *Emitter::ownedResult(llvm::Value *v, const Ty &t) { return publish(trackOwned(v, t)); }

size_t Emitter::beginLifetime(bool temporary) {
  lifetimeFrames_.push_back({{}, temporary, false, {}});
  return lifetimeFrames_.size() - 1;
}

void Emitter::registerNetworkResource(const Expr &expression, llvm::Value *handle) {
  if (lifetimeFrames_.empty()) bug("network resource without cleanup frame");
  const auto owner = resourceOwnerFrames_.find(&expression);
  const size_t frame = owner == resourceOwnerFrames_.end()
      ? lifetimeFrames_.size() - 1 : owner->second;
  if (frame >= lifetimeFrames_.size()) bug("invalid network resource owner frame");
  auto *slot = createEntryAlloca(ptr_, "net.resource");
  llvm::IRBuilder<> init(slot->getParent(), std::next(slot->getIterator()));
  init.CreateStore(llvm::ConstantPointerNull::get(ptr_), slot);
  builder_.CreateStore(handle, slot);
  lifetimeFrames_[frame].networkResources.push_back(slot);
}

EmitValue Emitter::emitBindingInitializer(const Expr &expression) {
  size_t frame = lifetimeFrames_.size();
  while (frame && lifetimeFrames_[frame - 1].temporary) --frame;
  if (!frame) bug("binding without lexical cleanup frame");
  auto saved = std::move(resourceOwnerFrames_);
  resourceOwnerFrames_.clear();
  std::function<bool(const Ty &)> resource = [&](const Ty &type) {
    if (type.isResource()) return type.enumName == "Listener" || type.enumName == "Connection";
    if (type.kind == Ty::Result) return type.ok && resource(*type.ok);
    if (type.kind == Ty::Option) return type.element && resource(*type.element);
    return false;
  };
  std::function<void(const Expr &)> mark = [&](const Expr &value) {
    if (!value.hasTy || !resource(value.ty)) return;
    resourceOwnerFrames_[&value] = frame - 1;
    // Only follow paths which contribute a resource result. In a match the
    // scrutinee can own the resource subsequently bound by a result arm.
    for (const Expr &child : value.children) mark(child);
  };
  mark(expression);
  auto result = emitValue(expression);
  resourceOwnerFrames_ = std::move(saved);
  return result;
}

TempId Emitter::registerRoot(llvm::AllocaInst *slot, const Ty &type, size_t frame) {
  if (!needsRc(type)) return 0;
  if (frame >= lifetimeFrames_.size()) bug("invalid ownership frame");
  auto *active = createEntryAlloca(i1_, "owner.active");
  llvm::IRBuilder<> init(active->getParent(), std::next(active->getIterator()));
  init.CreateStore(llvm::ConstantInt::getFalse(ctx_), active);
  const TempId id = nextRoot_++;
  roots_.emplace(id, OwnedRoot{slot, active, type, frame});
  lifetimeFrames_[frame].roots.push_back(id);
  return id;
}

EmitValue Emitter::trackOwned(llvm::Value *v, const Ty &type) {
  if (!needsRc(type)) return {v, type, Ownership::Trivial, 0, true};
  if (lifetimeFrames_.empty()) bug("owned value without cleanup frame");
  auto *slot = createEntryAlloca(llvmType(type), "temporary");
  const TempId id = registerRoot(slot, type, lifetimeFrames_.size() - 1);
  builder_.CreateStore(v, slot);
  builder_.CreateStore(llvm::ConstantInt::getTrue(ctx_), roots_.at(id).active);
  return {v, type, Ownership::OwnedTemp, id, true};
}

llvm::Value *Emitter::copyValue(llvm::Value *v, const Ty &type) {
  if (!needsRc(type)) return v;
  auto *slot = createEntryAlloca(llvmType(type), "copy.value");
  builder_.CreateStore(v, slot);
  builder_.CreateCall(valueOwnershipFor(type, true), {slot});
  return v;
}

llvm::Value *Emitter::take(const EmitValue &value) {
  if (value.ownership == Ownership::OwnedTemp) {
    const auto &root = roots_.at(value.root);
    builder_.CreateStore(llvm::ConstantInt::getFalse(ctx_), root.active);
    // A root created in this expression cannot be needed on a sibling path.
    // Outer roots retain their guarded cleanup record for branch-sensitive moves.
    if (root.frame + 1 == lifetimeFrames_.size()) {
      auto &ids = lifetimeFrames_.back().roots;
      ids.erase(std::remove(ids.begin(), ids.end(), value.root), ids.end());
    }
    return value.ir;
  }
  if (value.ownership == Ownership::Borrowed) return copyValue(value.ir, value.type);
  return value.ir;
}

void Emitter::noteReleaseEffect() {
  if (!lifetimeFrames_.empty()) lifetimeFrames_.back().releases = true;
}
void Emitter::dropValue(llvm::Value *v, const Ty &type) {
  if (!needsRc(type)) return;
  auto *slot = createEntryAlloca(llvmType(type), "drop.value");
  builder_.CreateStore(v, slot);
  builder_.CreateCall(valueOwnershipFor(type, false), {slot});
  noteReleaseEffect();
}

void Emitter::cleanupRoots(const ScopeFrame &frame) {
  for (auto it = frame.networkResources.rbegin(); it != frame.networkResources.rend(); ++it) {
    builder_.CreateCall(
        runtimeFn("thesis_net_close_raw", llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false)),
        {llvm::ConstantPointerNull::get(ptr_), builder_.CreateLoad(ptr_, *it)});
    builder_.CreateStore(llvm::ConstantPointerNull::get(ptr_), *it);
  }
  for (auto it = frame.roots.rbegin(); it != frame.roots.rend(); ++it) {
    const auto &root = roots_.at(*it);
    auto *fn = builder_.GetInsertBlock()->getParent();
    auto *drop = llvm::BasicBlock::Create(ctx_, "owner.drop", fn);
    auto *next = llvm::BasicBlock::Create(ctx_, "owner.next", fn);
    builder_.CreateCondBr(builder_.CreateLoad(i1_, root.active), drop, next);
    builder_.SetInsertPoint(drop);
    builder_.CreateStore(llvm::ConstantInt::getFalse(ctx_), root.active);
    builder_.CreateCall(valueOwnershipFor(root.type, false), {root.slot});
    builder_.SetInsertPoint(builder_.GetInsertBlock());
    builder_.CreateStore(llvm::Constant::getNullValue(llvmType(root.type)), root.slot);
    builder_.CreateBr(next);
    builder_.SetInsertPoint(next);
  }
}
void Emitter::unwindLifetimes(size_t from) {
  bool work = false;
  for (size_t i = lifetimeFrames_.size(); i-- > from;) {
    cleanupRoots(lifetimeFrames_[i]);
    work |= !lifetimeFrames_[i].roots.empty() || lifetimeFrames_[i].releases;
  }
  if (work) builder_.CreateCall(mod_.getFunction("thesis_drain"), {});
}
void Emitter::endLifetime() {
  if (lifetimeFrames_.empty()) bug("unbalanced ownership frame");
  if (!builder_.GetInsertBlock()->getTerminatorOrNull()) unwindLifetimes(lifetimeFrames_.size() - 1);
  lifetimeFrames_.pop_back();
}

void Emitter::registerOwnedSlot(llvm::AllocaInst *slot, const Ty &type) {
  if (!needsRc(type)) return;
  size_t frame = lifetimeFrames_.size();
  while (frame && lifetimeFrames_[frame - 1].temporary) --frame;
  if (!frame) bug("owned binding without lexical scope");
  ownedSlots_[slot] = registerRoot(slot, type, frame - 1);
}
void Emitter::storeOwned(llvm::AllocaInst *slot, const Ty &type, const EmitValue &value) {
  builder_.CreateStore(take(value), slot);
  if (needsRc(type)) builder_.CreateStore(llvm::ConstantInt::getTrue(ctx_), roots_.at(ownedSlots_.at(slot)).active);
}
TempId Emitter::createJoinRoot(const Ty &type) {
  return registerRoot(createEntryAlloca(llvmType(type), "join.value"), type, lifetimeFrames_.size() - 1);
}
void Emitter::storeRoot(TempId id, const EmitValue &value) {
  const auto &root = roots_.at(id);
  builder_.CreateStore(take(value), root.slot);
  builder_.CreateStore(llvm::ConstantInt::getTrue(ctx_), root.active);
}
EmitValue Emitter::loadRoot(TempId id) {
  const auto &root = roots_.at(id);
  return {builder_.CreateLoad(llvmType(root.type), root.slot), root.type, Ownership::OwnedTemp, id, true};
}

llvm::Value *Emitter::listCount(llvm::Value *list) { return builder_.CreateLoad(i64_, list); }

// `len(map)` / `len(set)` 只读一个字段：三次跳转（调用、校验句柄、取值）换不来
// 任何东西，而且这个字段的内容就是 `CollectionPayload::count`。
llvm::Value *Emitter::collectionCount(llvm::Value *collection) {
  auto *slot = builder_.CreateGEP(i8_, collection, llvm::ConstantInt::get(i64_, kCollectionCountOffset));
  return builder_.CreateLoad(i64_, slot);
}
llvm::Value *Emitter::listData(llvm::Value *list) {
  return builder_.CreateGEP(i8_, list, llvm::ConstantInt::get(i64_, 16));
}
llvm::Value *Emitter::listAt(llvm::Value *list, llvm::Type *element, llvm::Value *index) {
  return builder_.CreateGEP(element, listData(list), index);
}
void Emitter::setListCount(llvm::Value *list, llvm::Value *count) { builder_.CreateStore(count, list); }
llvm::Value *Emitter::prepareReturn(const EmitValue &value, const Ty &type) {
  if (type.isUnit()) return nullptr;
  auto *out = take(value);
  if (type.kind == Ty::Result && value.type.kind != Ty::Result) {
    llvm::Value *result = llvm::Constant::getNullValue(llvmType(type));
    result = builder_.CreateInsertValue(result, llvm::ConstantInt::get(i8_, 0), 0);
    return builder_.CreateInsertValue(result, coerceSlot(out, value.type, *type.err), 2);
  }
  return coerceSlot(out, value.type, type);
}
llvm::Value *Emitter::textData(llvm::Value *text) {
  return builder_.CreateCall(mod_.getFunction("thesis_text_data"), {text}, "text.bytes");
}

/* ==================================================================== */
/* 最后使用转移                                                         */
/* ==================================================================== */

TempId Emitter::donorRoot(const std::string &name) const {
  // 可写绑定：槽的 root 就是它那一份引用。形参没有槽，只有收养时登记的 root。
  // 闭包捕获两者都没有 —— 环境里那一份归闭包所有，本帧不能替它交出去。
  auto slot = slots_.find(name);
  if (slot != slots_.end()) {
    auto *storage = llvm::dyn_cast<llvm::AllocaInst>(slot->second);
    if (!storage) return 0;
    auto owner = ownedSlots_.find(storage);
    return owner == ownedSlots_.end() ? 0 : owner->second;
  }
  auto param = paramRoots_.find(name);
  return param == paramRoots_.end() ? 0 : param->second;
}

TempId Emitter::movableDonor(const Expr &e) const {
  if (e.kind != ExprKind::Ident) return 0;
  if (movableReads_.find(&e) == movableReads_.end()) return 0;
  return donorRoot(e.text);
}

void Emitter::takeDonor(TempId root) {
  const auto &donor = roots_.at(root);
  // 三元组的第三项，两处一起做：
  //   - `cleanupRoots` 靠 `active` 决定要不要释放 —— 清零即跳过；
  //   - `emitAssign` 的 `dropValue(old)` 在右值求值之后重新 load 槽 —— 槽清空
  //     之后它读到 null，释放 null 是无操作（`assignmentTransfer_` 早就这么做）。
  // 只做前一项而槽里留着旧指针，下一次赋值的释放就是双重释放；只做后一项而
  // `active` 仍为真，帧退出时照样释放已经交出去的那一份。
  builder_.CreateStore(llvm::Constant::getNullValue(llvmType(donor.type)), donor.slot);
  builder_.CreateStore(llvm::ConstantInt::getFalse(ctx_), donor.active);
}

llvm::Value *Emitter::handOverArgument(const Expr &e) {
  EmitValue value = emitValue(e);
  if (!needsRc(value.type)) return value.ir;
  if (const TempId donor = movableDonor(e)) {
    // 这次读就是捐赠者的最后一次使用：把捐赠者手里的那一份原样交给被调方，
    // 不 retain。被调方的形参 root 会接住它（帧退出释放，除非再被转出去），
    // 所以调用方与本帧都不再拥有任何一份。
    takeDonor(donor);
    return value.ir;
  }
  if (value.ownership == Ownership::OwnedTemp) return take(value);
  // 其余（借来的形参/捕获、全局常量、临时值之外的读）：被调方会把形参当作
  // 自己的一份在帧退出时释放，所以这里必须真的 retain 一份。全局常量的
  // refs 可能是 0（永久），retain 对它是无操作，正好。
  return copyValue(value.ir, value.type);
}

}  // namespace thesis::emit_detail
