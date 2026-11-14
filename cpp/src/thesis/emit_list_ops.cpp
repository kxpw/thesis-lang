// ROADMAP 2.5：列表与映射的发射。
//
// 这里的两个「thunk」值得单独说明，因为它们是本文件存在的理由：
//
//   * `list_has` 要知道两个 `T` 相不相等。语言的相等规则只有一条（1.2 的结构
//     相等），所以这里不新写一套比较，而是生成一个把两个元素**地址**解成值、
//     再调那个类型自己的相等函数的薄壳。
//   * `list_sort_by` 要在运行期调一个闭包取键。闭包是 `{ 代码, 环境 }` 两个
//     机器字，只有编译器知道怎么按 `T` 的 ABI 把元素摆进去 —— 所以薄壳由
//     这里生成，排序算法留在运行期。

#include "thesis/emit_internal.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {
namespace {

/// 键类型必须是全序的三种之一：`Int` / `Float` / `Text`。
/// 0 = Int、1 = Float、2 = Text，其余返回 -1。
int sortKindOf(const Ty &t) {
  if (t.kind == Ty::Int) return 0;
  if (t.kind == Ty::Float) return 1;
  if (t.kind == Ty::Text || t.kind == Ty::Path) return 2;
  return -1;
}

}  // namespace

