// Representation-only boxing for recursive enum fields. Source Ty remains unchanged.
#include "thesis/emit_internal.h"
#include "llvm/IR/Constants.h"

namespace thesis::emit_detail {

bool Emitter::boxedField(const std::string &enumName, const std::string &variant, size_t index) const {
  const auto found = typed_.boxedFields.find({enumName, variant});
  return found != typed_.boxedFields.end() && found->second.count(index) != 0;
}

llvm::Type *Emitter::fieldStorageType(const std::string &enumName, const std::string &variant, size_t index) {
  if (boxedField(enumName, variant, index)) return ptr_;
  const Ty &type = enums_.at(enumName).fields.at(variant).at(index);
  return type.isUnit() ? i8_ : llvmType(type);
}

llvm::Value *Emitter::fieldValue(llvm::IRBuilder<> &out, llvm::Value *value,
    const std::string &enumName, const std::string &variant, size_t index) {
  const auto &layout = layoutOf(enumName);
  auto *stored = out.CreateExtractValue(out.CreateExtractValue(value, 1), layout.indices.at(variant).at(index));
  if (!boxedField(enumName, variant, index)) return stored;
  return out.CreateLoad(llvmType(layout.fields.at(variant).at(index)), stored, "field.unboxed");
}

llvm::Value *Emitter::fieldAddress(llvm::IRBuilder<> &out, llvm::Value *address,
    const std::string &enumName, const std::string &variant, size_t index) {
  const auto &layout = layoutOf(enumName);
  auto *payload = out.CreateStructGEP(layout.type, address, 1);
  auto *slot = out.CreateStructGEP(slotType(enumName), payload, layout.indices.at(variant).at(index));
  // A Box payload is itself the address of the semantic field value.
  return boxedField(enumName, variant, index) ? out.CreateLoad(ptr_, slot, "field.box") : slot;
}

unsigned Emitter::boxHeapType(const Ty &type) {
  const std::string key = "box:" + valueTypeKey(type);
  auto found = heapTypeIds_.find(key);
  if (found != heapTypeIds_.end()) return found->second;
  const unsigned base = package_ != nullptr ? package_->heapBase : 256;
  const unsigned id = base + static_cast<unsigned>(heapTypes_.size());
  heapTypeIds_[key] = id;
  auto *infoTy = llvm::StructType::get(ctx_, {i64_, ptr_, ptr_, ptr_});
  auto *info = new llvm::GlobalVariable(mod_, infoTy, true, llvm::GlobalValue::PrivateLinkage,
      nullptr, "__thesis_heap_" + std::to_string(id));
  // Cache before generating visit glue, which may reach this recursive type again.
  heapTypes_.push_back(info);
  llvm::Constant *visit = llvm::Constant::getNullValue(ptr_);
  if (needsRc(type)) visit = valueVisitFor(type);
  info->setInitializer(llvm::ConstantStruct::get(infoTy,
      {llvm::ConstantExpr::getSizeOf(llvmType(type)), llvm::Constant::getNullValue(ptr_),
       visit, llvm::Constant::getNullValue(ptr_)}));
  return id;
}

llvm::Value *Emitter::boxValue(const EmitValue &value) {
  auto *type = llvmType(value.type);
  auto *box = builder_.CreateCall(mod_.getFunction("thesis_alloc"),
      {llvm::ConstantInt::get(i32_, boxHeapType(value.type)), llvm::ConstantExpr::getSizeOf(type)}, "recursive.box");
  // No source evaluation occurs between allocating, filling and attaching this box
  // to its parent root. The child owner is moved exactly once into its payload.
  builder_.CreateStore(take(value), box);
  return box;
}

llvm::Constant *Emitter::boxConstant(llvm::Constant *value, const Ty &type) {
  auto *contents = llvm::ConstantStruct::getAnon({llvm::ConstantInt::get(i32_, 0),
      llvm::ConstantInt::get(i32_, boxHeapType(type)), value});
  auto *global = new llvm::GlobalVariable(mod_, contents->getType(), true,
      llvm::GlobalValue::PrivateLinkage, contents, ".recursive.box");
  global->setAlignment(llvm::Align(8));
  auto *payload = llvm::ConstantExpr::getInBoundsGetElementPtr(contents->getType(), global,
      llvm::ArrayRef<llvm::Constant *>{llvm::ConstantInt::get(i32_, 0), llvm::ConstantInt::get(i32_, 2)});
  constantBoxValues_[payload] = value;
  return payload;
}

llvm::Constant *Emitter::unboxConstant(llvm::Constant *value) const {
  auto found = constantBoxValues_.find(value);
  if (found == constantBoxValues_.end()) bug("recursive constant field does not reference a known permanent box");
  return found->second;
}

}  // namespace thesis::emit_detail
