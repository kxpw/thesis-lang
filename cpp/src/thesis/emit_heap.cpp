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
  } else if (type.kind == Ty::Tuple) {
    // 没有标签，逐字段走一遍；字段本身交给 `child`（按需递归）。
    auto *structure = llvm::cast<llvm::StructType>(llvmType(type));
    for (size_t i = 0; i < type.fields.size(); ++i)
      child(type.fields[i], out.CreateStructGEP(structure, address, static_cast<unsigned>(i)));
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
  const unsigned base = package_ != nullptr ? package_->heapBase : 256;
  const unsigned id = base + static_cast<unsigned>(heapTypes_.size());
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
  const unsigned base = package_ != nullptr ? package_->heapBase : 256;
  const unsigned id = base + static_cast<unsigned>(heapTypes_.size()); heapTypeIds_[key] = id;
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
  auto *entriesArray = llvm::ConstantArray::get(arrayTy, entries);

  if (package_ == nullptr) {
    // 单模块（旧）路径：一张私有表 + 一个私有模块描述 + 唯一的 provider。
    auto *table = new llvm::GlobalVariable(mod_, arrayTy, true, llvm::GlobalValue::PrivateLinkage,
        entriesArray, "__thesis_heap_entries");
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
    return;
  }

  // 6.8 按包路径：每个包导出一张 `{ count, entries }` 表，编号区间互不重叠
  // （`heapBase = 256 + 包下标 * kHeapStride`）。只有入口包发 provider：
  // 它按「id 落在哪个包的区间」分派到那个包的表。运行期的
  // `thesis_type_info(heap_type)` 是**一个** C 符号，所以这张分派表必须
  // 覆盖全部包 —— 否则跨包传一个 `List`，接收方会把编号解释成自己的类型。
  const unsigned index = package_->index;
  if (package_->heapStride != 0 && heapTypes_.size() > package_->heapStride)
    throw ThesisError("包内动态堆类型超过 " + std::to_string(package_->heapStride) +
                      " 个，堆类型编号会和下一个包的区间重叠")
        .withHint("把 emit.h 里 EmitScope::heapStride 调大（6.8 的包编号步长）");
  const std::string entriesName = "__thesis_heap_entries_" + std::to_string(index);
  const std::string tableName = "__thesis_heap_table_" + std::to_string(index);
  auto *privateEntries = new llvm::GlobalVariable(mod_, arrayTy, true,
      llvm::GlobalValue::PrivateLinkage, entriesArray, entriesName);
  auto *tableTy = llvm::StructType::get(ctx_, {i32_, ptr_});
  auto *ownTable = new llvm::GlobalVariable(mod_, tableTy, true,
      llvm::GlobalValue::ExternalLinkage,
      llvm::ConstantStruct::get(tableTy, {llvm::ConstantInt::get(i32_, heapTypes_.size()),
          privateEntries}),
      tableName);

  if (!package_->entry) return;

  // 入口包的旧 getter（JIT 用）返回本包自己的表，保持形状不变。
  auto *moduleTy = llvm::StructType::get(ctx_, {i32_, i32_, i32_, i32_, ptr_});
  auto *module = new llvm::GlobalVariable(mod_, moduleTy, true, llvm::GlobalValue::PrivateLinkage,
      llvm::ConstantStruct::get(moduleTy, {llvm::ConstantInt::get(i32_, 1),
        llvm::ConstantInt::get(i32_, 256), llvm::ConstantInt::get(i32_, heapTypes_.size()),
        llvm::ConstantInt::get(i32_, 0), privateEntries}), "__thesis_heap_module");
  auto *getter = llvm::Function::Create(llvm::FunctionType::get(ptr_, {}, false),
      llvm::GlobalValue::ExternalLinkage, "__thesis_module_types", mod_);
  llvm::IRBuilder<> get(llvm::BasicBlock::Create(ctx_, "entry", getter)); get.CreateRet(module);

  auto *provider = llvm::Function::Create(llvm::FunctionType::get(ptr_, {i32_}, false),
      llvm::GlobalValue::ExternalLinkage, "thesis_type_info", mod_);
  llvm::Value *id = &*provider->arg_begin();
  auto *entry = llvm::BasicBlock::Create(ctx_, "entry", provider);
  auto *builtin = llvm::BasicBlock::Create(ctx_, "builtin", provider);
  auto *invalid = llvm::BasicBlock::Create(ctx_, "invalid", provider);
  auto *firstCheck = llvm::BasicBlock::Create(ctx_, "check", provider);
  llvm::IRBuilder<> out(entry);
  out.CreateCondBr(out.CreateICmpULT(id, llvm::ConstantInt::get(i32_, 256)), builtin, firstCheck);
  out.SetInsertPoint(builtin);
  out.CreateRet(out.CreateCall(mod_.getFunction("thesis_builtin_type_info"), {id}));

  llvm::BasicBlock *check = firstCheck;
  for (size_t i = 0; i < package_->tables.size(); ++i) {
    const EmitScope::Table &desc = package_->tables[i];
    auto *table = mod_.getGlobalVariable(desc.symbol, /*AllowInternal=*/true);
    if (table == nullptr) {
      table = new llvm::GlobalVariable(mod_, tableTy, true, llvm::GlobalValue::ExternalLinkage,
                                       nullptr, desc.symbol);
    }
    auto *next = (i + 1 < package_->tables.size())
        ? llvm::BasicBlock::Create(ctx_, "check", provider) : invalid;
    out.SetInsertPoint(check);
    auto *idx = out.CreateSub(id, llvm::ConstantInt::get(i32_, desc.base), "heap.index");
    auto *count = out.CreateLoad(i32_, out.CreateStructGEP(tableTy, table, 0, "heap.count"));
    auto *hit = llvm::BasicBlock::Create(ctx_, "hit", provider);
    out.CreateCondBr(out.CreateICmpULT(idx, count), hit, next);
    out.SetInsertPoint(hit);
    auto *data = out.CreateLoad(ptr_, out.CreateStructGEP(tableTy, table, 1, "heap.data"));
    auto *slot = out.CreateInBoundsGEP(ptr_, data, idx, "heap.slot");
    out.CreateRet(out.CreateLoad(ptr_, slot));
    check = next;
  }
  if (package_->tables.empty()) {
    out.SetInsertPoint(firstCheck);
    out.CreateBr(invalid);
  }
  out.SetInsertPoint(invalid); out.CreateRet(llvm::Constant::getNullValue(ptr_));
}

}  // namespace thesis::emit_detail
