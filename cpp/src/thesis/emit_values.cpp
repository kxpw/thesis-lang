// Runtime value descriptors: callbacks hold exactly one additional borrowed reference.
#include "thesis/emit_internal.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

bool Emitter::usesBoxedCollection(const Ty &type) {
  if (type.kind != Ty::Collection || (type.enumName != "Map" && type.enumName != "Set")) return false;
  for (const Ty &argument : type.fields)
    if (argument.kind != Ty::Int && argument.kind != Ty::Bool && argument.kind != Ty::Text) return true;
  return false;
}

llvm::Function *Emitter::valueOwnershipFor(const Ty &type, bool retain) {
  auto &cache = retain ? valueRetains_ : valueReleases_;
  const std::string key = valueTypeKey(type);
  auto found = cache.find(key);
  if (found != cache.end()) return found->second;
  auto *function = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {ptr_}, false),
      llvm::GlobalValue::InternalLinkage,
      std::string(retain ? "__thesis_value_retain_" : "__thesis_value_release_") +
          std::to_string(cache.size()), mod_);
  cache[key] = function;
  llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", function));
  llvm::Value *address = &*function->arg_begin();
  auto callChild = [&](const Ty &child, llvm::Value *at) {
    out.CreateCall(valueOwnershipFor(child, retain), {at});
  };
  auto *done = llvm::BasicBlock::Create(ctx_, "done", function);
  switch (type.kind) {
    case Ty::Text: case Ty::Path:
      out.CreateCall(mod_.getFunction(retain ? "thesis_retain" : "thesis_release"),
          {out.CreateLoad(ptr_, address)});
      out.CreateBr(done);
      break;
    case Ty::List: {
      auto *data = out.CreateStructGEP(listTy_, address, 1);
      out.CreateCall(mod_.getFunction(retain ? "thesis_list_retain" : "thesis_list_release"),
          {out.CreateLoad(ptr_, data)});
      out.CreateBr(done);
      break;
    }
    case Ty::Collection:
      if (type.enumName != "Iterator")
        out.CreateCall(mod_.getFunction(retain ? "thesis_collection_retain" : "thesis_collection_release"),
            {out.CreateLoad(ptr_, address)});
      out.CreateBr(done);
      break;
    case Ty::Option: case Ty::Result: {
      auto *valueTy = llvm::cast<llvm::StructType>(llvmType(type));
      auto *tag = out.CreateLoad(i8_, out.CreateStructGEP(valueTy, address, 0));
      auto *success = llvm::BasicBlock::Create(ctx_, "payload", function);
      if (type.kind == Ty::Option) {
        out.CreateCondBr(out.CreateICmpEQ(tag, llvm::ConstantInt::get(i8_, 0)), done, success);
        out.SetInsertPoint(success);
        if (!type.element->isUnit()) callChild(*type.element, out.CreateStructGEP(valueTy, address, 1));
        out.CreateBr(done);
      } else {
        auto *failure = llvm::BasicBlock::Create(ctx_, "error.payload", function);
        out.CreateCondBr(out.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), success, failure);
        out.SetInsertPoint(success);
        if (!type.ok->isUnit()) callChild(*type.ok, out.CreateStructGEP(valueTy, address, 1));
        out.CreateBr(done);
        out.SetInsertPoint(failure);
        if (!type.err->isUnit()) callChild(*type.err, out.CreateStructGEP(valueTy, address, 2));
        out.CreateBr(done);
      }
      break;
    }
    case Ty::Variant: case Ty::Payload: {
      const EnumLayout &layout = layoutOf(type.enumName);
      auto *tag = out.CreateLoad(i64_, out.CreateStructGEP(layout.type, address, 0));
      auto *payload = out.CreateStructGEP(layout.type, address, 1);
      auto *payloadTy = slotType(type.enumName);
      auto *select = out.CreateSwitch(tag, done, layout.fields.size());
      for (const auto &variant : layout.fields) {
        auto *arm = llvm::BasicBlock::Create(ctx_, "variant." + variant.first, function);
        select->addCase(llvm::cast<llvm::ConstantInt>(
            llvm::ConstantInt::get(i64_, layout.tags.at(variant.first))), arm);
        out.SetInsertPoint(arm);
        for (size_t i = 0; i < variant.second.size(); ++i) {
          if (variant.second[i].isUnit()) continue;
          auto *field = out.CreateStructGEP(payloadTy, payload, layout.indices.at(variant.first).at(i));
          callChild(variant.second[i], field);
        }
        out.CreateBr(done);
      }
      break;
    }
    case Ty::Unit: case Ty::Int: case Ty::Bool: case Ty::Closure:
      // Closure environments currently have no release ABI (the existing 1.4 debt).
      out.CreateBr(done);
      break;
  }
  out.SetInsertPoint(done);
  out.CreateRetVoid();
  return function;
}

llvm::GlobalVariable *Emitter::valueDescriptor(const Ty &type) {
  const std::string key = valueTypeKey(type);
  auto found = valueDescriptors_.find(key);
  if (found != valueDescriptors_.end()) return found->second;
  auto *descriptorTy = llvm::StructType::get(ctx_, {i64_, ptr_, ptr_, ptr_, ptr_});
  auto *global = new llvm::GlobalVariable(mod_, descriptorTy, true,
      llvm::GlobalValue::PrivateLinkage, nullptr,
      "__thesis_value_type_" + std::to_string(valueDescriptors_.size()));
  valueDescriptors_[key] = global;
  llvm::Type *valueTy = type.isUnit() ? i8_ : llvmType(type);
  llvm::Constant *equal = llvm::Constant::getNullValue(ptr_);
  llvm::Constant *print = llvm::Constant::getNullValue(ptr_);
  if (valueComparable(type)) {
    print = valuePrinterFor(type);
    auto *callback = llvm::Function::Create(llvm::FunctionType::get(i64_, {ptr_, ptr_}, false),
        llvm::GlobalValue::InternalLinkage,
        "__thesis_value_equal_" + std::to_string(valueDescriptors_.size() - 1), mod_);
    llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", callback));
    auto argument = callback->arg_begin();
    llvm::Value *left = &*argument++;
    llvm::Value *right = &*argument;
    auto *same = out.CreateCall(equalityFor(type),
        {out.CreateLoad(valueTy, left), out.CreateLoad(valueTy, right)});
    out.CreateRet(out.CreateZExt(same, i64_));
    equal = callback;
  }
  global->setInitializer(llvm::ConstantStruct::get(descriptorTy,
      {llvm::ConstantExpr::getSizeOf(valueTy), equal,
       valueOwnershipFor(type, true), valueOwnershipFor(type, false), print}));
  return global;
}

}  // namespace thesis::emit_detail
