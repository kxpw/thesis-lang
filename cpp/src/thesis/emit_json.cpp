// P0-3：`derive Json` 的编码生成（`emit_json.cpp`）。
//
// `enum T derive Json` 生成普通 trait `Json` 与普通 impl，方法是
// `encode(self: Self) -> Text`；实现在这里按类型生成一份 LLVM 函数
// `void __thesis_json_encode_N(ptr 值地址, ptr sink)`，逐字段写 JSON 文本。
//
// 三条实现纪律：
//
// 1. **每个复合类型一份函数，标量内联**。递归枚举因此能编码自己：函数指针
//    先登记再生成函数体，回到同一个类型时拿到的是「call 一条」，不是再展开一次。
// 2. **只读值，不改所有者**。编码全程读值，不 retain 也不 release —— 它在
//    `Json.encode(self)` 的接收者上工作，self 的生命周期由调用方管。
// 3. **格式固定**：变体名是对象唯一的键，字段名是该对象的键；无字段变体是
//    `{"Variant":{}}`。不输出空格、不排序（按声明顺序），所以同一份值永远
//    得到同一串字节 —— `example` 才能拿它当期望值。
#include "thesis/emit_internal.h"
#include "thesis/sized_types.h"

#include <algorithm>

#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"

namespace thesis::emit_detail {

namespace {

/// 解码失败的状态码。和 `JsonDecodeError` 的变体一一对应；`0` 之外的值由
/// 最外层包成枚举值 —— 中间层只传整数，不造对象。
enum JsonStatus {
  kJsOk = 0,
  kJsMissingVariant = 1,
  kJsUnknownVariant = 2,
  kJsMissingField = 3,
  kJsTypeMismatch = 4,
  kJsUnknownField = 5,
};

}  // namespace

std::vector<std::string> Emitter::jsonFieldNames(const std::string &enumName,
                                                 const std::string &variant) {
  std::vector<std::string> names;
  for (const Decl &decl : program_.decls) {
    if (decl.kind != Decl::Enum || decl.en.name != enumName) continue;
    for (const VariantDecl &item : decl.en.variants) {
      if (item.name != variant) continue;
      for (const Param &field : item.params) names.push_back(field.name);
      return names;
    }
  }
  bug("derive Json 找不到变体的字段名:" + enumName + "." + variant);
  return names;
}

llvm::Function *Emitter::jsonEncodeFor(const Ty &type) {
  const std::string key = type.displayName();
  auto found = jsonEncoders_.find(key);
  if (found != jsonEncoders_.end()) return found->second;
  auto *fnTy = llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false);
  auto *fn = llvm::Function::Create(fnTy, llvm::Function::InternalLinkage,
                                    "__thesis_json_encode_" + std::to_string(jsonEncoders_.size()),
                                    mod_);
  fn->getArg(0)->setName("value");
  fn->getArg(1)->setName("sink");
  // 先登记再生成：递归类型（树、链表）会从函数体里回到同一个类型。
  jsonEncoders_[key] = fn;

  auto *savedFunction = currentLlvmFn_;
  auto *savedBlock = builder_.GetInsertBlock();
  auto savedIp = builder_.saveIP();
  currentLlvmFn_ = fn;
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", fn));
  emitJsonEncodeBody(type, fn->getArg(0), fn->getArg(1));
  builder_.CreateRetVoid();
  builder_.restoreIP(savedIp);
  currentLlvmFn_ = savedFunction;
  (void)savedBlock;
  return fn;
}

void Emitter::emitJsonEncodeValue(const Ty &type, llvm::Value *slot, llvm::Value *sink) {
  auto *sinkInt = llvm::FunctionType::get(voidTy_, {ptr_, i64_}, false);
  auto *sinkPtr = llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false);
  auto *sinkDbl = llvm::FunctionType::get(voidTy_, {ptr_, doubleTy_}, false);
  switch (type.kind) {
    case Ty::Int:
      builder_.CreateCall(runtimeFn("thesis_json_sink_int", sinkInt),
                          {sink, builder_.CreateLoad(i64_, slot)});
      return;
    case Ty::Bool: {
      llvm::Value *value = builder_.CreateLoad(i8_, slot);
      builder_.CreateCall(runtimeFn("thesis_json_sink_bool", sinkInt),
                          {sink, builder_.CreateZExt(value, i64_)});
      return;
    }
    case Ty::Float:
      builder_.CreateCall(runtimeFn("thesis_json_sink_double", sinkDbl),
                          {sink, builder_.CreateLoad(doubleTy_, slot)});
      return;
    case Ty::Text:
      builder_.CreateCall(runtimeFn("thesis_json_sink_text", sinkPtr),
                          {sink, builder_.CreateLoad(ptr_, slot)});
      return;
    case Ty::Sized: {
      // 定宽标量在 JSON 里就是数字：整数按符号性扩展成 i64，`F32` 升成 double。
      const SizedTypeInfo *info = findSizedType(type.enumName);
      if (info == nullptr) bug("unregistered sized type " + type.enumName);
      llvm::Value *raw = builder_.CreateLoad(llvmType(type), slot);
      if (info->floating) {
        builder_.CreateCall(runtimeFn("thesis_json_sink_double", sinkDbl),
                            {sink, builder_.CreateFPExt(raw, doubleTy_)});
      } else {
        llvm::Value *wide = info->isSigned ? builder_.CreateSExt(raw, i64_)
                                           : builder_.CreateZExt(raw, i64_);
        builder_.CreateCall(runtimeFn("thesis_json_sink_int", sinkInt), {sink, wide});
      }
      return;
    }
    default:
      // 复合类型（Option / List / 枚举）走各自那份函数。
      builder_.CreateCall(jsonEncodeFor(type), {slot, sink});
      return;
  }
}

