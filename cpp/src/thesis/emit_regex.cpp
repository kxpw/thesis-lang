// 正则三内建的发射：`regex_match` / `regex_find` / `regex_replace`。
//
// 为什么单开一个文件（和 `emit_text.cpp` / `emit_stdlib2.cpp` 同一个理由）：
// 三条都要组装 `Result<…, RegexError>`，其中 `regex_find` 的成功支还是
// `Option<RegexMatch>`（记录里带一个 `List<Text>`），PHI 拼装摊进
// `emit_calls.cpp` 会让「有哪些内建」没有一处能一眼看完。
//
// 三条共同的约定（和 `emitFsResult` 一致）：
//   - 运行期只回报「一个状态码 / 一个持有引用的值」+ 一个出错位置；
//   - `Result`、`Option`、`RegexMatch` 的**布局归发射器**，运行期不碰
//     编译器内部表示；
//   - 失败支的负载带**那个** pattern 与 `at` —— 错误要指出是哪一层出的错。

#include "thesis/emit_internal.h"

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

namespace {
llvm::Constant *zeroI64(llvm::Type *i64) { return llvm::ConstantInt::get(i64, 0); }
}  // namespace

/// 三个内建共用的 `Result<…, RegexError>` 组装。
///
/// `invalid` 是「pattern 不合法」的 i1（来自运行期的 -1 / null）；`ok` 是成功
/// 支的值（Bool / Option<RegexMatch> / Text），在分支之前就算好 —— 它在
/// 失败路径上不会被用到，所以不需要延迟求值。
llvm::Value *Emitter::emitRegexResult(const Expr &e, llvm::Value *invalid, llvm::Value *atSlot,
                                      llvm::Value *pattern, const std::string &label,
                                      llvm::Value *ok) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *okBlock = llvm::BasicBlock::Create(ctx_, label + ".ok", fn);
  auto *errBlock = llvm::BasicBlock::Create(ctx_, label + ".err", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, label + ".done", fn);
  builder_.CreateCondBr(invalid, errBlock, okBlock);

  llvm::StructType *st = resultStruct(e.ty);
  builder_.SetInsertPoint(okBlock);
  llvm::Value *okResult = llvm::Constant::getNullValue(st);
  okResult = builder_.CreateInsertValue(okResult, llvm::ConstantInt::get(i8_, 1), 0, "ok.tag");
  okResult = builder_.CreateInsertValue(okResult, ok, 1, "ok.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *okEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(errBlock);
  const auto &errorName = e.ty.err->enumName;
  const EnumLayout &layout = layoutOf(errorName);
  const std::vector<unsigned> &lanes = layout.indices.at("InvalidPattern");
  const auto tag = layout.tags.at("InvalidPattern");
  // 错误值里那一份 pattern 是**新持有的一份引用**：Result 可能活得比表达式久。
  llvm::Value *patternCopy = copyValue(pattern, Ty(Ty::Text));
  llvm::Value *slot = llvm::Constant::getNullValue(slotType(errorName));
  slot = builder_.CreateInsertValue(slot, llvm::ConstantInt::get(i64_, tag), 0, "err.regex.tag");
  slot = builder_.CreateInsertValue(slot, patternCopy, lanes.at(0), "err.regex.pattern");
  slot = builder_.CreateInsertValue(slot, builder_.CreateLoad(i64_, atSlot, "err.regex.at.read"),
                                    lanes.at(1), "err.regex.at");
  llvm::Value *variant = llvm::Constant::getNullValue(layout.type);
  variant = builder_.CreateInsertValue(variant, llvm::ConstantInt::get(i64_, tag), 0,
                                       "err.variant.tag");
  variant = builder_.CreateInsertValue(variant, slot, 1, "err.variant.slot");
  llvm::Value *err = llvm::Constant::getNullValue(st);
  err = builder_.CreateInsertValue(err, llvm::ConstantInt::get(i8_, 0), 0, "err.tag");
  err = builder_.CreateInsertValue(err, variant, 2, "err.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *errEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(st, 2, label + ".result");
  phi->addIncoming(okResult, okEnd);
  phi->addIncoming(err, errEnd);
  return ownedResult(phi, e.ty);
}

/// `regex_match(pattern, text) -> Result<Bool, RegexError>`：整串匹配。
/// 运行期返回 1 / 0 / -1（-1 = pattern 不合法，位置写进 `at`）。
llvm::Value *Emitter::emitRegexMatchResult(const Expr &e) {
  llvm::Value *pattern = emitArgument(e.argAt(0)).ir;
  llvm::Value *text = emitArgument(e.argAt(1)).ir;
  auto *atSlot = createEntryAlloca(i64_, "regex.at");
  builder_.CreateStore(zeroI64(i64_), atSlot);
  auto *raw = builder_.CreateCall(
      runtimeFn("thesis_regex_match_raw", llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_}, false)),
      {pattern, text, atSlot}, "regex.match");
  llvm::Value *invalid = builder_.CreateICmpSLT(raw, zeroI64(i64_), "regex.invalid?");
  llvm::Value *ok = builder_.CreateICmpEQ(raw, llvm::ConstantInt::get(i64_, 1), "regex.matched");
  return emitRegexResult(e, invalid, atSlot, pattern, "regex.match", ok);
}

