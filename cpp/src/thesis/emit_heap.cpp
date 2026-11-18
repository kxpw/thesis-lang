#include "thesis/emit_internal.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

llvm::Function *Emitter::rcVisitor(bool retain) {
  auto *&cached = retain ? retainVisitor_ : releaseVisitor_;
  if (cached) return cached;
  cached = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false),
      llvm::GlobalValue::InternalLinkage, retain ? "__thesis_edge_retain" : "__thesis_edge_release", mod_);
  llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", cached));
  out.CreateCall(mod_.getFunction(retain ? "thesis_retain" : "thesis_release"), {&*cached->arg_begin()});
  out.CreateRetVoid();
  return cached;
}

llvm::Function *Emitter::valueVisitFor(const Ty &type) {
  const std::string key = valueTypeKey(type);
  auto found = valueVisits_.find(key);
  if (found != valueVisits_.end()) return found->second;
  auto *signature = llvm::FunctionType::get(voidTy_, {ptr_, ptr_, ptr_}, false);
  auto *function = llvm::Function::Create(signature, llvm::GlobalValue::InternalLinkage,
      "__thesis_value_visit_" + std::to_string(valueVisits_.size()), mod_);
  valueVisits_[key] = function;
  llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", function));
  auto argument = function->arg_begin();
  llvm::Value *address = &*argument++;
  llvm::Value *visitor = &*argument++;
  llvm::Value *context = &*argument;
  auto child = [&](const Ty &t, llvm::Value *slot) {
    if (needsRc(t)) out.CreateCall(valueVisitFor(t), {slot, visitor, context});
  };
  auto edge = [&](llvm::Value *reference) {
    auto *visit = llvm::BasicBlock::Create(ctx_, "edge", function);
    auto *next = llvm::BasicBlock::Create(ctx_, "next", function);
    out.CreateCondBr(out.CreateICmpNE(reference, llvm::Constant::getNullValue(ptr_)), visit, next);
    out.SetInsertPoint(visit);
    out.CreateCall(llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false), visitor, {reference, context});
    out.CreateBr(next);
    out.SetInsertPoint(next);
  };
  if (type.kind == Ty::Closure) edge(out.CreateLoad(ptr_, out.CreateStructGEP(closureTy_, address, 1)));
  // `Bytes` 和 `Text` 一样是托管指针，必须一起释放。2.3 加 `Bytes` 时漏了这一支：
  // `fs_read_bytes` 的返回值当时只在 `match` 里用，看起来没漏；2.4 的 `text_bytes`
  // 让 Bytes 直接出现在表达式里，漏出来的字节立刻被内存基线检查抓到。
  else if (type.kind == Ty::Text || type.kind == Ty::Path || type.kind == Ty::Bytes ||
           type.kind == Ty::List || type.kind == Ty::Collection ||
           // ROADMAP 7.4：`BigInt` / `FloatArray` 是托管指针，必须一起释放。
           // 这一支漏掉的后果和 2.3 的 `Bytes` 完全一样：返回它们的函数每一处都漏一份。
           type.kind == Ty::BigInt || type.kind == Ty::FloatArray)
    edge(out.CreateLoad(ptr_, address));
  else if (type.kind == Ty::Option || type.kind == Ty::Result) {
    auto *structure = llvm::cast<llvm::StructType>(llvmType(type));
    auto *tag = out.CreateLoad(i8_, out.CreateStructGEP(structure, address, 0));
    auto *some = llvm::BasicBlock::Create(ctx_, "some", function);
    auto *other = llvm::BasicBlock::Create(ctx_, "other", function);
    auto *done = llvm::BasicBlock::Create(ctx_, "done", function);
    out.CreateCondBr(out.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), some, other);
    out.SetInsertPoint(some);
    child(type.kind == Ty::Option ? *type.element : *type.ok, out.CreateStructGEP(structure, address, 1));
    out.CreateBr(done);
    out.SetInsertPoint(other);
    if (type.kind == Ty::Result) child(*type.err, out.CreateStructGEP(structure, address, 2));
    out.CreateBr(done);
    out.SetInsertPoint(done);
  } else if (type.kind == Ty::Variant || type.kind == Ty::Payload) {
    const auto &layout = layoutOf(type.enumName);
    auto *tag = out.CreateLoad(i64_, out.CreateStructGEP(layout.type, address, 0));
    auto *payload = out.CreateStructGEP(layout.type, address, 1);
    auto *done = llvm::BasicBlock::Create(ctx_, "done", function);
    auto *select = out.CreateSwitch(tag, done, layout.fields.size());
    for (const auto &variant : layout.fields) {
      auto *arm = llvm::BasicBlock::Create(ctx_, "variant", function);
      select->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(i64_, layout.tags.at(variant.first))), arm);
      out.SetInsertPoint(arm);
      for (size_t i = 0; i < variant.second.size(); ++i) {
        auto *slot = out.CreateStructGEP(slotType(type.enumName), payload, layout.indices.at(variant.first).at(i));
        if (boxedField(type.enumName, variant.first, i)) {
          // The heap core visits the Box payload later through its own queue.
          // Visiting its contents here would recurse and count the same edges twice.
          edge(out.CreateLoad(ptr_, slot));
        } else if (needsRc(variant.second[i])) child(variant.second[i], slot);
      }
      out.CreateBr(done);
    }
    out.SetInsertPoint(done);
  }
  out.CreateRetVoid();
  return function;
}