llvm::Value *Emitter::emitListOp(const Expr &e, const std::string &name) {
  // 元素类型：`map_keys` / `map_values` 的入参是 Map，元素类型只在**结果**上；
  // 其余函数的入参是 List，结果和它同元素类型（`list_has` 的结果是 Bool，
  // 反而没有元素类型）。所以这两条各取一处，别的都从入参取。
  const bool projection = name == "map_keys" || name == "map_values";
  const Ty &source = projection ? e.ty : e.argAt(0).ty;
  const Ty element = source.element ? *source.element : Ty(Ty::Unit);
  llvm::Type *elementTy = element.isUnit() ? i8_ : llvmType(element);
  auto *elementSize = llvm::ConstantExpr::getSizeOf(elementTy);
  auto *heap = llvm::ConstantInt::get(i32_, listHeapType(element));
  auto valueArg = [&](size_t i) { return emitArgument(e.argAt(i)).ir; };

  if (name == "list_slice") {
    return builder_.CreateCall(
        runtimeFn("thesis_list_slice",
                  llvm::FunctionType::get(ptr_, {ptr_, i64_, i64_, i32_, i64_}, false)),
        {valueArg(0), valueArg(1), valueArg(2), heap, elementSize}, "list.slice");
  }
  if (name == "list_concat") {
    return builder_.CreateCall(
        runtimeFn("thesis_list_concat",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, i32_, i64_}, false)),
        {valueArg(0), valueArg(1), heap, elementSize}, "list.concat");
  }
  if (name == "list_reverse") {
    return builder_.CreateCall(
        runtimeFn("thesis_list_reverse",
                  llvm::FunctionType::get(ptr_, {ptr_, i32_, i64_}, false)),
        {valueArg(0), heap, elementSize}, "list.reverse");
  }
  if (name == "list_sort") {
    const int kind = sortKindOf(element);
    return builder_.CreateCall(
        runtimeFn("thesis_list_sort",
                  llvm::FunctionType::get(ptr_, {ptr_, i64_, i32_, i64_}, false)),
        {valueArg(0), llvm::ConstantInt::get(i64_, kind), heap, elementSize}, "list.sort");
  }
  if (name == "list_has") {
    // 薄壳：`int64_t (const void* a, const void* b)` —— 两个元素地址。
    auto *savedBlock = builder_.GetInsertBlock();
    const auto savedPoint = builder_.GetInsertPoint();
    auto *thunk = llvm::Function::Create(
        llvm::FunctionType::get(i64_, {ptr_, ptr_}, false), llvm::GlobalValue::InternalLinkage,
        nextLabel("list.has.equal"), mod_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", thunk));
    auto argument = thunk->arg_begin();
    llvm::Value *leftAddress = &*argument++;
    llvm::Value *rightAddress = &*argument;
    llvm::Value *left = builder_.CreateLoad(elementTy, leftAddress, "list.has.left");
    llvm::Value *right = builder_.CreateLoad(elementTy, rightAddress, "list.has.right");
    llvm::Value *same = llvm::ConstantInt::getTrue(ctx_);
    if (!element.isUnit()) same = builder_.CreateCall(equalityFor(element), {left, right});
    builder_.CreateRet(builder_.CreateZExt(same, i64_));
    builder_.SetInsertPoint(savedBlock, savedPoint);
    // 运行期要的是**元素地址**：把值落到栈槽再递地址（借用，不动所有权）。
    EmitValue value = emitArgument(e.argAt(1));
    auto *valueSlot = createEntryAlloca(elementTy, "list.has.value");
    builder_.CreateStore(value.ir, valueSlot);
    // 运行期给 i64（1 = 存在），语言里是 Bool（i1）。
    auto *found = builder_.CreateCall(
        runtimeFn("thesis_list_has",
                  llvm::FunctionType::get(i64_, {ptr_, ptr_, i64_, ptr_}, false)),
        {valueArg(0), valueSlot, elementSize, thunk}, "list.has");
    return builder_.CreateTrunc(found, i1_, "list.has?");
  }
  if (name == "list_sort_by") {
    // `key: Fn<T> -> K`。闭包的类型在 `e.argAt(1).ty` 上：`args[0]` 是 T，`ret[0]` 是 K。
    const Ty &keyTy = e.argAt(1).ty;
    const Ty key = keyTy.ret ? *keyTy.ret : Ty(Ty::Int);
    const int kind = sortKindOf(key);
    auto *savedBlock = builder_.GetInsertBlock();
    const auto savedPoint = builder_.GetInsertPoint();
    llvm::Type *keyTyLLVM = key.isUnit() ? i8_ : llvmType(key);
    // `int32_t (const void* a, const void* b, void* context)`。
    auto *thunk = llvm::Function::Create(
        llvm::FunctionType::get(i32_, {ptr_, ptr_, ptr_}, false),
        llvm::GlobalValue::InternalLinkage, nextLabel("list.sort.cmp"), mod_);
    builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", thunk));
    auto argument = thunk->arg_begin();
    llvm::Value *leftAddress = &*argument++;
    llvm::Value *rightAddress = &*argument++;
    llvm::Value *context = &*argument;
    // 闭包按值躺在 context 指的那块内存里：`{ 代码, 环境 }`。
    llvm::Value *code = builder_.CreateLoad(ptr_, context, "key.code");
    llvm::Value *env = builder_.CreateLoad(ptr_, builder_.CreateConstGEP1_64(i8_, context, 8),
                                           "key.env");
    auto callKey = [&](llvm::Value *address, const char *label) {
      llvm::Value *value = builder_.CreateLoad(elementTy, address, label);
      // 闭包的调用约定是 `code(环境, 实参…)` —— 环境在**第一个**位置
      // （见 emit_calls.cpp 里作用域闭包那一段）。
      return builder_.CreateCall(llvm::FunctionType::get(keyTyLLVM, {ptr_, elementTy}, false),
                                 code, {env, value}, label);
    };
    llvm::Value *leftKey = callKey(leftAddress, "key.left");
    llvm::Value *rightKey = callKey(rightAddress, "key.right");
    llvm::Value *order = nullptr;
    if (kind == 0) {
      order = builder_.CreateSelect(builder_.CreateICmpSLT(leftKey, rightKey),
                                    llvm::ConstantInt::get(i32_, -1),
                                    builder_.CreateSelect(builder_.CreateICmpSGT(leftKey, rightKey),
                                                          llvm::ConstantInt::get(i32_, 1),
                                                          llvm::ConstantInt::get(i32_, 0)));
    } else if (kind == 1) {
      order = builder_.CreateSelect(builder_.CreateFCmpOLT(leftKey, rightKey),
                                    llvm::ConstantInt::get(i32_, -1),
                                    builder_.CreateSelect(builder_.CreateFCmpOGT(leftKey, rightKey),
                                                          llvm::ConstantInt::get(i32_, 1),
                                                          llvm::ConstantInt::get(i32_, 0)));
    } else {
      llvm::Value *compared = builder_.CreateCall(
          runtimeFn("thesis_text_compare", llvm::FunctionType::get(i64_, {ptr_, ptr_}, false)),
          {leftKey, rightKey}, "key.cmp");
      order = builder_.CreateTrunc(compared, i32_);
    }
    // 键可能是拥有的 `Text`：比较完要放掉，否则每比较一次漏一份。
    if (needsRc(key)) {
      for (llvm::Value *produced : {leftKey, rightKey}) {
        auto *slot = createEntryAlloca(keyTyLLVM, "key.drop");
        builder_.CreateStore(produced, slot);
        builder_.CreateCall(valueOwnershipFor(key, false), {slot});
      }
    }
    builder_.CreateRet(order);
    builder_.SetInsertPoint(savedBlock, savedPoint);
    // 上下文是闭包本身：把它放到栈上，运行期只读它。
    EmitValue closure = emitArgument(e.argAt(1));
    auto *contextSlot = createEntryAlloca(llvmType(keyTy), "list.sort.context");
    builder_.CreateStore(closure.ir, contextSlot);
    return builder_.CreateCall(
        runtimeFn("thesis_list_sort_by",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_, i32_, i64_}, false)),
        {valueArg(0), thunk, contextSlot, heap, elementSize}, "list.sort.by");
  }
  if (name == "map_keys" || name == "map_values") {
    // 结果的元素类型是键或值，堆类型与元素大小都按它算。
    return builder_.CreateCall(
        runtimeFn(name == "map_keys" ? "thesis_map_keys" : "thesis_map_values",
                  llvm::FunctionType::get(ptr_, {ptr_, i32_, i64_}, false)),
        {valueArg(0), heap, elementSize}, name == "map_keys" ? "map.keys" : "map.values");
  }
  bug("没有实现的列表内建 " + name);
}

}  // namespace thesis::emit_detail