/// `regex_find(pattern, text) -> Result<Option<RegexMatch>, RegexError>`。
/// 成功支是「记录」：`{ start, end, groups }`，下标按码点，`groups` 只装
/// 捕获组 1..n（整串匹配由 start/end 表示）。
llvm::Value *Emitter::emitRegexFindResult(const Expr &e) {
  llvm::Value *pattern = emitArgument(e.argAt(0)).ir;
  llvm::Value *text = emitArgument(e.argAt(1)).ir;
  auto *atSlot = createEntryAlloca(i64_, "regex.at");
  auto *startSlot = createEntryAlloca(i64_, "regex.start");
  auto *endSlot = createEntryAlloca(i64_, "regex.end");
  auto *groupsSlot = createEntryAlloca(ptr_, "regex.groups");
  builder_.CreateStore(zeroI64(i64_), atSlot);
  builder_.CreateStore(zeroI64(i64_), startSlot);
  builder_.CreateStore(zeroI64(i64_), endSlot);
  builder_.CreateStore(llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_)),
                       groupsSlot);
  auto *raw = builder_.CreateCall(
      runtimeFn("thesis_regex_find_raw",
                llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_, ptr_, ptr_, i32_, ptr_}, false)),
      {pattern, text, startSlot, endSlot, groupsSlot,
       llvm::ConstantInt::get(i32_, listHeapType(Ty(Ty::Text))), atSlot},
      "regex.find");
  llvm::Value *invalid = builder_.CreateICmpSLT(raw, zeroI64(i64_), "regex.invalid?");
  llvm::Value *present = builder_.CreateICmpEQ(raw, llvm::ConstantInt::get(i64_, 1), "regex.found?");

  // `RegexMatch(start, end, groups)` —— 单变体枚举，tag + 三个字段槽。
  const auto &matchName = e.ty.ok->element->enumName;
  const EnumLayout &matchLayout = layoutOf(matchName);
  const std::vector<unsigned> &matchLanes = matchLayout.indices.at("RegexMatch");
  const auto matchTag = matchLayout.tags.at("RegexMatch");
  llvm::Value *payload = llvm::Constant::getNullValue(slotType(matchName));
  payload = builder_.CreateInsertValue(payload, llvm::ConstantInt::get(i64_, matchTag), 0,
                                       "match.tag");
  payload = builder_.CreateInsertValue(payload, builder_.CreateLoad(i64_, startSlot, "match.start"),
                                       matchLanes.at(0), "match.start.slot");
  payload = builder_.CreateInsertValue(payload, builder_.CreateLoad(i64_, endSlot, "match.end"),
                                       matchLanes.at(1), "match.end.slot");
  payload = builder_.CreateInsertValue(payload, builder_.CreateLoad(ptr_, groupsSlot, "match.groups"),
                                       matchLanes.at(2), "match.groups.slot");
  llvm::Value *record = llvm::Constant::getNullValue(matchLayout.type);
  record = builder_.CreateInsertValue(record, llvm::ConstantInt::get(i64_, matchTag), 0,
                                      "record.tag");
  record = builder_.CreateInsertValue(record, payload, 1, "record.payload");

  // `Option<RegexMatch>`：`{ i8 存在, RegexMatch }`（和 `read_line` 的 Option 同形）。
  llvm::Type *optionTy = llvmType(*e.ty.ok);
  llvm::Value *some = llvm::Constant::getNullValue(optionTy);
  some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0, "some.tag");
  some = builder_.CreateInsertValue(some, record, 1, "some.record");
  llvm::Value *none = llvm::Constant::getNullValue(optionTy);
  llvm::Value *option = builder_.CreateSelect(present, some, none, "regex.option");
  return emitRegexResult(e, invalid, atSlot, pattern, "regex.find", option);
}

/// `regex_replace(pattern, text, to) -> Result<Text, RegexError>`。
/// 运行期返回「持有一份引用的 Text」或 null（null = pattern 不合法）。
llvm::Value *Emitter::emitRegexReplaceResult(const Expr &e) {
  llvm::Value *pattern = emitArgument(e.argAt(0)).ir;
  llvm::Value *text = emitArgument(e.argAt(1)).ir;
  llvm::Value *replacement = emitArgument(e.argAt(2)).ir;
  auto *atSlot = createEntryAlloca(i64_, "regex.at");
  builder_.CreateStore(zeroI64(i64_), atSlot);
  llvm::Value *result = builder_.CreateCall(
      runtimeFn("thesis_regex_replace_raw",
                llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_, ptr_}, false)),
      {pattern, text, replacement, atSlot}, "regex.replace");
  llvm::Value *invalid = builder_.CreateIsNull(result, "regex.invalid?");
  return emitRegexResult(e, invalid, atSlot, pattern, "regex.replace", result);
}

llvm::Value *Emitter::emitRegex(const Expr &e, const std::string &name) {
  if (name == "regex_match") return emitRegexMatchResult(e);
  if (name == "regex_find") return emitRegexFindResult(e);
  if (name == "regex_replace") return emitRegexReplaceResult(e);
  bug("没有实现的正则内建 " + name);
}

}  // namespace thesis::emit_detail
