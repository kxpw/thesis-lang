// Structural hashing for Map keys and Set elements. Follows emit_equality.cpp
// case by case: whatever `==` compares is what gets hashed, so two values that
// compare equal always hash equal. Helpers borrow their operand.
#include "thesis/emit_internal.h"

#include <functional>

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

// Key types are exactly the comparable types with no Float inside (the type
// checker rejects the rest, see requireCollectionKey). Float has no usable
// hash: NaN is not equal to itself.
bool Emitter::valueHashable(const Ty &type) {
  if (!valueComparable(type)) return false;
  std::set<std::string> seen;
  std::function<bool(const Ty &)> floatFree = [&](const Ty &t) {
    switch (t.kind) {
      case Ty::Float: case Ty::FloatArray:
        return false;
      case Ty::Option: case Ty::List:
        return t.element && floatFree(*t.element);
      case Ty::Result:
        return t.ok && t.err && floatFree(*t.ok) && floatFree(*t.err);
      case Ty::Collection:
        for (const Ty &field : t.fields) if (!floatFree(field)) return false;
        return true;
      case Ty::Variant: case Ty::Payload: {
        if (!seen.insert(t.enumName).second) return true;
        const auto &layout = layoutOf(t.enumName);
        for (const auto &variant : layout.fields)
          for (const Ty &field : variant.second) if (!floatFree(field)) return false;
        return true;
      }
      default:
        return true;
    }
  };
  return floatFree(type);
}