void Emitter::emitJsonEncodeBody(const Ty &type, llvm::Value *slot, llvm::Value *sink) {
  auto raw = [&](const char *text) {
    builder_.CreateCall(runtimeFn("thesis_json_sink_raw",
                                  llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false)),
                        {sink, rawStringConstant(text)});
  };
  switch (type.kind) {
    case Ty::Int:
    case Ty::Bool:
    case Ty::Float:
    case Ty::Text:
    case Ty::Sized:
      emitJsonEncodeValue(type, slot, sink);
      return;
    case Ty::Option: {
      // `None` → `null`；`Some(v)` → 直接编码 v（不多包一层）。
      auto *optionTy = llvmType(type);
      llvm::Value *value = builder_.CreateLoad(optionTy, slot);
      llvm::Value *tag = builder_.CreateExtractValue(value, 0, "option.tag");
      auto *some = llvm::BasicBlock::Create(ctx_, "json.option.some", currentLlvmFn_);
      auto *none = llvm::BasicBlock::Create(ctx_, "json.option.none", currentLlvmFn_);
      builder_.CreateCondBr(builder_.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), some, none);
      builder_.SetInsertPoint(none);
      raw("null");
      builder_.CreateRetVoid();
      builder_.SetInsertPoint(some);
      auto *payload = createEntryAlloca(llvmType(*type.element), "option.payload");
      builder_.CreateStore(builder_.CreateExtractValue(value, 1), payload);
      emitJsonEncodeValue(*type.element, payload, sink);
      return;
    }
    case Ty::List: {
      const Ty &element = *type.element;
      llvm::Type *itemTy = element.isUnit() ? i8_ : llvmType(element);
      llvm::Value *list = builder_.CreateLoad(ptr_, slot, "list");
      llvm::Value *count = builder_.CreateLoad(i64_, list, "list.count");
      llvm::Value *data = listData(list);
      auto *index = createEntryAlloca(i64_, "json.index");
      builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), index);
      auto *cond = llvm::BasicBlock::Create(ctx_, "json.list.cond", currentLlvmFn_);
      auto *body = llvm::BasicBlock::Create(ctx_, "json.list.body", currentLlvmFn_);
      auto *after = llvm::BasicBlock::Create(ctx_, "json.list.after", currentLlvmFn_);
      builder_.CreateBr(cond);
      builder_.SetInsertPoint(cond);
      llvm::Value *i = builder_.CreateLoad(i64_, index);
      builder_.CreateCondBr(builder_.CreateICmpSLT(i, count), body, after);
      builder_.SetInsertPoint(body);
      // 分隔符：首元素前写 `[`，其余写 `,`。
      auto *first = llvm::BasicBlock::Create(ctx_, "json.list.first", currentLlvmFn_);
      auto *rest = llvm::BasicBlock::Create(ctx_, "json.list.rest", currentLlvmFn_);
      builder_.CreateCondBr(builder_.CreateICmpEQ(i, llvm::ConstantInt::get(i64_, 0)), first, rest);
      builder_.SetInsertPoint(first);
      raw("[");
      builder_.CreateBr(rest);
      builder_.SetInsertPoint(rest);
      auto *second = llvm::BasicBlock::Create(ctx_, "json.list.second", currentLlvmFn_);
      auto *emitItem = llvm::BasicBlock::Create(ctx_, "json.list.item", currentLlvmFn_);
      builder_.CreateCondBr(builder_.CreateICmpEQ(i, llvm::ConstantInt::get(i64_, 0)), emitItem, second);
      builder_.SetInsertPoint(second);
      raw(",");
      builder_.CreateBr(emitItem);
      builder_.SetInsertPoint(emitItem);
      llvm::Value *item = builder_.CreateGEP(itemTy, data, builder_.CreateLoad(i64_, index));
      emitJsonEncodeValue(element, item, sink);
      builder_.CreateStore(
          builder_.CreateAdd(builder_.CreateLoad(i64_, index), llvm::ConstantInt::get(i64_, 1)),
          index);
      builder_.CreateBr(cond);
      builder_.SetInsertPoint(after);
      raw("]");
      return;
    }
    case Ty::Variant:
    case Ty::Payload: {
      const std::string &enumName = type.enumName;
      const EnumLayout &layout = layoutOf(enumName);
      llvm::Value *value = builder_.CreateLoad(layout.type, slot, "enum.value");
      llvm::Value *tag = builder_.CreateExtractValue(value, 0, "enum.tag");
      auto *after = llvm::BasicBlock::Create(ctx_, "json.enum.after", currentLlvmFn_);
      auto *switchInst = builder_.CreateSwitch(tag, after, layout.tags.size());
      // 按变体编号生成分支：编号只取决于声明顺序，所以目标码是确定的。
      std::vector<std::pair<long long, std::string>> variants;
      for (const auto &entry : layout.tags) variants.emplace_back(entry.second, entry.first);
      std::sort(variants.begin(), variants.end());
      for (const auto &entry : variants) {
        const std::string &variantName = entry.second;
        auto *block = llvm::BasicBlock::Create(ctx_, "json.enum." + variantName, currentLlvmFn_);
        switchInst->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(
                llvm::Type::getInt64Ty(ctx_), static_cast<uint64_t>(entry.first))), block);
        builder_.SetInsertPoint(block);
        raw("{\"");
        raw(variantName.c_str());
        raw("\":");
        const std::vector<Ty> &fields = layout.fields.at(variantName);
        if (fields.empty()) {
          raw("{}");
        } else {
          auto *payload = createEntryAlloca(slotType(enumName), "variant.payload");
          builder_.CreateStore(builder_.CreateExtractValue(value, 1), payload);
          raw("{");
          const std::vector<std::string> names = jsonFieldNames(enumName, variantName);
          for (size_t i = 0; i < fields.size(); ++i) {
            if (i != 0) raw(",");
            raw("\"");
            raw(i < names.size() ? names[i].c_str() : "field");
            raw("\":");
            if (fields[i].isUnit()) {
              raw("null");
              continue;
            }
            llvm::Value *field =
                builder_.CreateStructGEP(slotType(enumName), payload,
                                         layout.indices.at(variantName).at(i), "variant.field");
            if (boxedField(enumName, variantName, i)) {
              // 递归字段存的是盒指针，盒里装的就是那个值。
              emitJsonEncodeValue(fields[i], builder_.CreateLoad(ptr_, field, "boxed.field"), sink);
            } else {
              emitJsonEncodeValue(fields[i], field, sink);
            }
          }
          raw("}");
        }
        raw("}");
        builder_.CreateRetVoid();
      }
      builder_.SetInsertPoint(after);
      return;
    }
    default:
      bug("derive Json 不支持的类型进入了编码器:" + type.displayName());
  }
}