unsigned Emitter::listHeapType(const Ty &element) {
  const std::string key = "list:" + valueTypeKey(element);
  auto found = heapTypeIds_.find(key);
  if (found != heapTypeIds_.end()) return found->second;
  const unsigned id = 256 + static_cast<unsigned>(heapTypes_.size());
  heapTypeIds_[key] = id;
  auto *infoTy = llvm::StructType::get(ctx_, {i64_, ptr_, ptr_, ptr_});
  auto *info = new llvm::GlobalVariable(mod_, infoTy, true, llvm::GlobalValue::PrivateLinkage,
      nullptr, "__thesis_heap_" + std::to_string(id));
  heapTypes_.push_back(info);
  auto *size = llvm::Function::Create(llvm::FunctionType::get(i64_, {ptr_}, false),
      llvm::GlobalValue::InternalLinkage, "__thesis_list_size_" + std::to_string(id), mod_);
  llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", size));
  llvm::Type *itemTy = element.isUnit() ? i8_ : llvmType(element);
  auto *capacityAt = out.CreateGEP(i8_, &*size->arg_begin(), llvm::ConstantInt::get(i64_, 8));
  auto *bytes = out.CreateMul(out.CreateLoad(i64_, capacityAt), llvm::ConstantExpr::getSizeOf(itemTy));
  out.CreateRet(out.CreateAdd(bytes, llvm::ConstantInt::get(i64_, 16)));
  llvm::Constant *visit = llvm::Constant::getNullValue(ptr_);
  if (needsRc(element)) {
    auto *walk = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {ptr_, ptr_, ptr_}, false),
        llvm::GlobalValue::InternalLinkage, "__thesis_list_visit_" + std::to_string(id), mod_);
    visit = walk;
    auto arg = walk->arg_begin(); llvm::Value *payload = &*arg++;
    llvm::Value *visitor = &*arg++; llvm::Value *context = &*arg;
    auto *entry = llvm::BasicBlock::Create(ctx_, "entry", walk);
    auto *loop = llvm::BasicBlock::Create(ctx_, "loop", walk);
    auto *body = llvm::BasicBlock::Create(ctx_, "item", walk);
    auto *done = llvm::BasicBlock::Create(ctx_, "done", walk);
    llvm::IRBuilder<> b(entry);
    auto *count = b.CreateLoad(i64_, payload);
    auto *data = b.CreateGEP(i8_, payload, llvm::ConstantInt::get(i64_, 16));
    b.CreateBr(loop); b.SetInsertPoint(loop);
    auto *index = b.CreatePHI(i64_, 2); index->addIncoming(llvm::ConstantInt::get(i64_, 0), entry);
    b.CreateCondBr(b.CreateICmpULT(index, count), body, done); b.SetInsertPoint(body);
    b.CreateCall(valueVisitFor(element), {b.CreateGEP(itemTy, data, index), visitor, context});
    auto *next = b.CreateAdd(index, llvm::ConstantInt::get(i64_, 1));
    b.CreateBr(loop); index->addIncoming(next, body);
    b.SetInsertPoint(done); b.CreateRetVoid();
  }
  info->setInitializer(llvm::ConstantStruct::get(infoTy,
      {llvm::ConstantInt::get(i64_, 0), size, visit, llvm::Constant::getNullValue(ptr_)}));
  return id;
}