llvm::Function *Emitter::hashFor(const Ty &type) {
  const std::string key = valueTypeKey(type);
  auto found = hashFns_.find(key);
  if (found != hashFns_.end()) return found->second;
  if (!valueHashable(type)) bug("不可作键的类型进入哈希发射: " + type.displayName());
  llvm::Type *valueTy = type.isUnit() ? i8_ : llvmType(type);
  auto *function = llvm::Function::Create(llvm::FunctionType::get(i64_, {valueTy}, false),
      llvm::GlobalValue::InternalLinkage, "__thesis_hash_" + std::to_string(hashFns_.size()), mod_);
  // Register before constructing the body: an enum may contain List<itself>.
  hashFns_[key] = function;
  auto *entry = llvm::BasicBlock::Create(ctx_, "entry", function);
  llvm::IRBuilder<> out(entry);
  llvm::Value *value = &*function->arg_begin();
  auto number = [&](uint64_t n) { return llvm::ConstantInt::get(i64_, n); };
  // Order-dependent fold of one more part into the running state. It does not
  // have to spread bits well on its own: the runtime mixes the final result
  // before it picks a table slot.
  auto combine = [&](llvm::Value *state, llvm::Value *part) -> llvm::Value * {
    auto *rotated = out.CreateOr(out.CreateShl(state, 5), out.CreateLShr(state, 59));
    return out.CreateMul(out.CreateXor(rotated, part), number(0x517cc1b727220a95ull));
  };
  auto part = [&](const Ty &child, llvm::Value *v) -> llvm::Value * {
    if (child.isUnit()) return number(0);
    return out.CreateCall(hashFor(child), {v}, "hash");
  };
  auto runtime = [&](const char *name) -> llvm::Value * {
    return out.CreateCall(runtimeFn(name, llvm::FunctionType::get(i64_, {ptr_}, false)), {value});
  };
  switch (type.kind) {
    case Ty::Unit:
      out.CreateRet(number(0));
      break;
    case Ty::Int:
      out.CreateRet(value);
      break;
    case Ty::Bool:
      out.CreateRet(out.CreateZExt(value, i64_));
      break;
    case Ty::Text: case Ty::Path:
      out.CreateRet(runtime("thesis_text_hash"));
      break;
    case Ty::Bytes:
      out.CreateRet(runtime("thesis_bytes_hash"));
      break;
    case Ty::BigInt:
      out.CreateRet(runtime("thesis_bigint_hash"));
      break;
    case Ty::Collection:
      out.CreateRet(runtime("thesis_collection_hash"));
      break;
    case Ty::Decimal:
      // The representation is unique, so the two words are the value.
      out.CreateRet(combine(combine(number(4), out.CreateExtractValue(value, 0)),
                            out.CreateExtractValue(value, 1)));
      break;
    case Ty::List: {
      auto *count = out.CreateLoad(i64_, value);
      auto *loop = llvm::BasicBlock::Create(ctx_, "list.loop", function);
      auto *body = llvm::BasicBlock::Create(ctx_, "list.item", function);
      auto *done = llvm::BasicBlock::Create(ctx_, "list.done", function);
      out.CreateBr(loop);
      out.SetInsertPoint(loop);
      auto *index = out.CreatePHI(i64_, 2, "index");
      auto *state = out.CreatePHI(i64_, 2, "state");
      index->addIncoming(number(0), entry);
      state->addIncoming(count, entry);
      out.CreateCondBr(out.CreateICmpULT(index, count), body, done);
      out.SetInsertPoint(body);
      const Ty &element = *type.element;
      llvm::Value *next = state;
      if (!element.isUnit()) {
        llvm::Type *itemTy = llvmType(element);
        auto *at = out.CreateGEP(itemTy, out.CreateGEP(i8_, value, number(16)), index);
        next = combine(state, part(element, out.CreateLoad(itemTy, at)));
      }
      auto *incremented = out.CreateAdd(index, number(1));
      out.CreateBr(loop);
      index->addIncoming(incremented, body);
      state->addIncoming(next, body);
      out.SetInsertPoint(done);
      out.CreateRet(state);
      break;
    }
    case Ty::Option: {
      auto *none = llvm::BasicBlock::Create(ctx_, "none", function);
      auto *some = llvm::BasicBlock::Create(ctx_, "some", function);
      out.CreateCondBr(out.CreateICmpEQ(out.CreateExtractValue(value, 0),
          llvm::ConstantInt::get(i8_, 0)), none, some);
      out.SetInsertPoint(none);
      out.CreateRet(number(1));
      out.SetInsertPoint(some);
      out.CreateRet(combine(number(2), part(*type.element, type.element->isUnit() ?
          nullptr : out.CreateExtractValue(value, 1))));
      break;
    }
    case Ty::Result: {
      auto *success = llvm::BasicBlock::Create(ctx_, "payload", function);
      auto *failure = llvm::BasicBlock::Create(ctx_, "error.payload", function);
      out.CreateCondBr(out.CreateICmpNE(out.CreateExtractValue(value, 0),
          llvm::ConstantInt::get(i8_, 0)), success, failure);
      out.SetInsertPoint(success);
      out.CreateRet(combine(number(2), part(*type.ok, type.ok->isUnit() ?
          nullptr : out.CreateExtractValue(value, 1))));
      out.SetInsertPoint(failure);
      out.CreateRet(combine(number(3), part(*type.err, type.err->isUnit() ?
          nullptr : out.CreateExtractValue(value, 2))));
      break;
    }
    case Ty::Variant: case Ty::Payload: {
      const EnumLayout &layout = layoutOf(type.enumName);
      auto *tag = out.CreateExtractValue(value, 0);
      auto *unknown = llvm::BasicBlock::Create(ctx_, "variant.unknown", function);
      auto *select = out.CreateSwitch(tag, unknown, layout.fields.size());
      out.SetInsertPoint(unknown);
      out.CreateRet(tag);
      for (const auto &variant : layout.fields) {
        auto *arm = llvm::BasicBlock::Create(ctx_, "variant." + variant.first, function);
        select->addCase(llvm::cast<llvm::ConstantInt>(
            llvm::ConstantInt::get(i64_, layout.tags.at(variant.first))), arm);
        out.SetInsertPoint(arm);
        llvm::Value *state = combine(number(5), tag);
        for (size_t i = 0; i < variant.second.size(); ++i) {
          if (variant.second[i].isUnit()) continue;
          state = combine(state, part(variant.second[i],
              fieldValue(out, value, type.enumName, variant.first, i)));
        }
        out.CreateRet(state);
      }
      break;
    }
    default:
      bug("这个类型没有哈希: " + type.displayName());
  }
  return function;
}

}  // namespace thesis::emit_detail