// ======================================================================
// 解码：`json_decode::<T>(text)`
// ======================================================================

llvm::StructType *Emitter::jsonErrorContextType() {
  // { i32 状态, ptr 名字字节, i64 名字长度 } —— 只有最外层读它，中间层只写。
  return llvm::StructType::get(ctx_, {i32_, ptr_, i64_});
}

llvm::Function *Emitter::jsonDecodeFor(const Ty &type) {
  const std::string key = type.displayName();
  auto found = jsonDecoders_.find(key);
  if (found != jsonDecoders_.end()) return found->second;
  auto *fnTy = llvm::FunctionType::get(i32_, {ptr_, ptr_, ptr_}, false);
  auto *fn = llvm::Function::Create(fnTy, llvm::Function::InternalLinkage,
                                    "__thesis_json_decode_" + std::to_string(jsonDecoders_.size()),
                                    mod_);
  fn->getArg(0)->setName("node");
  fn->getArg(1)->setName("out");
  fn->getArg(2)->setName("context");
  jsonDecoders_[key] = fn;
  auto *savedFunction = currentLlvmFn_;
  auto savedIp = builder_.saveIP();
  currentLlvmFn_ = fn;
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", fn));
  emitJsonDecodeBody(type, fn);
  builder_.restoreIP(savedIp);
  currentLlvmFn_ = savedFunction;
  return fn;
}

llvm::Value *Emitter::emitJsonDecodeCall(const Ty &type, llvm::Value *node, llvm::Value *slot,
                                         llvm::Value *context) {
  return builder_.CreateCall(jsonDecodeFor(type), {node, slot, context}, "json.status");
}

