// Typed structural equality. Helpers borrow their operands and never change ownership.
#include "thesis/emit_internal.h"
#include "thesis/sized_types.h"

#include <functional>
#include <utility>

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

std::string Emitter::valueTypeKey(const Ty &type) const {
  auto part = [](const std::string &s) { return std::to_string(s.size()) + ":" + s; };
  if (type.kind == Ty::Variant || type.kind == Ty::Payload)
    return "enum" + part(type.enumName);
  std::string key = std::to_string(static_cast<int>(type.kind)) + ";";
  if (type.kind == Ty::Option || type.kind == Ty::List)
    return key + (type.element && !type.elementUnknown ? part(valueTypeKey(*type.element)) : "?");
  if (type.kind == Ty::Result)
    return key + (type.ok ? part(valueTypeKey(*type.ok)) : "?") +
                 (type.err ? part(valueTypeKey(*type.err)) : "?");
  if (type.kind == Ty::Collection) {
    key += part(type.enumName);
    for (const Ty &field : type.fields) key += part(valueTypeKey(field));
  }
  if (type.kind == Ty::Tuple)
    for (const Ty &field : type.fields) key += part(valueTypeKey(field));
  if (type.kind == Ty::Sized) key += part(type.enumName);
  if (type.kind == Ty::Closure) {
    for (const Ty &parameter : type.params) key += part(valueTypeKey(parameter));
    key += type.ret ? part(valueTypeKey(*type.ret)) : "?";
  }
  return key;
}

bool Emitter::valueComparable(const Ty &type) {
  std::set<std::string> visiting;
  std::function<bool(const Ty &)> check = [&](const Ty &t) {
    switch (t.kind) {
      case Ty::Unit: case Ty::Int: case Ty::Float: case Ty::Bool: case Ty::Text: case Ty::Bytes: case Ty::Path:
        return true;
      // ROADMAP 7.4：`Decimal` 的表示唯一（同一个数只有一种缩放整数），所以它的
      // `==` 是良定义的等价关系 —— 它能做 `Map` 的键。`BigInt` 同理（规范化之后
      // 零只有一种表示）。`FloatArray` 的元素是 `Float`，所以**不可比较**，
      // 判据和 `Float` 本身是同一条（specs/numeric-design.md §4.4）。
      case Ty::Decimal: case Ty::BigInt:
        return true;
      case Ty::FloatArray:
        return false;
      case Ty::Closure:
        return false;
      // 定宽标量全都可比：整数按值，`F32` 沿用 `Float` 的精确比较。
      case Ty::Sized:
        return true;
      // 元组可比当且仅当每个字段可比：`(Int, Text)` 可以，`(Int, Fn<…>)` 不行。
      case Ty::Tuple:
        for (const Ty &field : t.fields)
          if (!check(field)) return false;
        return true;
      // 能力没有相等性：它们不是数据，没法从源码里造一个能力去比较。
      case Ty::Capability:
        return false;
      // 资源句柄也没有相等性：`==` 要问「是不是同一个句柄」，而句柄是第二类值，
      // 语言层面直接拒绝（T0475），不等到这里。
      case Ty::Resource:
        return false;
      // specs/foreign-handle-design.md：句柄没有结构相等，只有身份相等，而身份
      // 不是这门语言的值（类型层报 T0415，这里只让 switch 完整）。
      case Ty::ForeignHandle:
        return false;
      case Ty::Option: case Ty::List:
        return t.element && !t.elementUnknown && check(*t.element);
      case Ty::Result:
        return !t.resultPartial && t.ok && t.err && check(*t.ok) && check(*t.err);
      case Ty::Collection:
        if (t.enumName != "Map" && t.enumName != "Set") return false;
        for (const Ty &field : t.fields) if (!check(field)) return false;
        return true;
      case Ty::Variant: case Ty::Payload: {
        if (!visiting.insert(t.enumName).second) return true;
        const auto &layout = layoutOf(t.enumName);
        for (const auto &variant : layout.fields)
          for (const Ty &field : variant.second) if (!check(field)) return false;
        visiting.erase(t.enumName);
        return true;
      }
    }
    return false;
  };
  return check(type);
}