unsigned Emitter::environmentHeapType(const std::vector<Ty> &captures) {
  std::string key = "env:"; std::vector<llvm::Type *> fields;
  for (const Ty &type : captures) {
    auto part = valueTypeKey(type); key += std::to_string(part.size()) + ":" + part;
    fields.push_back(type.isUnit() ? i8_ : llvmType(type));
  }
  auto found = heapTypeIds_.find(key); if (found != heapTypeIds_.end()) return found->second;
  const unsigned id = 256 + static_cast<unsigned>(heapTypes_.size()); heapTypeIds_[key] = id;
  auto *infoTy = llvm::StructType::get(ctx_, {i64_, ptr_, ptr_, ptr_});
  auto *info = new llvm::GlobalVariable(mod_, infoTy, true, llvm::GlobalValue::PrivateLinkage, nullptr,
      "__thesis_heap_" + std::to_string(id)); heapTypes_.push_back(info);
  auto *envTy = llvm::StructType::get(ctx_, fields);
  llvm::Constant *visit = llvm::Constant::getNullValue(ptr_);
  bool references = false; for (const Ty &t : captures) references |= needsRc(t);
  if (references) {
    auto *walk = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {ptr_, ptr_, ptr_}, false),
        llvm::GlobalValue::InternalLinkage, "__thesis_env_visit_" + std::to_string(id), mod_); visit = walk;
    llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", walk));
    auto arg = walk->arg_begin(); llvm::Value *payload = &*arg++;
    llvm::Value *visitor = &*arg++; llvm::Value *context = &*arg;
    for (size_t i = 0; i < captures.size(); ++i) if (needsRc(captures[i]))
      out.CreateCall(valueVisitFor(captures[i]), {out.CreateStructGEP(envTy, payload, i), visitor, context});
    out.CreateRetVoid();
  }
  info->setInitializer(llvm::ConstantStruct::get(infoTy, {llvm::ConstantExpr::getSizeOf(envTy),
      llvm::Constant::getNullValue(ptr_), visit, llvm::Constant::getNullValue(ptr_)}));
  return id;
}

void Emitter::emitModuleTypes() {
  auto *arrayTy = llvm::ArrayType::get(ptr_, heapTypes_.size());
  std::vector<llvm::Constant *> entries(heapTypes_.begin(), heapTypes_.end());
  auto *table = new llvm::GlobalVariable(mod_, arrayTy, true, llvm::GlobalValue::PrivateLinkage,
      llvm::ConstantArray::get(arrayTy, entries), "__thesis_heap_entries");
  auto *moduleTy = llvm::StructType::get(ctx_, {i32_, i32_, i32_, i32_, ptr_});
  auto *module = new llvm::GlobalVariable(mod_, moduleTy, true, llvm::GlobalValue::PrivateLinkage,
      llvm::ConstantStruct::get(moduleTy, {llvm::ConstantInt::get(i32_, 1),
        llvm::ConstantInt::get(i32_, 256), llvm::ConstantInt::get(i32_, heapTypes_.size()),
        llvm::ConstantInt::get(i32_, 0), table}), "__thesis_heap_module");
  auto *getter = llvm::Function::Create(llvm::FunctionType::get(ptr_, {}, false),
      llvm::GlobalValue::ExternalLinkage, "__thesis_module_types", mod_);
  llvm::IRBuilder<> get(llvm::BasicBlock::Create(ctx_, "entry", getter)); get.CreateRet(module);
  auto *provider = llvm::Function::Create(llvm::FunctionType::get(ptr_, {i32_}, false),
      llvm::GlobalValue::ExternalLinkage, "thesis_type_info", mod_);
  llvm::Value *id = &*provider->arg_begin();
  auto *entry = llvm::BasicBlock::Create(ctx_, "entry", provider);
  auto *builtin = llvm::BasicBlock::Create(ctx_, "builtin", provider);
  auto *dynamic = llvm::BasicBlock::Create(ctx_, "dynamic", provider);
  auto *valid = llvm::BasicBlock::Create(ctx_, "valid", provider);
  auto *invalid = llvm::BasicBlock::Create(ctx_, "invalid", provider);
  llvm::IRBuilder<> out(entry);
  out.CreateCondBr(out.CreateICmpULT(id, llvm::ConstantInt::get(i32_, 256)), builtin, dynamic);
  out.SetInsertPoint(builtin);
  out.CreateRet(out.CreateCall(mod_.getFunction("thesis_builtin_type_info"), {id}));
  out.SetInsertPoint(dynamic); auto *index = out.CreateSub(id, llvm::ConstantInt::get(i32_, 256));
  out.CreateCondBr(out.CreateICmpULT(index, llvm::ConstantInt::get(i32_, heapTypes_.size())), valid, invalid);
  out.SetInsertPoint(valid);
  auto *address = out.CreateInBoundsGEP(arrayTy, table, {llvm::ConstantInt::get(i32_, 0), index});
  out.CreateRet(out.CreateLoad(ptr_, address));
  out.SetInsertPoint(invalid); out.CreateRet(llvm::Constant::getNullValue(ptr_));
}

}  // namespace thesis::emit_detail