void Emitter::emitJsonDecodeBody(const Ty &type, llvm::Function *fn) {
  llvm::Value *node = fn->getArg(0);
  llvm::Value *out = fn->getArg(1);
  llvm::Value *context = fn->getArg(2);
  const JsonStatus kMismatch = kJsTypeMismatch;

  auto status = [&](JsonStatus value) {
    return llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx_), static_cast<uint64_t>(value));
  };
  auto retStatus = [&](JsonStatus value) { builder_.CreateRet(status(value)); };
  // 只在「还没有更深的失败」时写名字：最内层赢，外层不覆盖。
  auto setNameIfAbsent = [&](llvm::Value *bytes, llvm::Value *length) {
    auto *nameField = builder_.CreateStructGEP(jsonErrorContextType(), context, 1);
    llvm::Value *existing = builder_.CreateLoad(ptr_, nameField, "err.name");
    auto *write = llvm::BasicBlock::Create(ctx_, "json.name.write", fn);
    auto *after = llvm::BasicBlock::Create(ctx_, "json.name.after", fn);
    builder_.CreateCondBr(builder_.CreateICmpEQ(existing, llvm::Constant::getNullValue(ptr_)), write,
                          after);
    builder_.SetInsertPoint(write);
    builder_.CreateStore(bytes, nameField);
    builder_.CreateStore(length, builder_.CreateStructGEP(jsonErrorContextType(), context, 2));
    builder_.CreateBr(after);
    builder_.SetInsertPoint(after);
  };
  auto setName = [&](const std::string &name) {
    setNameIfAbsent(rawStringConstant(name), llvm::ConstantInt::get(i64_, name.size()));
  };
  auto release = [&](const Ty &valueType, llvm::Value *slot) {
    if (needsRc(valueType)) builder_.CreateCall(valueOwnershipFor(valueType, false), {slot});
  };
  auto zeroInit = [&](llvm::AllocaInst *slot) {
    builder_.CreateStore(llvm::Constant::getNullValue(slot->getAllocatedType()), slot);
  };
  auto *nodeInt = llvm::FunctionType::get(i64_, {ptr_, ptr_}, false);
  auto *nodePtr = llvm::FunctionType::get(ptr_, {ptr_}, false);

  switch (type.kind) {
    case Ty::Int: {
      auto *tmp = createEntryAlloca(i64_, "json.int");
      llvm::Value *ok = builder_.CreateCall(runtimeFn("thesis_json_node_int", nodeInt), {node, tmp});
      auto *good = llvm::BasicBlock::Create(ctx_, "json.int.ok", fn);
      auto *bad = llvm::BasicBlock::Create(ctx_, "json.int.bad", fn);
      builder_.CreateCondBr(builder_.CreateICmpNE(ok, llvm::ConstantInt::get(i64_, 0)), good, bad);
      builder_.SetInsertPoint(bad);
      retStatus(kMismatch);
      builder_.SetInsertPoint(good);
      builder_.CreateStore(builder_.CreateLoad(i64_, tmp), out);
      retStatus(kJsOk);
      return;
    }
    case Ty::Bool: {
      auto *tmp = createEntryAlloca(i64_, "json.bool");
      llvm::Value *ok = builder_.CreateCall(runtimeFn("thesis_json_node_bool", nodeInt), {node, tmp});
      auto *good = llvm::BasicBlock::Create(ctx_, "json.bool.ok", fn);
      auto *bad = llvm::BasicBlock::Create(ctx_, "json.bool.bad", fn);
      builder_.CreateCondBr(builder_.CreateICmpNE(ok, llvm::ConstantInt::get(i64_, 0)), good, bad);
      builder_.SetInsertPoint(bad);
      retStatus(kMismatch);
      builder_.SetInsertPoint(good);
      builder_.CreateStore(
          builder_.CreateZExt(builder_.CreateICmpNE(builder_.CreateLoad(i64_, tmp),
                                                   llvm::ConstantInt::get(i64_, 0)),
                              i8_),
          out);
      retStatus(kJsOk);
      return;
    }
    case Ty::Float: {
      auto *tmp = createEntryAlloca(doubleTy_, "json.double");
      llvm::Value *ok =
          builder_.CreateCall(runtimeFn("thesis_json_node_double", nodeInt), {node, tmp});
      auto *good = llvm::BasicBlock::Create(ctx_, "json.double.ok", fn);
      auto *bad = llvm::BasicBlock::Create(ctx_, "json.double.bad", fn);
      builder_.CreateCondBr(builder_.CreateICmpNE(ok, llvm::ConstantInt::get(i64_, 0)), good, bad);
      builder_.SetInsertPoint(bad);
      retStatus(kMismatch);
      builder_.SetInsertPoint(good);
      builder_.CreateStore(builder_.CreateLoad(doubleTy_, tmp), out);
      retStatus(kJsOk);
      return;
    }
    case Ty::Text: {
      llvm::Value *text = builder_.CreateCall(runtimeFn("thesis_json_node_text_dup", nodePtr), {node});
      auto *good = llvm::BasicBlock::Create(ctx_, "json.text.ok", fn);
      auto *bad = llvm::BasicBlock::Create(ctx_, "json.text.bad", fn);
      builder_.CreateCondBr(builder_.CreateICmpNE(text, llvm::Constant::getNullValue(ptr_)), good,
                            bad);
      builder_.SetInsertPoint(bad);
      retStatus(kMismatch);
      builder_.SetInsertPoint(good);
      builder_.CreateStore(text, out);
      retStatus(kJsOk);
      return;
    }
    case Ty::Option: {
      auto *optionTy = llvmType(type);
      llvm::Value *kind =
          builder_.CreateCall(runtimeFn("thesis_json_node_kind",
                                        llvm::FunctionType::get(i64_, {ptr_}, false)),
                              {node});
      auto *none = llvm::BasicBlock::Create(ctx_, "json.option.none", fn);
      auto *some = llvm::BasicBlock::Create(ctx_, "json.option.some", fn);
      builder_.CreateCondBr(builder_.CreateICmpEQ(kind, llvm::ConstantInt::get(i64_, 0)), none, some);
      builder_.SetInsertPoint(none);
      builder_.CreateStore(llvm::Constant::getNullValue(optionTy), out);
      retStatus(kJsOk);
      builder_.SetInsertPoint(some);
      auto *payload = createEntryAlloca(llvmType(*type.element), "json.option.value");
      llvm::Value *inner = emitJsonDecodeCall(*type.element, node, payload, context);
      auto *good = llvm::BasicBlock::Create(ctx_, "json.option.ok", fn);
      auto *bad = llvm::BasicBlock::Create(ctx_, "json.option.bad", fn);
      builder_.CreateCondBr(builder_.CreateICmpEQ(inner, status(kJsOk)), good, bad);
      builder_.SetInsertPoint(bad);
      builder_.CreateRet(inner);
      builder_.SetInsertPoint(good);
      llvm::Value *value = llvm::Constant::getNullValue(optionTy);
      value = builder_.CreateInsertValue(value, llvm::ConstantInt::get(i8_, 1), 0);
      value = builder_.CreateInsertValue(value, builder_.CreateLoad(llvmType(*type.element), payload), 1);
      builder_.CreateStore(value, out);
      retStatus(kJsOk);
      return;
    }
    case Ty::List: {
      const Ty &element = *type.element;
      llvm::Type *itemTy = element.isUnit() ? i8_ : llvmType(element);
      llvm::Value *count =
          builder_.CreateCall(runtimeFn("thesis_json_node_array_len",
                                        llvm::FunctionType::get(i64_, {ptr_}, false)),
                              {node});
      auto *negative = llvm::BasicBlock::Create(ctx_, "json.list.negative", fn);
      auto *loop = llvm::BasicBlock::Create(ctx_, "json.list.cond", fn);
      builder_.CreateCondBr(builder_.CreateICmpSLT(count, llvm::ConstantInt::get(i64_, 0)), negative,
                            loop);
      builder_.SetInsertPoint(negative);
      retStatus(kMismatch);
      builder_.SetInsertPoint(loop);
      const Ty listTy = Ty::list(element);
      auto *listSlot = createEntryAlloca(ptr_, "json.list");
      builder_.CreateStore(emptyListConstant(), listSlot);
      auto *index = createEntryAlloca(i64_, "json.index");
      builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), index);
      auto *body = llvm::BasicBlock::Create(ctx_, "json.list.body", fn);
      auto *done = llvm::BasicBlock::Create(ctx_, "json.list.done", fn);
      builder_.CreateCondBr(builder_.CreateICmpSLT(builder_.CreateLoad(i64_, index), count), body, done);
      builder_.SetInsertPoint(body);
      llvm::Value *child = builder_.CreateCall(
          runtimeFn("thesis_json_node_array_at",
                    llvm::FunctionType::get(ptr_, {ptr_, i64_}, false)),
          {node, builder_.CreateLoad(i64_, index)});
      auto *haveChild = llvm::BasicBlock::Create(ctx_, "json.list.child", fn);
      auto *missing = llvm::BasicBlock::Create(ctx_, "json.list.missing", fn);
      builder_.CreateCondBr(builder_.CreateICmpNE(child, llvm::Constant::getNullValue(ptr_)),
                            haveChild, missing);
      builder_.SetInsertPoint(missing);
      release(listTy, listSlot);
      retStatus(kMismatch);
      builder_.SetInsertPoint(haveChild);
      auto *item = createEntryAlloca(itemTy, "json.item");
      zeroInit(item);
      llvm::Value *inner = emitJsonDecodeCall(element, child, item, context);
      auto *good = llvm::BasicBlock::Create(ctx_, "json.list.item.ok", fn);
      auto *bad = llvm::BasicBlock::Create(ctx_, "json.list.item.bad", fn);
      builder_.CreateCondBr(builder_.CreateICmpEQ(inner, status(kJsOk)), good, bad);
      builder_.SetInsertPoint(bad);
      release(listTy, listSlot);
      builder_.CreateRet(inner);
      builder_.SetInsertPoint(good);
      llvm::Value *grown = builder_.CreateCall(
          runtimeFn("thesis_list_append_take",
                    llvm::FunctionType::get(ptr_, {ptr_, i32_, i64_, ptr_}, false)),
          {builder_.CreateLoad(ptr_, listSlot),
           llvm::ConstantInt::get(i32_, listHeapType(element)),
           llvm::ConstantExpr::getSizeOf(itemTy), item});
      builder_.CreateStore(grown, listSlot);
      builder_.CreateStore(builder_.CreateAdd(builder_.CreateLoad(i64_, index),
                                              llvm::ConstantInt::get(i64_, 1)),
                           index);
      builder_.CreateBr(loop);
      builder_.SetInsertPoint(done);
      builder_.CreateStore(builder_.CreateLoad(ptr_, listSlot), out);
      retStatus(kJsOk);
      return;
    }
    case Ty::Variant:
    case Ty::Payload: {
      const std::string &enumName = type.enumName;
      const EnumLayout &layout = layoutOf(enumName);
      // 变体名数组按编号顺序。
      std::vector<std::pair<long long, std::string>> variants;
      for (const auto &entry : layout.tags) variants.emplace_back(entry.second, entry.first);
      std::sort(variants.begin(), variants.end());
      std::vector<std::string> variantNames;
      for (const auto &entry : variants) variantNames.push_back(entry.second);
      auto nameTables = [&](const std::vector<std::string> &items) {
        std::vector<llvm::Constant *> pointers;
        std::vector<llvm::Constant *> lengths;
        for (const std::string &item : items) {
          pointers.push_back(rawStringConstant(item));
          lengths.push_back(llvm::ConstantInt::get(i64_, item.size()));
        }
        auto *pointerTy = llvm::ArrayType::get(ptr_, items.size());
        auto *pointerGlobal = new llvm::GlobalVariable(
            mod_, pointerTy, true, llvm::GlobalValue::PrivateLinkage,
            llvm::ConstantArray::get(pointerTy, pointers), ".json.names");
        pointerGlobal->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
        auto *lengthTy = llvm::ArrayType::get(i64_, items.size());
        auto *lengthGlobal = new llvm::GlobalVariable(
            mod_, lengthTy, true, llvm::GlobalValue::PrivateLinkage,
            llvm::ConstantArray::get(lengthTy, lengths), ".json.lengths");
        lengthGlobal->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
        llvm::Constant *zero = llvm::ConstantInt::get(i64_, 0);
        return std::make_pair(
            llvm::ConstantExpr::getInBoundsGetElementPtr(pointerTy, pointerGlobal, llvm::ArrayRef<llvm::Constant *>{zero, zero}),
            llvm::ConstantExpr::getInBoundsGetElementPtr(lengthTy, lengthGlobal, llvm::ArrayRef<llvm::Constant *>{zero, zero}));
      };
      auto [variantPointers, variantLengths] = nameTables(variantNames);
      llvm::Value *tag = builder_.CreateCall(
          runtimeFn("thesis_json_node_variant_tag",
                    llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_, i64_}, false)),
          {node, variantPointers, variantLengths, llvm::ConstantInt::get(i64_, variantNames.size())});
      auto *unknown = llvm::BasicBlock::Create(ctx_, "json.enum.unknown", fn);
      auto *dispatch = llvm::BasicBlock::Create(ctx_, "json.enum.dispatch", fn);
      builder_.CreateCondBr(builder_.CreateICmpSLT(tag, llvm::ConstantInt::get(i64_, 0)), unknown,
                            dispatch);
      builder_.SetInsertPoint(unknown);
      {
        auto *bytesSlot = createEntryAlloca(ptr_, "json.key.bytes");
        auto *lengthSlot = createEntryAlloca(i64_, "json.key.length");
        llvm::Value *hasKey = builder_.CreateCall(
            runtimeFn("thesis_json_node_first_key",
                      llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_}, false)),
            {node, bytesSlot, lengthSlot});
        auto *named = llvm::BasicBlock::Create(ctx_, "json.enum.unknown.named", fn);
        auto *bare = llvm::BasicBlock::Create(ctx_, "json.enum.unknown.bare", fn);
        builder_.CreateCondBr(builder_.CreateICmpNE(hasKey, llvm::ConstantInt::get(i64_, 0)), named,
                              bare);
        builder_.SetInsertPoint(bare);
        retStatus(kJsMissingVariant);
        builder_.SetInsertPoint(named);
        setNameIfAbsent(builder_.CreateLoad(ptr_, bytesSlot), builder_.CreateLoad(i64_, lengthSlot));
        retStatus(kJsUnknownVariant);
      }
      builder_.SetInsertPoint(dispatch);
      auto *after = llvm::BasicBlock::Create(ctx_, "json.enum.after", fn);
      auto *switchInst = builder_.CreateSwitch(tag, after, variants.size());
      // 注意：`thesis_json_node_variant_tag` 返回的是**变体名数组里的下标**，
      // 不是枚举的编号（枚举编号是布局层的 tag，可能不是 0..n-1，例如同一文件里
      // 前面还有别的枚举）。所以 switch 用下标，存值时才用 tag。
      for (size_t position = 0; position < variants.size(); ++position) {
        const auto &entry = variants[position];
        const std::string &variantName = entry.second;
        auto *block = llvm::BasicBlock::Create(ctx_, "json.enum." + variantName, fn);
        switchInst->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(
                llvm::Type::getInt64Ty(ctx_), static_cast<uint64_t>(position))), block);
        builder_.SetInsertPoint(block);
        const std::vector<Ty> &fields = layout.fields.at(variantName);
        const std::vector<std::string> fieldNames = jsonFieldNames(enumName, variantName);
        // 编码的形状是 `{"Variant":{"field":…}}`：外层的键是变体名，字段在**内层**
        // 对象里。所以这里先取出内层节点，之后所有字段读写都对着它。
        llvm::Value *variantNode = builder_.CreateCall(
            runtimeFn("thesis_json_node_object_get",
                      llvm::FunctionType::get(ptr_, {ptr_, ptr_, i64_}, false)),
            {node, rawStringConstant(variantName),
             llvm::ConstantInt::get(i64_, variantName.size())});
        // 严格模式：先拒绝不认识的字段（拼错字段名不该静默变成默认值）。
        if (!fields.empty()) {
          auto [fieldPointers, fieldLengths] = nameTables(fieldNames);
          auto *bytesSlot = createEntryAlloca(ptr_, "json.field.bytes");
          auto *lengthSlot = createEntryAlloca(i64_, "json.field.length");
          llvm::Value *unknownField = builder_.CreateCall(
              runtimeFn("thesis_json_node_unknown_key",
                        llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_, i64_, ptr_, ptr_}, false)),
              {variantNode, fieldPointers, fieldLengths, llvm::ConstantInt::get(i64_, fieldNames.size()),
               bytesSlot, lengthSlot});
          auto *badField = llvm::BasicBlock::Create(ctx_, "json.enum.unknown.field", fn);
          auto *fieldsOk = llvm::BasicBlock::Create(ctx_, "json.enum.fields", fn);
          builder_.CreateCondBr(
              builder_.CreateICmpNE(unknownField, llvm::ConstantInt::get(i64_, 0)), badField, fieldsOk);
          builder_.SetInsertPoint(badField);
          setNameIfAbsent(builder_.CreateLoad(ptr_, bytesSlot),
                          builder_.CreateLoad(i64_, lengthSlot));
          retStatus(kJsUnknownField);
          builder_.SetInsertPoint(fieldsOk);
        }
        auto *payload = createEntryAlloca(slotType(enumName), "json.payload");
        builder_.CreateStore(llvm::Constant::getNullValue(slotType(enumName)), payload);
        std::vector<llvm::AllocaInst *> temporaries;
        for (size_t i = 0; i < fields.size(); ++i) {
          if (fields[i].isUnit()) {
            temporaries.push_back(nullptr);
            continue;
          }
          const std::string &fieldName = fieldNames[i];
          llvm::Value *child = builder_.CreateCall(
              runtimeFn("thesis_json_node_object_get",
                        llvm::FunctionType::get(ptr_, {ptr_, ptr_, i64_}, false)),
              {variantNode, rawStringConstant(fieldName),
               llvm::ConstantInt::get(i64_, fieldName.size())});
          auto *present = llvm::BasicBlock::Create(ctx_, "json.field.present", fn);
          auto *absent = llvm::BasicBlock::Create(ctx_, "json.field.absent", fn);
          builder_.CreateCondBr(builder_.CreateICmpNE(child, llvm::Constant::getNullValue(ptr_)),
                                present, absent);
          builder_.SetInsertPoint(absent);
          for (size_t j = 0; j < i; ++j)
            if (temporaries[j] != nullptr) release(fields[j], temporaries[j]);
          setName(fieldName);
          retStatus(kJsMissingField);
          builder_.SetInsertPoint(present);
          auto *temporary = createEntryAlloca(llvmType(fields[i]), "json.field.value");
          zeroInit(temporary);
          temporaries.push_back(temporary);
          llvm::Value *inner = emitJsonDecodeCall(fields[i], child, temporary, context);
          auto *good = llvm::BasicBlock::Create(ctx_, "json.field.ok", fn);
          auto *bad = llvm::BasicBlock::Create(ctx_, "json.field.bad", fn);
          builder_.CreateCondBr(builder_.CreateICmpEQ(inner, status(kJsOk)), good, bad);
          builder_.SetInsertPoint(bad);
          for (size_t j = 0; j < i; ++j)
            if (temporaries[j] != nullptr) release(fields[j], temporaries[j]);
          builder_.CreateRet(inner);
          builder_.SetInsertPoint(good);
          setName(fieldName);
        }
        // 建值：字段逐个搬进负载槽；递归字段装箱。
        llvm::Value *payloadValue = llvm::Constant::getNullValue(slotType(enumName));
        for (size_t i = 0; i < fields.size(); ++i) {
          llvm::Value *fieldValue;
          if (fields[i].isUnit()) {
            fieldValue = llvm::ConstantInt::get(i8_, 0);
          } else {
            fieldValue = builder_.CreateLoad(llvmType(fields[i]), temporaries[i]);
            if (boxedField(enumName, variantName, i)) {
              auto *box = builder_.CreateCall(
                  mod_.getFunction("thesis_alloc"),
                  {llvm::ConstantInt::get(i32_, boxHeapType(fields[i])),
                   llvm::ConstantExpr::getSizeOf(llvmType(fields[i]))},
                  "json.box");
              builder_.CreateStore(fieldValue, box);
              fieldValue = box;
            }
          }
          payloadValue = builder_.CreateInsertValue(
              payloadValue, fieldValue, layout.indices.at(variantName).at(i), "json.field.value");
        }
        llvm::Value *value = llvm::Constant::getNullValue(layout.type);
        value = builder_.CreateInsertValue(
            value, llvm::ConstantInt::get(i64_, static_cast<uint64_t>(entry.first)), 0);
        value = builder_.CreateInsertValue(value, payloadValue, 1);
        builder_.CreateStore(value, out);
        retStatus(kJsOk);
      }
      builder_.SetInsertPoint(after);
      retStatus(kJsMissingVariant);
      return;
    }
    default:
      bug("derive Json 不支持的类型进入了解码器:" + type.displayName());
  }
}