llvm::Function *Emitter::equalityFor(const Ty &type) {
  const std::string key = valueTypeKey(type);
  auto found = equalityFns_.find(key);
  if (found != equalityFns_.end()) return found->second;
  if (!valueComparable(type)) bug("不可比较的类型进入结构相等发射: " + type.displayName());
  llvm::Type *valueTy = type.isUnit() ? i8_ : llvmType(type);
  auto *signature = llvm::FunctionType::get(i1_, {valueTy, valueTy}, false);
  auto *function = llvm::Function::Create(signature, llvm::GlobalValue::InternalLinkage,
      "__thesis_equal_" + std::to_string(equalityFns_.size()), mod_);
  // Register before constructing the body: an enum may contain List<itself>.
  equalityFns_[key] = function;
  auto *entry = llvm::BasicBlock::Create(ctx_, "entry", function);
  llvm::IRBuilder<> out(entry);
  auto argument = function->arg_begin();
  llvm::Value *left = &*argument++;
  llvm::Value *right = &*argument;
  auto compare = [&](const Ty &child, llvm::Value *a, llvm::Value *b) -> llvm::Value * {
    if (child.isUnit()) return llvm::ConstantInt::getTrue(ctx_);
    return out.CreateCall(equalityFor(child), {a, b}, "equal");
  };
  auto *yes = llvm::BasicBlock::Create(ctx_, "equal", function);
  auto *no = llvm::BasicBlock::Create(ctx_, "different", function);
  llvm::IRBuilder<>(yes).CreateRet(llvm::ConstantInt::getTrue(ctx_));
  llvm::IRBuilder<>(no).CreateRet(llvm::ConstantInt::getFalse(ctx_));
  switch (type.kind) {
    case Ty::Unit:
      out.CreateBr(yes);
      break;
    case Ty::Int: case Ty::Bool:
      out.CreateCondBr(out.CreateICmpEQ(left, right), yes, no);
      break;
    case Ty::Float:
      out.CreateCondBr(out.CreateFCmpOEQ(left, right), yes, no);
      break;
    case Ty::Text: case Ty::Path: {
      auto *runtime = runtimeFn("thesis_text_equal",
          llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
      auto *same = out.CreateCall(runtime, {left, right});
      out.CreateCondBr(out.CreateICmpNE(same, llvm::ConstantInt::get(i64_, 0)), yes, no);
      break;
    }
    case Ty::Bytes: {
      // `Bytes` 是逐字节比,它自己的原语(不能借用 `thesis_text_equal`:
      // 虽然表示一样,但那是两个不同的类型,混用会让以后改一个表示变成两处风险)。
      auto *runtime = runtimeFn("thesis_bytes_equal",
          llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
      auto *same = out.CreateCall(runtime, {left, right});
      out.CreateCondBr(out.CreateICmpNE(same, llvm::ConstantInt::get(i64_, 0)), yes, no);
      break;
    }
    case Ty::Sized: {
      const SizedTypeInfo *info = findSizedType(type.enumName);
      if (info == nullptr) bug("unregistered sized type " + type.enumName);
      if (info->floating) {
        out.CreateCondBr(out.CreateFCmpOEQ(left, right), yes, no);
      } else {
        out.CreateCondBr(out.CreateICmpEQ(left, right), yes, no);
      }
      break;
    }
    case Ty::Tuple: {
      // 逐字段与：先把所有字段比出来，最后一次分支。字段是值（`extractvalue`），
      // 不落栈。空元组 `()` 在语言里就是 `Unit`，走不到这里。
      llvm::Value *same = llvm::ConstantInt::getTrue(ctx_);
      for (size_t i = 0; i < type.fields.size(); ++i) {
        auto *a = out.CreateExtractValue(left, static_cast<unsigned>(i));
        auto *b = out.CreateExtractValue(right, static_cast<unsigned>(i));
        llvm::Value *field = out.CreateCall(equalityFor(type.fields[i]), {a, b}, "tuple.field");
        same = out.CreateAnd(same, field);
      }
      out.CreateCondBr(same, yes, no);
      break;
    }
    case Ty::Collection: {
      auto *same = out.CreateCall(mod_.getFunction("thesis_collection_equal"), {left, right});
      out.CreateCondBr(out.CreateICmpNE(same, llvm::ConstantInt::get(i64_, 0)), yes, no);
      break;
    }
    case Ty::Decimal: {
      // 表示唯一 ⇒ `==` 就是比两个 128 位字。Decimal 是纯值 `{lo, hi}`，
      // 直接 extract/compare，不落栈、不调运行期。
      auto *llo = out.CreateExtractValue(left, 0);
      auto *lhi = out.CreateExtractValue(left, 1);
      auto *rlo = out.CreateExtractValue(right, 0);
      auto *rhi = out.CreateExtractValue(right, 1);
      auto *same = out.CreateAnd(out.CreateICmpEQ(llo, rlo), out.CreateICmpEQ(lhi, rhi));
      out.CreateCondBr(same, yes, no);
      break;
    }
    case Ty::BigInt: {
      auto *same = runtimeFn("thesis_bigint_equal",
          llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
      auto *result = out.CreateCall(same, {left, right});
      out.CreateCondBr(out.CreateICmpNE(result, llvm::ConstantInt::get(i64_, 0)), yes, no);
      break;
    }
    case Ty::FloatArray:
      bug("FloatArray is not comparable and must never reach the equality emitter");
    case Ty::List: {
      auto *leftCount = out.CreateLoad(i64_, left);
      auto *rightCount = out.CreateLoad(i64_, right);
      auto *loop = llvm::BasicBlock::Create(ctx_, "list.loop", function);
      auto *body = llvm::BasicBlock::Create(ctx_, "list.item", function);
      auto *next = llvm::BasicBlock::Create(ctx_, "list.next", function);
      out.CreateCondBr(out.CreateICmpEQ(leftCount, rightCount), loop, no);
      out.SetInsertPoint(loop);
      auto *index = out.CreatePHI(i64_, 2, "index");
      index->addIncoming(llvm::ConstantInt::get(i64_, 0), entry);
      out.CreateCondBr(out.CreateICmpULT(index, leftCount), body, yes);
      out.SetInsertPoint(body);
      const Ty &element = *type.element;
      if (element.isUnit()) {
        out.CreateBr(next);
      } else {
        llvm::Type *itemTy = llvmType(element);
        auto *a = out.CreateGEP(itemTy, out.CreateGEP(i8_, left, llvm::ConstantInt::get(i64_, 16)), index);
        auto *b = out.CreateGEP(itemTy, out.CreateGEP(i8_, right, llvm::ConstantInt::get(i64_, 16)), index);
        auto *same = compare(element, out.CreateLoad(itemTy, a), out.CreateLoad(itemTy, b));
        out.CreateCondBr(same, next, no);
      }
      out.SetInsertPoint(next);
      auto *incremented = out.CreateAdd(index, llvm::ConstantInt::get(i64_, 1));
      out.CreateBr(loop);
      index->addIncoming(incremented, next);
      break;
    }
    case Ty::Option: case Ty::Result: {
      auto *tag = out.CreateExtractValue(left, 0);
      auto *sameTag = llvm::BasicBlock::Create(ctx_, "same.tag", function);
      auto *success = llvm::BasicBlock::Create(ctx_, "payload", function);
      out.CreateCondBr(out.CreateICmpEQ(tag, out.CreateExtractValue(right, 0)), sameTag, no);
      out.SetInsertPoint(sameTag);
      if (type.kind == Ty::Option) {
        out.CreateCondBr(out.CreateICmpEQ(tag, llvm::ConstantInt::get(i8_, 0)), yes, success);
        out.SetInsertPoint(success);
        const Ty &element = *type.element;
        if (element.isUnit()) out.CreateBr(yes);
        else out.CreateCondBr(compare(element, out.CreateExtractValue(left, 1),
            out.CreateExtractValue(right, 1)), yes, no);
      } else {
        auto *failure = llvm::BasicBlock::Create(ctx_, "error.payload", function);
        out.CreateCondBr(out.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), success, failure);
        out.SetInsertPoint(success);
        if (type.ok->isUnit()) out.CreateBr(yes);
        else out.CreateCondBr(compare(*type.ok, out.CreateExtractValue(left, 1),
            out.CreateExtractValue(right, 1)), yes, no);
        out.SetInsertPoint(failure);
        if (type.err->isUnit()) out.CreateBr(yes);
        else out.CreateCondBr(compare(*type.err, out.CreateExtractValue(left, 2),
            out.CreateExtractValue(right, 2)), yes, no);
      }
      break;
    }
    case Ty::Variant: case Ty::Payload: {
      const EnumLayout &layout = layoutOf(type.enumName);
      auto *tag = out.CreateExtractValue(left, 0);
      auto *dispatch = llvm::BasicBlock::Create(ctx_, "variant", function);
      out.CreateCondBr(out.CreateICmpEQ(tag, out.CreateExtractValue(right, 0)), dispatch, no);
      out.SetInsertPoint(dispatch);
      auto *select = out.CreateSwitch(tag, no, layout.fields.size());
      for (const auto &variant : layout.fields) {
        auto *arm = llvm::BasicBlock::Create(ctx_, "variant." + variant.first, function);
        select->addCase(llvm::cast<llvm::ConstantInt>(
            llvm::ConstantInt::get(i64_, layout.tags.at(variant.first))), arm);
        out.SetInsertPoint(arm);
        for (size_t i = 0; i < variant.second.size(); ++i) {
          if (variant.second[i].isUnit()) continue;
          auto *a = fieldValue(out, left, type.enumName, variant.first, i);
          auto *b = fieldValue(out, right, type.enumName, variant.first, i);
          auto *next = llvm::BasicBlock::Create(ctx_, "field.next", function);
          out.CreateCondBr(compare(variant.second[i], a, b), next, no);
          out.SetInsertPoint(next);
        }
        out.CreateBr(yes);
      }
      break;
    }
    case Ty::Closure:
      bug("闭包进入相等helper");
    case Ty::Resource:
      bug("资源句柄进入相等helper（type checker 必须先报 T0475）");
    case Ty::ForeignHandle:
      bug("C 句柄进入相等helper（type checker 必须先报 T0415）");
  }
  return function;
}

}  // namespace thesis::emit_detail
