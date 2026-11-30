// ROADMAP 2.4：文本算法的发射。
//
// 单独一个文件，理由和 `emit_float.cpp`、`emit_boxes.cpp` 一样：这些分支各自
// 只认自己的内建名，挤进 `emit_calls.cpp` 会让「有哪些内建」这件事没有一处
// 能一眼看完。

#include "thesis/emit_internal.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

llvm::Value *Emitter::emitTextOp(const Expr &e, const std::string &name) {
  const Ty textTy(Ty::Text);
  auto textArg = [&](size_t i) { return emitArgument(e.argAt(i)).ir; };
  auto textFn = [&](const char *fn, std::initializer_list<llvm::Value *> args,
                    const char *label) {
    // 形参个数各不相同（trim 一个、join 两个、replace 三个），签名按实参表推。
    std::vector<llvm::Type *> params(args.size(), ptr_);
    std::vector<llvm::Value *> values(args.begin(), args.end());
    return builder_.CreateCall(
        runtimeFn(fn, llvm::FunctionType::get(ptr_, params, false)), values, label);
  };
  if (name == "text_split" || name == "text_chars") {
    // 返回 `List<Text>`；堆类型由发射器给，运行期靠它把元素引用接上。
    const char *fn = name == "text_split" ? "thesis_text_split" : "thesis_text_chars";
    llvm::Value *a = textArg(0);
    if (name == "text_split") {
      return builder_.CreateCall(
          runtimeFn(fn, llvm::FunctionType::get(ptr_, {ptr_, ptr_, i32_}, false)),
          {a, textArg(1), llvm::ConstantInt::get(i32_, listHeapType(textTy))},
          "text.split");
    }
    return builder_.CreateCall(
        runtimeFn(fn, llvm::FunctionType::get(ptr_, {ptr_, i32_}, false)),
        {a, llvm::ConstantInt::get(i32_, listHeapType(textTy))}, "text.chars");
  }
  if (name == "text_join")
    return textFn("thesis_text_join", {textArg(0), textArg(1)}, "text.join");
  if (name == "text_trim") return textFn("thesis_text_trim", {textArg(0)}, "text.trim");
  if (name == "text_upper") return textFn("thesis_text_upper", {textArg(0)}, "text.upper");
  if (name == "text_lower") return textFn("thesis_text_lower", {textArg(0)}, "text.lower");
  if (name == "text_replace")
    return builder_.CreateCall(
        runtimeFn("thesis_text_replace", llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_}, false)),
        {textArg(0), textArg(1), textArg(2)}, "text.replace");
  if (name == "text_starts_with" || name == "text_ends_with") {
    // 运行期给 i64（1 = 是），语言里是 Bool（i1）。
    const char *fn = name == "text_starts_with" ? "thesis_text_starts_with" : "thesis_text_ends_with";
    auto *yes = builder_.CreateCall(
        runtimeFn(fn, llvm::FunctionType::get(i64_, {ptr_, ptr_}, false)),
        {textArg(0), textArg(1)}, "text.prefix");
    return builder_.CreateICmpNE(yes, llvm::ConstantInt::get(i64_, 0), "text.prefix?");
  }
  if (name == "text_find") {
    // `Option<Int>`：运行期用「1 = 找到 + 写出码点下标」回报，这里包成
    // `{ i8 标签, i64 值 }`（标签 1 = Some、0 = None，和 `text_to_int` 一致）。
    auto *out = createEntryAlloca(i64_, "text.find.at");
    builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), out);
    auto *found = builder_.CreateCall(
        runtimeFn("thesis_text_find", llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_}, false)),
        {textArg(0), textArg(1), out}, "text.find");
    auto *present = builder_.CreateICmpNE(found, llvm::ConstantInt::get(i64_, 0), "text.found?");
    llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
    result = builder_.CreateInsertValue(result, builder_.CreateZExt(present, i8_), 0);
    return builder_.CreateInsertValue(result, builder_.CreateLoad(i64_, out), 1);
  }
  if (name == "bytes_at") {
    // `Option<Int>`：运行期给 0..255，越界给 -1，这里包成 `{ i8 标签, i64 值 }`。
    auto *raw = builder_.CreateCall(
        runtimeFn("thesis_bytes_at", llvm::FunctionType::get(i64_, {ptr_, i64_}, false)),
        {textArg(0), textArg(1)}, "bytes.at");
    auto *present = builder_.CreateICmpSGE(raw, llvm::ConstantInt::get(i64_, 0), "bytes.present?");
    llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
    result = builder_.CreateInsertValue(result, builder_.CreateZExt(present, i8_), 0);
    return builder_.CreateInsertValue(result, raw, 1);
  }
  if (name == "bytes_slice") {
    return builder_.CreateCall(
        runtimeFn("thesis_bytes_slice", llvm::FunctionType::get(ptr_, {ptr_, i64_, i64_}, false)),
        {textArg(0), textArg(1), textArg(2)}, "bytes.slice");
  }
  if (name == "text_bytes")
    return builder_.CreateCall(
        runtimeFn("thesis_text_bytes", llvm::FunctionType::get(ptr_, {ptr_}, false)),
        {textArg(0)}, "text.bytes");
  if (name == "text_from_codepoint") {
    auto *atSlot = createEntryAlloca(i64_, "codepoint.at");
    builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), atSlot);
    llvm::Value *payload = builder_.CreateCall(
        runtimeFn("thesis_text_from_codepoint", llvm::FunctionType::get(ptr_, {i64_, ptr_}, false)),
        {textArg(0), atSlot}, "text.from.codepoint");
    return emitTextErrorResult(e, payload, atSlot, "codepoint");
  }
  if (name == "text_from_bytes_range") {
    auto *atSlot = createEntryAlloca(i64_, "text.from.bytes.range.at");
    llvm::Value *payload = builder_.CreateCall(
        runtimeFn("thesis_text_from_bytes_range",
                  llvm::FunctionType::get(ptr_, {ptr_, i64_, i64_, ptr_}, false)),
        {textArg(0), textArg(1), textArg(2), atSlot}, "text.from.bytes.range");
    return emitTextErrorResult(e, payload, atSlot, "text.bytes.range");
  }
  if (name == "text_from_bytes") {
    auto *atSlot = createEntryAlloca(i64_, "text.from.bytes.at");
    builder_.CreateStore(llvm::ConstantInt::get(i64_, -1), atSlot);
    llvm::Value *payload = builder_.CreateCall(
        runtimeFn("thesis_text_from_bytes", llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false)),
        {textArg(0), atSlot}, "text.from.bytes");
    return emitTextErrorResult(e, payload, atSlot, "text.bytes");
  }
  if (name == "bytes_from_list") {
    // `bytes_from_list(List<Int>) -> Option<Bytes>`。运行期在元素超出 0..255 时
    // 返回 null（不截断），这里把它折成 `Option`。
    llvm::Value *list = emitArgument(e.argAt(0)).ir;
    llvm::Value *bytes = builder_.CreateCall(
        runtimeFn("thesis_bytes_from_list",
                  llvm::FunctionType::get(ptr_, {ptr_}, false)),
        {list}, "bytes.from.list");
    llvm::StructType *st = llvm::cast<llvm::StructType>(llvmType(e.ty));
    llvm::Function *fn = builder_.GetInsertBlock()->getParent();
    auto *someBlock = llvm::BasicBlock::Create(ctx_, "bytes.some", fn);
    auto *noneBlock = llvm::BasicBlock::Create(ctx_, "bytes.none", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "bytes.done", fn);
    builder_.CreateCondBr(builder_.CreateIsNull(bytes, "bytes.invalid?"), noneBlock, someBlock);
    builder_.SetInsertPoint(someBlock);
    llvm::Value *some = llvm::Constant::getNullValue(st);
    some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0, "some.tag");
    some = builder_.CreateInsertValue(some, bytes, 1, "some.bytes");
    builder_.CreateBr(done);
    llvm::BasicBlock *someEnd = builder_.GetInsertBlock();
    builder_.SetInsertPoint(noneBlock);
    llvm::Value *none = llvm::Constant::getNullValue(st);
    none = builder_.CreateInsertValue(none, llvm::ConstantInt::get(i8_, 0), 0, "none.tag");
    builder_.CreateBr(done);
    llvm::BasicBlock *noneEnd = builder_.GetInsertBlock();
    builder_.SetInsertPoint(done);
    auto *phi = builder_.CreatePHI(st, 2, "bytes.option");
    phi->addIncoming(some, someEnd);
    phi->addIncoming(none, noneEnd);
    return ownedResult(phi, e.ty);
  }

  bug("没有实现的文本内建 " + name);
}