llvm::Value *Emitter::emitJsonDecode(const Expr &e) {
  const Ty &resultTy = e.ty;
  if (resultTy.kind != Ty::Result || !resultTy.ok || !resultTy.err)
    bug("json_decode 的结果类型不是 Result");
  const Ty &target = *resultTy.ok;
  const std::string errName = resultTy.err->enumName;
  const EnumLayout &errLayout = layoutOf(errName);
  auto *resultTyLlvm = resultStruct(resultTy);
  auto statusIs = [&](JsonStatus value) {
    return llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx_), static_cast<uint64_t>(value));
  };

  llvm::Value *text = emitArgument(e.argAt(0)).ir;
  llvm::Value *bytes = textData(text);
  llvm::Value *length = builder_.CreateCall(
      runtimeFn("thesis_text_byte_length", llvm::FunctionType::get(i64_, {ptr_}, false)), {text});
  llvm::Value *node = builder_.CreateCall(
      runtimeFn("thesis_json_node_parse",
                llvm::FunctionType::get(ptr_, {ptr_, i64_}, false)),
      {bytes, length});

  auto *resultSlot = createEntryAlloca(resultTyLlvm, "json.result");
  auto *parsed = llvm::BasicBlock::Create(ctx_, "json.parse.ok", currentLlvmFn_);
  auto *broken = llvm::BasicBlock::Create(ctx_, "json.parse.bad", currentLlvmFn_);
  auto *done = llvm::BasicBlock::Create(ctx_, "json.done", currentLlvmFn_);
  builder_.CreateCondBr(builder_.CreateICmpNE(node, llvm::Constant::getNullValue(ptr_)), parsed,
                        broken);

  // 语法错误：`JsonDecodeError.Syntax(消息)`。
  builder_.SetInsertPoint(broken);
  {
    llvm::Value *message = builder_.CreateCall(
        runtimeFn("thesis_json_last_error_text", llvm::FunctionType::get(ptr_, {}, false)), {});
    llvm::Value *failure = variantFor(errName, "Syntax", message,
                                      errLayout.indices.at("Syntax").at(0));
    llvm::Value *value = llvm::Constant::getNullValue(resultTyLlvm);
    value = builder_.CreateInsertValue(value, llvm::ConstantInt::get(i8_, 0), 0);
    value = builder_.CreateInsertValue(value, failure, 2);
    builder_.CreateStore(value, resultSlot);
    builder_.CreateBr(done);
  }

  builder_.SetInsertPoint(parsed);
  auto *context = createEntryAlloca(jsonErrorContextType(), "json.context");
  builder_.CreateStore(llvm::Constant::getNullValue(jsonErrorContextType()), context);
  auto *outValue = createEntryAlloca(llvmType(target), "json.value");
  builder_.CreateStore(llvm::Constant::getNullValue(llvmType(target)), outValue);
  llvm::Value *statusValue = emitJsonDecodeCall(target, node, outValue, context);
  auto *good = llvm::BasicBlock::Create(ctx_, "json.decode.ok", currentLlvmFn_);
  auto *bad = llvm::BasicBlock::Create(ctx_, "json.decode.bad", currentLlvmFn_);
  builder_.CreateCondBr(builder_.CreateICmpEQ(statusValue, statusIs(kJsOk)), good, bad);

  builder_.SetInsertPoint(good);
  {
    llvm::Value *value = llvm::Constant::getNullValue(resultTyLlvm);
    value = builder_.CreateInsertValue(value, llvm::ConstantInt::get(i8_, 1), 0);
    value = builder_.CreateInsertValue(value, builder_.CreateLoad(llvmType(target), outValue), 1);
    builder_.CreateStore(value, resultSlot);
    builder_.CreateCall(runtimeFn("thesis_json_node_free",
                                  llvm::FunctionType::get(voidTy_, {ptr_}, false)),
                        {node});
    builder_.CreateBr(done);
  }

  builder_.SetInsertPoint(bad);
  {
    // 先把借用自节点树的名字拷成 Text，再释放树。
    auto *nameSlot = builder_.CreateStructGEP(jsonErrorContextType(), context, 1);
    auto *lengthSlot = builder_.CreateStructGEP(jsonErrorContextType(), context, 2);
    llvm::Value *nameBytes = builder_.CreateLoad(ptr_, nameSlot);
    llvm::Value *nameLength = builder_.CreateLoad(i64_, lengthSlot);
    llvm::Value *safeBytes = builder_.CreateSelect(
        builder_.CreateICmpEQ(nameBytes, llvm::Constant::getNullValue(ptr_)),
        rawStringConstant(""), nameBytes);
    llvm::Value *nameText = builder_.CreateCall(
        runtimeFn("thesis_text_from_utf8",
                  llvm::FunctionType::get(ptr_, {ptr_, i64_}, false)),
        {safeBytes, nameLength});
    auto *failSwitch =
        builder_.CreateSwitch(statusValue, good, 5);  // 兜底：按 Ok 走（不会发生）
    std::vector<std::pair<JsonStatus, const char *>> variants = {
        {kJsMissingVariant, "MissingVariant"},
        {kJsUnknownVariant, "UnknownVariant"},
        {kJsMissingField, "MissingField"},
        {kJsTypeMismatch, "TypeMismatch"},
        {kJsUnknownField, "UnknownField"}};
    for (const auto &entry : variants) {
      auto *block = llvm::BasicBlock::Create(ctx_, "json.error." + std::string(entry.second),
                                             currentLlvmFn_);
      failSwitch->addCase(statusIs(entry.first), block);
      builder_.SetInsertPoint(block);
      llvm::Value *failure;
      const std::string variant = entry.second;
      if (variant == "MissingVariant") {
        llvm::Value *value = llvm::Constant::getNullValue(errLayout.type);
        value = builder_.CreateInsertValue(
            value, llvm::ConstantInt::get(i64_, static_cast<uint64_t>(errLayout.tags.at(variant))),
            0);
        failure = value;
      } else {
        failure = variantFor(errName, variant, nameText, errLayout.indices.at(variant).at(0));
      }
      llvm::Value *value = llvm::Constant::getNullValue(resultTyLlvm);
      value = builder_.CreateInsertValue(value, llvm::ConstantInt::get(i8_, 0), 0);
      value = builder_.CreateInsertValue(value, failure, 2);
      builder_.CreateStore(value, resultSlot);
      builder_.CreateCall(runtimeFn("thesis_json_node_free",
                                    llvm::FunctionType::get(voidTy_, {ptr_}, false)),
                          {node});
      builder_.CreateBr(done);
    }
  }

  builder_.SetInsertPoint(done);
  return builder_.CreateLoad(resultTyLlvm, resultSlot, "json.decoded");
}

}  // namespace thesis::emit_detail