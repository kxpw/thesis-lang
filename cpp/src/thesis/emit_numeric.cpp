// ROADMAP 7.4 的三个数值类型的发射：内建函数、运算符之外的操作。
//
// 结构照抄 `emit_float.cpp`（最接近的先例）：
//   * 每个内建函数一个 `if (name == …)`；
//   * 转换函数返回 `Option<T>`，用「成功标志 + out 参数」的运行期 ABI 拼出
//     `{ i8 present, T value }`；
//   * `BigInt` 的除零是**值**（`Result`），不是陷阱 —— 和 `Decimal` 的选择不同，
//     理由见 specs/numeric-design.md §3.4。

#include "thesis/emit_internal.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

llvm::Value *Emitter::emitNumericBuiltin(const Expr &e, const std::string &name) {
  auto argument = [&](size_t index) { return emitArgument(e.argAt(index)).ir; };
  auto call = [&](const char *runtimeName, llvm::Type *ret,
                  std::initializer_list<llvm::Type *> args,
                  std::initializer_list<llvm::Value *> values,
                  const std::string &label) {
    auto *fn = runtimeFn(runtimeName, llvm::FunctionType::get(
        ret, llvm::ArrayRef<llvm::Type *>(args), false));
    return builder_.CreateCall(fn, llvm::ArrayRef<llvm::Value *>(values), label);
  };

  /* ---------- Decimal ---------- */
  //
  // **全部走指针**。MSVC 对「16 字节结构体返回值」用隐藏指针 ABI（`sret`），
  // 而 LLVM 的默认约定返回到两个寄存器 —— 两者对不上，生成的程序会在调用点
  // 直接段错误。所以 `Decimal` 的运行期原语统一是 `(…, Decimal *out)`，
  // 发射器把每个操作数落到一个 alloca 再传地址。任何 C ABI 都一致。

  // 把一个 Decimal 值落到栈上，返回它的地址。`Decimal` 是纯值（不参与 RC），
  // 所以这个 alloca 不需要登记所有权。
  auto decimalAddress = [&](size_t index, const char *name) {
    auto *slot = createEntryAlloca(decimalTy_, name);
    builder_.CreateStore(argument(index), slot);
    return slot;
  };
  auto decimalOut = [&](const char *name) { return createEntryAlloca(decimalTy_, name); };

  if (name == "decimal_from_text" || name == "decimal_from_int") {
    // `Option<Decimal>`：一个 i8 存在标志 + 16 字节的负载。
    auto *out = decimalOut("decimal.out");
    builder_.CreateStore(llvm::Constant::getNullValue(decimalTy_), out);
    llvm::Value *ok;
    if (name == "decimal_from_text") {
      ok = call("thesis_decimal_parse", i64_, {ptr_, ptr_}, {argument(0), out}, "decimal.parse");
    } else {
      ok = call("thesis_decimal_from_int", i64_, {i64_, ptr_}, {argument(0), out}, "decimal.from.int");
    }
    llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
    result = builder_.CreateInsertValue(
        result, builder_.CreateZExt(builder_.CreateICmpNE(ok, llvm::ConstantInt::get(i64_, 0)), i8_), 0);
    return builder_.CreateInsertValue(result, builder_.CreateLoad(decimalTy_, out), 1);
  }
  if (name == "text_from_decimal") {
    return call("thesis_text_from_decimal", ptr_, {ptr_}, {decimalAddress(0, "decimal.arg")}, "decimal.text");
  }
  if (name == "int_from_decimal") {
    auto *out = createEntryAlloca(i64_, "decimal.int.out");
    builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), out);
    auto *ok = call("thesis_decimal_to_int", i64_, {ptr_, ptr_},
                    {decimalAddress(0, "decimal.arg"), out}, "decimal.to.int");
    llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
    result = builder_.CreateInsertValue(
        result, builder_.CreateZExt(builder_.CreateICmpNE(ok, llvm::ConstantInt::get(i64_, 0)), i8_), 0);
    return builder_.CreateInsertValue(result, builder_.CreateLoad(i64_, out), 1);
  }
  if (name == "decimal_round") {
    // `places` 超出 0..4 时原样返回 —— 运行期原语已经这样定义，这里不再判。
    auto *out = decimalOut("decimal.round.out");
    call("thesis_decimal_round", voidTy_, {ptr_, i64_, ptr_},
         {decimalAddress(0, "decimal.arg"), argument(1), out}, "");
    return builder_.CreateLoad(decimalTy_, out);
  }
  if (name == "decimal_unwrap") {
    // `Option<Decimal>` → `Decimal`；`None` 是陷阱。
    //
    // 为什么是陷阱而不是 `Result`：这个函数的存在理由是「把一个**编译期已知能
    // 构造出来**的常量写成 Decimal」，`None` 只可能在用户手写了一个坏文本时出现，
    // 那是程序错误。需要 `Option` 语义的地方用 `match` 而不是它。
    auto *option = argument(0);
    auto *present = builder_.CreateExtractValue(option, 0, "decimal.unwrap.tag");
    auto *value = builder_.CreateExtractValue(option, 1, "decimal.unwrap.value");
    auto *fn = builder_.GetInsertBlock()->getParent();
    auto *failed = llvm::BasicBlock::Create(ctx_, "decimal.unwrap.none", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "decimal.unwrap.done", fn);
    builder_.CreateCondBr(builder_.CreateICmpNE(present, llvm::ConstantInt::get(i8_, 0)), done, failed);
    builder_.SetInsertPoint(failed);
    builder_.CreateCall(mod_.getFunction("thesis_trap"),
        {rawStringConstant("decimal_unwrap 收到了 None"),
         rawStringConstant(program_.file),
         llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx_), static_cast<long long>(currentLine_)),
         rawStringConstant(currentFunction_.empty() ? std::string("main") : currentFunction_)});
    builder_.CreateUnreachable();
    builder_.SetInsertPoint(done);
    return value;
  }

  /* ---------- BigInt ---------- */

  if (name == "bigint_from_int") return call("thesis_bigint_from_int", ptr_, {i64_}, {argument(0)}, "bigint.from.int");
  if (name == "bigint_from_text") {
    // 运行期用 null 表示解析失败，这里包成 `Option<BigInt>`。
    auto *value = call("thesis_bigint_from_text", ptr_, {ptr_}, {argument(0)}, "bigint.parse");
    auto *present = builder_.CreateICmpNE(value, llvm::Constant::getNullValue(ptr_));
    llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
    result = builder_.CreateInsertValue(result, builder_.CreateZExt(present, i8_), 0);
    return builder_.CreateInsertValue(result, value, 1);
  }
  if (name == "text_from_bigint") return call("thesis_text_from_bigint", ptr_, {ptr_}, {argument(0)}, "bigint.text");
  if (name == "bigint_add" || name == "bigint_sub" || name == "bigint_mul") {
    const char *runtimeName = name == "bigint_add"   ? "thesis_bigint_add"
                              : name == "bigint_sub" ? "thesis_bigint_sub"
                                                     : "thesis_bigint_mul";
    return call(runtimeName, ptr_, {ptr_, ptr_}, {argument(0), argument(1)}, "bigint.arith");
  }
  if (name == "bigint_negate") return call("thesis_bigint_negate", ptr_, {ptr_}, {argument(0)}, "bigint.negate");
  if (name == "bigint_unwrap") {
    // `Option<BigInt>` → `BigInt`；`None` 是陷阱（理由同 `decimal_unwrap`）。
    // 注意：`Some` 那一支借用的是 Option 负载里的引用，返回出去要**再持有一份** ——
    // 否则 Option 被释放时这个 BigInt 就跟着没了。
    auto *option = argument(0);
    auto *present = builder_.CreateExtractValue(option, 0, "bigint.unwrap.tag");
    auto *value = builder_.CreateExtractValue(option, 1, "bigint.unwrap.value");
    auto *fn = builder_.GetInsertBlock()->getParent();
    auto *failed = llvm::BasicBlock::Create(ctx_, "bigint.unwrap.none", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "bigint.unwrap.done", fn);
    builder_.CreateCondBr(builder_.CreateICmpNE(present, llvm::ConstantInt::get(i8_, 0)), done, failed);
    builder_.SetInsertPoint(failed);
    builder_.CreateCall(mod_.getFunction("thesis_trap"),
        {rawStringConstant("bigint_unwrap 收到了 None"),
         rawStringConstant(program_.file),
         llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx_), static_cast<long long>(currentLine_)),
         rawStringConstant(currentFunction_.empty() ? std::string("main") : currentFunction_)});
    builder_.CreateUnreachable();
    builder_.SetInsertPoint(done);
    return builder_.CreateCall(mod_.getFunction("thesis_retain"), {value}, "bigint.unwrap.owned");
  }
  if (name == "bigint_compare") {
    return call("thesis_bigint_compare", i64_, {ptr_, ptr_}, {argument(0), argument(1)}, "bigint.cmp");
  }
  if (name == "bigint_to_int") {
    auto *out = createEntryAlloca(i64_, "bigint.int.out");
    builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), out);
    auto *ok = call("thesis_bigint_to_int", i64_, {ptr_, ptr_}, {argument(0), out}, "bigint.to.int");
    llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
    result = builder_.CreateInsertValue(
        result, builder_.CreateZExt(builder_.CreateICmpNE(ok, llvm::ConstantInt::get(i64_, 0)), i8_), 0);
    return builder_.CreateInsertValue(result, builder_.CreateLoad(i64_, out), 1);
  }
  if (name == "bigint_div" || name == "bigint_rem") {
    // `Result<BigInt, BigIntError>`：除零是**值**，不是陷阱。理由：`BigInt` 的
    // 数据来自外部（解析出来的大数），「除以 0」在那里是数据问题，不是程序错误；
    // 而 `Decimal` 没有这条来源，它的除零一定是算错了。
    const char *runtimeName = name == "bigint_div" ? "thesis_bigint_div" : "thesis_bigint_rem";
    auto *flag = createEntryAlloca(i64_, "bigint.divide.by.zero");
    builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), flag);
    auto *value = call(runtimeName, ptr_, {ptr_, ptr_, ptr_}, {argument(0), argument(1), flag}, "bigint.div");
    auto *divided = builder_.CreateLoad(i64_, flag);
    auto *okBlock = llvm::BasicBlock::Create(ctx_, "bigint.div.ok", builder_.GetInsertBlock()->getParent());
    auto *errBlock = llvm::BasicBlock::Create(ctx_, "bigint.div.err", builder_.GetInsertBlock()->getParent());
    auto *doneBlock = llvm::BasicBlock::Create(ctx_, "bigint.div.done", builder_.GetInsertBlock()->getParent());
    builder_.CreateCondBr(builder_.CreateICmpEQ(divided, llvm::ConstantInt::get(i64_, 0)), okBlock, errBlock);
    // Ok 一支：tag 1，负载是 value。
    builder_.SetInsertPoint(okBlock);
    llvm::Value *ok = llvm::Constant::getNullValue(llvmType(e.ty));
    ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0);
    ok = builder_.CreateInsertValue(ok, value, 1);
    builder_.CreateBr(doneBlock);
    // Err 一支：tag 0，负载是 `BigIntError.DivideByZero` 的编号。
    builder_.SetInsertPoint(errBlock);
    llvm::Value *failure = llvm::Constant::getNullValue(llvmType(e.ty));
    failure = builder_.CreateInsertValue(failure, llvm::ConstantInt::get(i8_, 0), 0);
    if (e.ty.err != nullptr && !e.ty.err->isUnit()) {
      // 错误类型的那个变体的编号来自推断层，和枚举构造器同一处来源。
      const auto &layout = layoutOf(e.ty.err->enumName);
      const auto tag = layout.tags.find("DivideByZero");
      if (tag == layout.tags.end()) bug("BigIntError.DivideByZero has no variant tag");
      llvm::Value *payload = llvm::Constant::getNullValue(llvmType(*e.ty.err));
      payload = builder_.CreateInsertValue(payload, llvm::ConstantInt::get(i64_, tag->second), 0);
      failure = builder_.CreateInsertValue(failure, coerceSlot(payload, *e.ty.err, *e.ty.err), 2);
    }
    builder_.CreateBr(doneBlock);
    builder_.SetInsertPoint(doneBlock);
    auto *phi = builder_.CreatePHI(llvmType(e.ty), 2, "bigint.div.result");
    phi->addIncoming(ok, okBlock);
    phi->addIncoming(failure, errBlock);
    return phi;
  }

  /* ---------- FloatArray ---------- */

  if (name == "floatarray_new") {
    return call("thesis_floatarray_new", ptr_, {i64_, doubleTy_}, {argument(0), argument(1)}, "floatarray.new");
  }
  if (name == "floatarray_from_list") {
    return call("thesis_floatarray_from_list", ptr_, {ptr_}, {argument(0)}, "floatarray.from.list");
  }
  if (name == "floatarray_to_list") {
    // 元素类型是 `Float`，所以用 `Float` 的列表堆类型（发射器按元素类型分配）。
    auto *heap = llvm::ConstantInt::get(i32_, listHeapType(Ty(Ty::Float)));
    auto *stride = llvm::ConstantExpr::getSizeOf(doubleTy_);
    return call("thesis_floatarray_to_list_typed", ptr_, {ptr_, i32_, i64_},
                {argument(0), heap, stride}, "floatarray.to.list");
  }
  if (name == "floatarray_get") {
    // `Option<Float>`：`{ i8 present, double }`。
    auto *out = createEntryAlloca(doubleTy_, "floatarray.get.out");
    builder_.CreateStore(llvm::ConstantFP::get(doubleTy_, 0.0), out);
    auto *ok = call("thesis_floatarray_get", i64_, {ptr_, i64_, ptr_},
                    {argument(0), argument(1), out}, "floatarray.get");
    llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
    result = builder_.CreateInsertValue(
        result, builder_.CreateZExt(builder_.CreateICmpNE(ok, llvm::ConstantInt::get(i64_, 0)), i8_), 0);
    return builder_.CreateInsertValue(result, builder_.CreateLoad(doubleTy_, out), 1);
  }
  if (name == "floatarray_set") {
    // 和 `list_set` 完全是同一条路：运行期的 `_take` 原语**消费**调用方那一份
    // 引用（唯一就原地改并返回同一个指针，共享就拷贝 + 释放）。所以这里必须用
    // `takeUpdateSource` 把所有权移进调用，并 `noteReleaseEffect()` —— 否则
    // 发射器还会再释放一次，活对象计数降到 0 以下，`thesis_drain` 报
    // 「unbalanced memory statistics」。这个 bug 在 while 循环里累加地改数组时
    // 第一次就会踩到，而单独的 example 看不出来。
    auto source = emitValue(e.argAt(0));
    auto *owned = takeUpdateSource(e, source);
    auto *updated = call("thesis_floatarray_set_take", ptr_, {ptr_, i64_, doubleTy_},
                         {owned, argument(1), argument(2)}, "floatarray.set");
    noteReleaseEffect();
    return updated;
  }
  if (name == "floatarray_slice") {
    return call("thesis_floatarray_slice", ptr_, {ptr_, i64_, i64_},
                {argument(0), argument(1), argument(2)}, "floatarray.slice");
  }
  if (name == "floatarray_sum") return call("thesis_floatarray_sum", doubleTy_, {ptr_}, {argument(0)}, "floatarray.sum");
  if (name == "floatarray_mean") return call("thesis_floatarray_mean", doubleTy_, {ptr_}, {argument(0)}, "floatarray.mean");
  if (name == "floatarray_bytes_view") {
    return call("thesis_floatarray_bytes_view", ptr_, {ptr_}, {argument(0)}, "floatarray.bytes");
  }

  bug("unknown numeric builtin " + name);
}

}  // namespace thesis::emit_detail