/// `Result<Text, TextError.InvalidUtf8(at)>` 的组装。
/// 转换失败时运行期给 null 并把位置写进槽。
llvm::Value *Emitter::emitTextErrorResult(const Expr &e, llvm::Value *payload,
                                          llvm::Value *atSlot, const std::string &label) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *okBlock = llvm::BasicBlock::Create(ctx_, label + ".ok", fn);
  auto *errBlock = llvm::BasicBlock::Create(ctx_, label + ".err", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, label + ".done", fn);
  builder_.CreateCondBr(builder_.CreateIsNull(payload, "invalid?"), errBlock, okBlock);

  llvm::StructType *st = resultStruct(e.ty);
  builder_.SetInsertPoint(okBlock);
  llvm::Value *ok = llvm::Constant::getNullValue(st);
  ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0, "ok.tag");
  ok = builder_.CreateInsertValue(ok, payload, 1, "ok.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *okEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(errBlock);
  // 错误枚举的名字从结果类型来：导入模块里的它是 `$m0$TextError`，
  // 写死 `TextError` 会找不到布局（imports.cpp 的前缀）。
  const std::string errName = e.ty.err != nullptr ? e.ty.err->enumName : std::string("TextError");
  const EnumLayout &layout = layoutOf(errName);
  const unsigned atLane = layout.indices.at("InvalidUtf8").front();
  llvm::Value *slot = llvm::Constant::getNullValue(slotType(errName));
  slot = builder_.CreateInsertValue(
      slot, llvm::ConstantInt::get(i64_, layout.tags.at("InvalidUtf8")), 0, "err.text.tag");
  slot = builder_.CreateInsertValue(slot, builder_.CreateLoad(i64_, atSlot), atLane, "err.text.at");
  llvm::Value *variant = llvm::Constant::getNullValue(layout.type);
  variant = builder_.CreateInsertValue(
      variant, llvm::ConstantInt::get(i64_, layout.tags.at("InvalidUtf8")), 0, "err.variant.tag");
  variant = builder_.CreateInsertValue(variant, slot, 1, "err.variant.slot");
  llvm::Value *err = llvm::Constant::getNullValue(st);
  err = builder_.CreateInsertValue(err, llvm::ConstantInt::get(i8_, 0), 0, "err.tag");
  err = builder_.CreateInsertValue(err, variant, 2, "err.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *errEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(st, 2, label + ".result");
  phi->addIncoming(ok, okEnd);
  phi->addIncoming(err, errEnd);
  return ownedResult(phi, e.ty);
}

}  // namespace thesis::emit_detail
