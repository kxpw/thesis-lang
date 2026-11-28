// Shared descriptor-backed collection ABI and explicit self-update owner transfer.
#include "thesis/emit_internal.h"
#include "thesis/collections.h"
#include "llvm/IR/Constants.h"
#include "../../runtime/memory.h"

namespace thesis::emit_detail {

bool Emitter::isCollectionUpdate(const Expr &e) {
  if (e.kind != ExprKind::Call || e.callee().kind != ExprKind::Ident) return false;
  const auto &name = e.callee().text;
  if (name == "list_append" || name == "list_set" || name == "floatarray_set") return true;
  const auto *builtin = collectionBuiltin(name);
  return builtin && builtin->action == 'w';
}

llvm::AllocaInst *Emitter::valueAddress(const EmitValue &value, const std::string &name) {
  auto *storage = value.type.isUnit() ? i8_ : llvmType(value.type);
  auto *slot = createEntryAlloca(storage, name);
  builder_.CreateStore(value.type.isUnit() ? llvm::ConstantInt::get(i8_, 0) : value.ir, slot);
  return slot;
}

llvm::GlobalVariable *Emitter::collectionDescriptor(const Ty &type) {
  if (type.kind != Ty::Collection || (type.enumName != "Map" && type.enumName != "Set"))
    bug("collection descriptor requested for unsupported source type");
  const auto key = valueTypeKey(type);
  auto found = collectionDescriptors_.find(key);
  if (found != collectionDescriptors_.end()) return found->second;
  // Field order is `ThesisCollectionDesc` in runtime/collections.h.
  auto *descriptorTy = llvm::StructType::get(ctx_, {i32_, ptr_, ptr_, i64_, i64_});
  auto *descriptor = new llvm::GlobalVariable(mod_, descriptorTy, true,
      llvm::GlobalValue::PrivateLinkage, nullptr,
      "__thesis_collection_type_" + std::to_string(collectionDescriptors_.size()));
  collectionDescriptors_[key] = descriptor;
  const bool map = type.enumName == "Map";
  llvm::Constant *value = llvm::Constant::getNullValue(ptr_);
  // 键和值的描述符都带 `hash`（值那一份只在这张表自己被拿去作键时用到；
  // 值类型不能作键时 `valueDescriptor` 自己会退回不带的那一种）。
  if (map) value = valueDescriptor(type.fields.at(1), true);
  // 键的种类（`THESIS_KEY_*`）：Int 和 Text/Path 这两种最常见的键由运行期直接
  // 算哈希、直接比较，结果与描述符里的回调一致，省掉每次操作的两次间接调用。
  const Ty &keyType = type.fields.at(0);
  const int64_t keyKind = keyType.kind == Ty::Int ? 1 : isText(keyType) ? 2 : 0;
  descriptor->setInitializer(llvm::ConstantStruct::get(descriptorTy,
      {llvm::ConstantInt::get(i32_, 2), valueDescriptor(keyType, true), value,
       llvm::ConstantInt::get(i64_, map ? 0 : 1), llvm::ConstantInt::get(i64_, keyKind)}));
  return descriptor;
}

llvm::Constant *Emitter::emptyCollection(const Ty &type) {
  const auto key = valueTypeKey(type);
  if (auto found = emptyCollections_.find(key); found != emptyCollections_.end())
    return found->second;
  const auto *desc = collectionDescriptor(type)->getInitializer();
  auto *zero32 = llvm::ConstantInt::get(i32_, 0);
  auto *zero64 = llvm::ConstantInt::get(i64_, 0);
  auto *null = llvm::Constant::getNullValue(ptr_);
  // CollectionPayload in runtime/collections.h. Empty storage fields remain
  // zero: the first insertion builds a private payload from the descriptors.
  auto *payload = llvm::ConstantStruct::getAnon({desc->getAggregateElement(3u),
      desc->getAggregateElement(1u), desc->getAggregateElement(2u), null, null,
      zero64, zero64, zero64, zero64, zero32, zero32, zero32, zero32,
      llvm::ConstantExpr::getTrunc(desc->getAggregateElement(4u), i32_), zero32});
  auto *contents = llvm::ConstantStruct::getAnon(
      {zero32, llvm::ConstantInt::get(i32_, THESIS_HEAP_COLLECTION), payload});
  auto *global = new llvm::GlobalVariable(mod_, contents->getType(), true,
      llvm::GlobalValue::PrivateLinkage, contents, ".collection.empty");
  global->setAlignment(llvm::Align(8));
  auto *address = llvm::ConstantExpr::getInBoundsGetElementPtr(contents->getType(), global,
      llvm::ArrayRef<llvm::Constant *>{zero32, llvm::ConstantInt::get(i32_, 2)});
  emptyCollections_.emplace(key, address);
  return address;
}

llvm::Value *Emitter::takeUpdateSource(const Expr &call, const EmitValue &source) {
  if (assignmentTransfer_.update == &call) {
    const auto transfer = assignmentTransfer_;
    // All remaining arguments have already been evaluated and pinned. The local
    // binding temporarily relinquishes its owner; storeOwned reactivates it.
    builder_.CreateStore(llvm::Constant::getNullValue(ptr_), transfer.slot);
    builder_.CreateStore(llvm::ConstantInt::getFalse(ctx_), roots_.at(transfer.root).active);
    assignmentTransfer_ = {};
    return source.ir;
  }
  // 最后使用转移（ROADMAP 2.10，§5.1 的认领点 1）：更新操作的源实参是捐赠者
  // 在这条路径上的最后一次读，于是把捐赠者那一份引用直接交给运行期，
  // 不再 `take()` → `copyValue()`。三元组的另外两项由 `takeDonor` 完成
  // （槽清空 + `active` 清零），被调方/运行期消费这一份。
  //
  // 只对真的会消费一份引用的调用做：`call` 必须是集合更新调用。Text 拼接也
  // 复用本函数，但它的左操作数是 `Binary` 节点，没有 `argAt(0)` 可言 ——
  // 那个形状已经由 `assignmentTransfer_` 管，不在这里。
  if (call.kind == ExprKind::Call && isCollectionUpdate(call) && call.argCount() > 0) {
    if (const TempId donor = movableDonor(call.argAt(0))) {
      takeDonor(donor);
      return source.ir;
    }
  }
  // Ordinary pure calls preserve borrowed arguments, while owned temporaries move.
  return take(source);
}

}  // namespace thesis::emit_detail
