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
  // 下面这些内建的**容器实参都是只读的**：算法从头到尾只读入参，返回值是新对象。
  // 所以用 `emitValue` 读（与 `len` / `list_get` 一致），不走 `emitArgument` 的
  // 「交给被调方一份引用」——那会给每次调用额外配上一次 retain、一次 release
  // 和一次 drain，而运行期根本没有保管它。
  auto valueArg = [&](size_t i) { return emitValue(e.argAt(i)).ir; };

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
    // 标量/字符串元素：直接在这条表达式里展开扫描循环。运行期的
    // `thesis_list_has` 是「逐元素一次**间接**调用 thunk」，间接调用把每一次比较
    // 都挡在编译器之外（看不见元素类型、看不见相等实现，也就没法把比较内联成
    // 一条 `cmp`）。元素类型在编译期是已知的，所以把循环发在这里，比较就是
    // 直接的 `icmp` / 一次 `thesis_text_equal` 直接调用。
    // 参数**只读**：扫描只读集合与待查值，两者都不交给运行期保管，所以不必
    // 像普通实参那样 retain（那会给出一个运行期从不释放的「假所有」），下一
    // 句又要 release + drain。在 `list_has` 被放在循环里时，这一对账是每次
    // 查找两次跨模块调用 —— 比对本身还贵。`list_get` 对容器也是这么读的。
    EmitValue scanned = emitValue(e.argAt(0));
    EmitValue value = emitValue(e.argAt(1));
    const bool inlineSafe = element.isUnit() || element.kind == Ty::Int ||
                            element.kind == Ty::Bool || element.kind == Ty::Float ||
                            element.kind == Ty::Text || element.kind == Ty::Path ||
                            element.kind == Ty::Bytes;
    if (inlineSafe) {
      auto *fn = builder_.GetInsertBlock()->getParent();
      auto *head = builder_.GetInsertBlock();  // 循环入口的 PHI 边从这个块来
      // 元素是 Unit 时「有没有」就等于「空不空」。
      auto *count = element.isUnit() ? llvm::ConstantInt::get(i64_, 0) : listCount(scanned.ir);
      auto *loop = llvm::BasicBlock::Create(ctx_, "has.loop", fn);
      auto *body = llvm::BasicBlock::Create(ctx_, "has.item", fn);
      auto *next = llvm::BasicBlock::Create(ctx_, "has.next", fn);
      auto *miss = llvm::BasicBlock::Create(ctx_, "has.miss", fn);
      auto *hit = llvm::BasicBlock::Create(ctx_, "has.hit", fn);
      auto *found = llvm::BasicBlock::Create(ctx_, "has.done", fn);
      builder_.CreateBr(loop);
      builder_.SetInsertPoint(loop);
      auto *index = builder_.CreatePHI(i64_, 2, "has.index");
      index->addIncoming(llvm::ConstantInt::get(i64_, 0), head);
      builder_.CreateCondBr(builder_.CreateICmpULT(index, count), body, miss);
      builder_.SetInsertPoint(body);
      if (element.isUnit()) {
        builder_.CreateBr(hit);
      } else {
        llvm::Value *same = nullptr;
        llvm::Value *item = builder_.CreateLoad(elementTy, listAt(scanned.ir, elementTy, index));
        if (element.kind == Ty::Int || element.kind == Ty::Bool) {
          same = builder_.CreateICmpEQ(item, value.ir);
        } else if (element.kind == Ty::Float) {
          same = builder_.CreateFCmpOEQ(item, value.ir);
        } else {
          auto *equal = runtimeFn(element.kind == Ty::Bytes ? "thesis_bytes_equal"
                                                            : "thesis_text_equal",
                                  llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
          same = builder_.CreateICmpNE(builder_.CreateCall(equal, {item, value.ir}),
                                       llvm::ConstantInt::get(i64_, 0));
        }
        builder_.CreateCondBr(same, hit, next);
      }
      builder_.SetInsertPoint(next);
      auto *incremented = builder_.CreateAdd(index, llvm::ConstantInt::get(i64_, 1));
      builder_.CreateBr(loop);
      index->addIncoming(incremented, next);
      builder_.SetInsertPoint(hit);
      builder_.CreateBr(found);
      builder_.SetInsertPoint(miss);
      builder_.CreateBr(found);
      builder_.SetInsertPoint(found);
      auto *result = builder_.CreatePHI(i1_, 2, "list.has?");
      result->addIncoming(llvm::ConstantInt::getTrue(ctx_), hit);
      result->addIncoming(llvm::ConstantInt::getFalse(ctx_), miss);
      return result;
    }
    // 结构相等（嵌套集合、枚举、结构体）：回落到 thunk，因为运行期必须能调到
    // 那个类型自己的相等函数，而这里只有它的地址。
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
    auto *valueSlot = createEntryAlloca(elementTy, "list.has.value");
    builder_.CreateStore(value.ir, valueSlot);
    // 运行期给 i64（1 = 存在），语言里是 Bool（i1）。
    auto *found = builder_.CreateCall(
        runtimeFn("thesis_list_has",
                  llvm::FunctionType::get(i64_, {ptr_, ptr_, i64_, ptr_}, false)),
        {scanned.ir, valueSlot, elementSize, thunk}, "list.has");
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
    if (kind == 0 || kind == 1) {
      // 装饰-排序-去装饰：键是 Int / Float（无可计数的子引用、8 字节），
      // 所以先把每个元素的键算一遍存起来，排序只比 8 字节整数，排完按下标
      // 重排元素。原实现把闭包调用塞在**比较器**里，N log N 次比较就要调
      // 2·N log N 次闭包；这里只调 N 次。
      // `void (const void* a, void* context, int64_t* out)`。
      auto *thunk = llvm::Function::Create(
          llvm::FunctionType::get(voidTy_, {ptr_, ptr_, ptr_}, false),
          llvm::GlobalValue::InternalLinkage, nextLabel("list.sort.key"), mod_);
      builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", thunk));
      auto argument = thunk->arg_begin();
      llvm::Value *address = &*argument++;   // 元素地址
      llvm::Value *context = &*argument++;   // 闭包
      llvm::Value *out = &*argument;         // 键写到哪
      llvm::Value *code = builder_.CreateLoad(ptr_, context, "key.code");
      llvm::Value *env = builder_.CreateLoad(ptr_, builder_.CreateConstGEP1_64(i8_, context, 8),
                                             "key.env");
      llvm::Value *value = builder_.CreateLoad(elementTy, address, "key.item");
      llvm::Value *produced = builder_.CreateCall(
          llvm::FunctionType::get(keyTyLLVM, {ptr_, elementTy}, false), code, {env, value},
          "key.value");
      builder_.CreateStore(produced, out);
      builder_.CreateRetVoid();
      builder_.SetInsertPoint(savedBlock, savedPoint);
      EmitValue closure = emitArgument(e.argAt(1));  // 闭包带环境，按普通实参处理
      auto *contextSlot = createEntryAlloca(llvmType(keyTy), "list.sort.context");
      builder_.CreateStore(closure.ir, contextSlot);
      return builder_.CreateCall(
          runtimeFn("thesis_list_sort_by_key",
                    llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_, i64_, i32_, i64_}, false)),
          {valueArg(0), thunk, contextSlot, llvm::ConstantInt::get(i64_, kind), heap, elementSize},
          "list.sort.by");
    }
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
    // 上下文是闭包本身：把它放到栈上，运行期只读它。闭包的环境可能有引用计数，
    // 所以这一条按普通实参交出（不并进上面的 `valueArg`）。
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
