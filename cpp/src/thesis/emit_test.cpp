// Example result printing, test driver and C entry point.
#include "thesis/emit_internal.h"
#include "thesis/generics.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/APInt.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"

#include "thesis/collections.h"
#include "thesis/error.h"

namespace thesis::emit_detail {

/* ==================================================================== */
/* 测试驱动                                                            */
/* ==================================================================== */

void Emitter::emitTestScalar(llvm::Value *payload, const Ty &inner, const char *what) {
  // example 的结果里「一个值」怎么打印。Option、Result、列表互相嵌套时都走这里。
  llvm::Function *print = mod_.getFunction("printf");
  if (inner.kind == Ty::Option) emitOptionValue(payload, inner);
  else if (inner.kind == Ty::Result) emitResultValue(payload, inner);
  else if (inner.kind == Ty::List) emitListTestValue(payload, inner, "", false);
  else if (inner.kind == Ty::Unit) builder_.CreateCall(print, {rawStringConstant("()")});
  else if (inner.kind == Ty::Text || inner.kind == Ty::Path)
    builder_.CreateCall(print, {rawStringConstant("\"%s\""), textData(payload)});
  else if (inner.kind == Ty::Float)
    builder_.CreateCall(print, {rawStringConstant("%.17g"), payload});
  else if (inner.kind == Ty::Bool)
    builder_.CreateCall(print, {rawStringConstant("%s"), builder_.CreateSelect(payload, rawStringConstant("true"), rawStringConstant("false"))});
  else if (inner.kind == Ty::Int || inner.kind == Ty::Variant || inner.kind == Ty::Payload)
    builder_.CreateCall(print, {rawStringConstant("%lld"), coerceSlot(payload, inner, Ty(Ty::Int))});
  // ROADMAP 7.4：三个数值类型。`printf` 打不出它们（`Decimal` 是结构体、
  // `BigInt` / `FloatArray` 是托管指针），所以统一**先变成 Text 再打** ——
  // 和 `Text` 那一支同一个格式串。
  //
  // 这一条只服务 `println`。example 的结果打印走的是 `valuePrinterFor`
  // （`emit_format.cpp`），那里三个类型都已经接好。
  else if (inner.kind == Ty::Decimal || inner.kind == Ty::BigInt || inner.kind == Ty::FloatArray) {
    llvm::Value *text;
    if (inner.kind == Ty::Decimal) {
      // **走指针**：16 字节结构体的 MSVC ABI 和 LLVM 的默认约定对不上
      // （见 emit_expr.cpp 的说明）。
      auto *local = createEntryAlloca(decimalTy_, "numeric.print");
      builder_.CreateStore(payload, local);
      text = builder_.CreateCall(runtimeFn("thesis_text_from_decimal",
          llvm::FunctionType::get(ptr_, {ptr_}, false)), {local}, "decimal.print.text");
    } else if (inner.kind == Ty::BigInt) {
      text = builder_.CreateCall(runtimeFn("thesis_text_from_bigint",
          llvm::FunctionType::get(ptr_, {ptr_}, false)), {payload}, "bigint.print.text");
    } else {
      // `FloatArray` 没有 `text_from_*`：它不是一个数，而是一段。加一个
      // 运行期原语把结构形式（`floatarray[1, 2.5]`）变成 `Text`，格式和
      // example 的打印完全一致（同一个 `thesis_format_floatarray`）。
      text = builder_.CreateCall(runtimeFn("thesis_text_from_floatarray",
          llvm::FunctionType::get(ptr_, {ptr_}, false)), {payload}, "floatarray.print.text");
    }
    builder_.CreateCall(print, {rawStringConstant("%s"), textData(text)});
    // 这个 Text 是本函数造的，没人接管，用完就放 —— 否则 `println` 一次漏一个对象。
    builder_.CreateCall(mod_.getFunction("thesis_release"), {text});
  }
  else throw ThesisError(std::string("不支持打印 ") + what + " " + inner.displayName())
      .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file).at(currentLine_, 1)
      .withHint("example 的结果只能打印 Int / Bool / Text / Float / Unit 以及它们组成的 Option / Result / List");
}

void Emitter::emitResultValue(llvm::Value *value, const Ty &type) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *print = mod_.getFunction("printf");
  llvm::BasicBlock *ok = llvm::BasicBlock::Create(ctx_, nextLabel("result.ok"), fn);
  llvm::BasicBlock *err = llvm::BasicBlock::Create(ctx_, nextLabel("result.err"), fn);
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("result.print.end"), fn);
  llvm::Value *tag = builder_.CreateExtractValue(value, 0);
  builder_.CreateCondBr(builder_.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), ok, err);
  builder_.SetInsertPoint(ok);
  builder_.CreateCall(print, {rawStringConstant("Ok(")});
  emitTestScalar(builder_.CreateExtractValue(value, 1), *type.ok, "Result 的负载");
  builder_.CreateCall(print, {rawStringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(err);
  builder_.CreateCall(print, {rawStringConstant("Err(")});
  emitTestScalar(builder_.CreateExtractValue(value, 2), *type.err, "Result 的负载");
  builder_.CreateCall(print, {rawStringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(end);
}

void Emitter::emitOptionValue(llvm::Value *value, const Ty &type) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *print = mod_.getFunction("printf");
  llvm::BasicBlock *some = llvm::BasicBlock::Create(ctx_, nextLabel("option.some"), fn);
  llvm::BasicBlock *none = llvm::BasicBlock::Create(ctx_, nextLabel("option.none"), fn);
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("option.print.end"), fn);
  llvm::Value *tag = builder_.CreateExtractValue(value, 0);
  builder_.CreateCondBr(builder_.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), some, none);
  builder_.SetInsertPoint(none);
  builder_.CreateCall(print, {rawStringConstant("None")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(some);
  builder_.CreateCall(print, {rawStringConstant("Some(")});
  llvm::Value *payload = builder_.CreateExtractValue(value, 1);
  emitTestScalar(payload, *type.element, "Option 的负载");
  builder_.CreateCall(print, {rawStringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(end);
}

void Emitter::emitListTestValue(llvm::Value *list, const Ty &listTy,
                                  const std::string &prefix, bool newline) {
  const Ty elem = (listTy.element && !listTy.elementUnknown) ? *listTy.element : Ty(Ty::Int);
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *printfFn = mod_.getFunction("printf");
  builder_.CreateCall(printfFn, {rawStringConstant(prefix + "[")});
  llvm::Value *count = listCount(list);
  llvm::Value *data = listData(list);
  llvm::Value *i = createEntryAlloca(i64_, "list.print.i");
  builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), i);
  llvm::BasicBlock *cond = llvm::BasicBlock::Create(ctx_, nextLabel("list.print.cond"), fn);
  llvm::BasicBlock *body = llvm::BasicBlock::Create(ctx_, nextLabel("list.print.body"), fn);
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("list.print.end"), fn);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(cond);
  llvm::Value *iv = builder_.CreateLoad(i64_, i, "list.print.index");
  builder_.CreateCondBr(builder_.CreateICmpULT(iv, count), body, end);
  builder_.SetInsertPoint(body);
  llvm::Value *at = builder_.CreateGEP(llvmType(elem), data, iv, "list.print.at");
  llvm::Value *v = builder_.CreateLoad(llvmType(elem), at, "list.print.value");
  llvm::Value *sep = builder_.CreateSelect(builder_.CreateICmpEQ(iv, llvm::ConstantInt::get(i64_, 0)),
                                           rawStringConstant(""), rawStringConstant(", "));
  builder_.CreateCall(printfFn, {rawStringConstant("%s"), sep});
  if (elem.kind == Ty::Option) {
    emitOptionValue(v, elem);
  } else if (elem.kind == Ty::List) {
    emitListTestValue(v, elem, "", false);
  } else if (elem.kind == Ty::Text || elem.kind == Ty::Path) {
    builder_.CreateCall(printfFn, {rawStringConstant("\"%s\""), textData(v)});
  } else if (elem.kind == Ty::Float) {
    builder_.CreateCall(printfFn, {rawStringConstant("%.17g"), v});
  } else if (elem.kind == Ty::Bool) {
    builder_.CreateCall(printfFn, {rawStringConstant("%s"), builder_.CreateSelect(v, rawStringConstant("true"), rawStringConstant("false"))});
  } else if (elem.kind == Ty::Int || elem.kind == Ty::Variant || elem.kind == Ty::Payload) {
    llvm::Value *n = v;
    if (elem.kind == Ty::Variant || elem.kind == Ty::Payload) n = builder_.CreateExtractValue(v, 0);
    builder_.CreateCall(printfFn, {rawStringConstant("%lld"), n});
  } else {
    throw ThesisError("不支持打印 List 元素 " + elem.displayName())
        .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file).at(currentLine_, 1)
        .withHint("List 的元素只能是 Int / Bool / Text / Float / Unit 以及它们的 Option / Result 组合");
  }
  builder_.CreateStore(builder_.CreateAdd(iv, llvm::ConstantInt::get(i64_, 1)), i);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(end);
  builder_.CreateCall(printfFn, {rawStringConstant(newline ? "]\n" : "]")});
}

void Emitter::emitTestDriver(const std::vector<ExampleSpec> &examples, const std::string &path) {
  auto *driver = llvm::Function::Create(llvm::FunctionType::get(voidTy_, {}, false),
      llvm::GlobalValue::InternalLinkage, "__thesis_test", mod_);
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", driver));
  beginLifetime();
  auto *writer = builder_.CreateCall(mod_.getFunction(leakCheck_ ? "thesis_test_open_leak" : "thesis_test_open"),
      {rawStringConstant(path), llvm::ConstantInt::get(i64_, examples.size())});
  auto *only = builder_.CreateCall(mod_.getFunction("thesis_test_only"), {});
  for (size_t i = 0; i < examples.size(); ++i) {
    // 只跑某个 example 时（陷阱后逐例重跑），其余 example 整段跳过。
    auto *run = llvm::BasicBlock::Create(ctx_, "example.run", driver);
    auto *next = llvm::BasicBlock::Create(ctx_, "example.next", driver);
    auto *anyAll = builder_.CreateICmpSLT(only, llvm::ConstantInt::get(i64_, 0));
    auto *match = builder_.CreateICmpEQ(only, llvm::ConstantInt::get(i64_, static_cast<long long>(i)));
    builder_.CreateCondBr(builder_.CreateOr(anyAll, match), run, next);
    builder_.SetInsertPoint(run);
    llvm::Value *beforeObjects = nullptr, *beforeBytes = nullptr;
    if (leakCheck_) { builder_.CreateCall(mod_.getFunction("thesis_drain"), {});
      beforeObjects = builder_.CreateCall(mod_.getFunction("thesis_live_objects"), {});
      beforeBytes = builder_.CreateCall(mod_.getFunction("thesis_live_bytes"), {}); }
    beginLifetime();
    const auto &example = examples[i];
    if (!example.call || !example.expected || !example.call->hasTy || !example.expected->hasTy)
      bug("example missing concrete types");
    const Ty &type = example.call->ty; auto *storage = type.isUnit() ? i8_ : llvmType(type);
    auto *actualSlot = createEntryAlloca(storage, "example.actual");
    auto *expectedSlot = createEntryAlloca(storage, "example.expected");
    registerOwnedSlot(actualSlot, type); registerOwnedSlot(expectedSlot, type);
    beginLifetime(true); auto actual = emitValue(*example.call);
    if (type.isUnit()) builder_.CreateStore(llvm::ConstantInt::get(i8_, 0), actualSlot);
    else storeOwned(actualSlot, type, actual);
    endLifetime();
    beginLifetime(true); auto expected = emitValue(*example.expected);
    if (type.isUnit()) builder_.CreateStore(llvm::ConstantInt::get(i8_, 0), expectedSlot);
    else storeOwned(expectedSlot, type, expected);
    endLifetime();
    llvm::Value *same = llvm::ConstantInt::getTrue(ctx_);
    if (!type.isUnit()) same = builder_.CreateCall(equalityFor(type),
        {builder_.CreateLoad(storage, actualSlot), builder_.CreateLoad(storage, expectedSlot)});
    builder_.CreateCall(mod_.getFunction("thesis_test_record"),
        {writer, llvm::ConstantInt::get(i64_, i), builder_.CreateZExt(same, i64_),
         valueDescriptor(type), actualSlot, expectedSlot});
    endLifetime();
    if (leakCheck_) {
      builder_.CreateCall(mod_.getFunction("thesis_drain"), {});
      auto *afterObjects = builder_.CreateCall(mod_.getFunction("thesis_live_objects"), {});
      auto *afterBytes = builder_.CreateCall(mod_.getFunction("thesis_live_bytes"), {});
      builder_.CreateCall(mod_.getFunction("thesis_test_leaks"), {writer, llvm::ConstantInt::get(i64_, i),
          beforeObjects, afterObjects, beforeBytes, afterBytes});
    }
    builder_.CreateBr(next);
    builder_.SetInsertPoint(next);
  }
  builder_.CreateCall(mod_.getFunction("thesis_test_close"), {writer});
  endLifetime(); builder_.CreateRetVoid();
}

void Emitter::emitCFunctions() {
  // 6.8：一个程序只有一个 `main`。非入口包的目标文件里不能有它，否则链接器
  // 会报重复符号；入口包的定义照旧。
  if (package_ != nullptr && !package_->entry) return;
  if (mod_.getFunction("main")) return;
  // 入口的 C 形状是 `i32 @main(i32 argc, ptr argv)`（ROADMAP 2.2）。
  //
  // 为什么必须是这个签名，而不是 `__argc` / 宿主 API 反查命令行：它是 C 标准里
  // 唯一跨平台正确的取参办法（specs/entry-design.md §3）。代价只有两处测试性的
  // 路径要跟着改（jit.cpp 的 `int()` 约定、unit.cpp 的一条断言）。
  auto *main = llvm::Function::Create(llvm::FunctionType::get(i32_, {i32_, ptr_}, false),
      llvm::GlobalValue::ExternalLinkage, "main", mod_);
  llvm::Value *argc = main->getArg(0);
  argc->setName("argc");
  llvm::Value *argv = main->getArg(1);
  argv->setName("argv");
  llvm::IRBuilderBase::InsertPointGuard insertion(builder_);
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", main));
  if (llvm::Function *stackInit = mod_.getFunction("thesis_stack_init")) {
    auto *marker = builder_.CreateAlloca(i8_, nullptr, "stack.marker");
    builder_.CreateCall(stackInit, {marker});
  }
  // 4.1 验收③：程序里有 `extern fn` 时安装外部调用的崩溃处理器。没有 FFI 的程序
  // 不装 —— 运行期行为一个字节不变。
  if (!externalFns_.empty()) {
    builder_.CreateCall(
        runtimeFn("thesis_ffi_guard_install", llvm::FunctionType::get(voidTy_, {}, false)), {});
  }
  auto *target = mod_.getFunction("__thesis_test");
  std::string entry = program_.entryFunction.empty() ? "main" : program_.entryFunction;
  // `__thesis_test` 是运行器自己造的无参包装，它**不是** entry：给它递能力实参
  // 会让 IR 校验报「参数个数不对」。只有真的落在 entry 上才递。
  bool targetIsEntry = false;
  if (!target) {
    auto found = fns_.find(entry);
    if (found != fns_.end()) { target = found->second; targetIsEntry = true; }
  }
  const size_t declaration = functionIndex(entry);
  if (target) {
    // 实参**按类型**交付，不按位置（specs/entry-design.md §2）：
    //   - 能力形参 → `null`。null 就是真的 OS 能力（specs/capability-design.md §4），
    //     而且每个能力的实参都是同一个值，所以形参顺序怎么排都对。
    //   - `List<Text>` 形参 → 真的命令行参数（不含 argv[0]，程序名不是这个程序的输入）。
    //   - 别的类型到不了这里：checker 的 T0463 已经拒了。发射层仍然兜底给 null，
    //     因为「后端崩掉」比「给出一个能看的诊断」差得多——这里至少要留下能跑的 IR。
    std::vector<llvm::Value *> args;
    if (targetIsEntry && declaration < program_.decls.size() &&
        program_.decls[declaration].kind == Decl::Fn) {
      // 形参类型用推断层已经算好的那一份（`typed_.fnParams`），和 `emitFunction`
      // 同一个来源；`resolveTypeRef` 只是它缺席时的兜底。
      const auto resolved = typed_.fnParams.find(declaration);
      const auto &params = program_.decls[declaration].fn.params;
      for (size_t i = 0; i < params.size(); ++i) {
        const bool known = resolved != typed_.fnParams.end() && i < resolved->second.size();
        const Ty type = known ? resolved->second[i] : resolveTypeRef(params[i].ty);
        if (type.kind == Ty::List && type.element && !type.elementUnknown &&
            isText(*type.element)) {
          // 运行期原语按需声明（和 emit_calls.cpp 里 `thesis_text_lines` 同一套办法）：
          // 不用 args 的程序 emit 出来的字节因此一个都不变。
          args.push_back(builder_.CreateCall(
              runtimeFn("thesis_args_list",
                        llvm::FunctionType::get(ptr_, {i32_, i32_, ptr_}, false)),
              {llvm::ConstantInt::get(i32_, listHeapType(Ty(Ty::Text))), argc, argv},
              "args"));
        } else {
          // 能力形参 → `null`（`null` 就是真的 OS 能力，specs/capability-design.md §4）。
          // 别的类型到不了这里：checker 的 T0463 已经拒了。但 T0463 是**类型检查**
          // 层的规则，`finish()` 的其它调用方（fuzz、`emit` 的早退路径）未必跑过它，
          // 所以这里按**形参自己的 LLVM 类型**给零值，而不是硬写 `ptr null`——
          // 否则一个漏网的 `Int` 形参会让 IR 校验报「参数类型不符」，把用户
          // 引向一个根本不存在的后端 bug。
          auto *paramType = target->getFunctionType()->getParamType(i);
          args.push_back(llvm::Constant::getNullValue(paramType));
        }
      }
    }
    auto *result = builder_.CreateCall(target, args);
    // 返回值：只有 entry 的返回值决定退出码。`__thesis_test` 作目标时（`thesis test`）
    // 一律 0——例子过没过由报告文件说，不由退出码说（specs/entry-design.md §2）。
    const auto found = typed_.fnRet.find(declaration);
    const Ty ret = found == typed_.fnRet.end() ? Ty(Ty::Unit) : found->second;
    if (targetIsEntry && ret.kind == Ty::Result && !ret.resultPartial && ret.ok && ret.err) {
      // `Result` 是 `{ i8 tag, ok, err }`，tag 1 = Ok、0 = Err（emit_types.cpp 的
      // `resultStruct`）。先落到栈槽：下面要取 `err` 那一支的**地址**交给运行期。
      auto *slot = createEntryAlloca(llvmType(ret), "main.result");
      builder_.CreateStore(result, slot);
      llvm::Value *tag = builder_.CreateExtractValue(result, 0);
      auto *okBlock = llvm::BasicBlock::Create(ctx_, "main.ok", main);
      auto *errBlock = llvm::BasicBlock::Create(ctx_, "main.err", main);
      builder_.CreateCondBr(builder_.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)),
                            okBlock, errBlock);
      builder_.SetInsertPoint(errBlock);
      // 渲染到 stderr 复用运行期的值打印器，不在这里重写一套（设计稿 §4）。
      // `valueDescriptor` 在类型不可比较时把 `print` 置空，运行期容忍 null 并写一行
      // 兼容提示，所以这里**无条件**调一次：少一条编译期分支，也就少一处漏掉的情形。
      builder_.CreateCall(
          runtimeFn("thesis_print_value_stderr",
                    llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false)),
          {valueDescriptor(*ret.err), builder_.CreateStructGEP(llvmType(ret), slot, 2)});
      // 未处理的 `Err` 也要有调用链（ROADMAP 6.5）：错误值那一行是 1.12 的
      // 「消息」，这里补上「调用」——顺序和陷阱一致（消息、位置、调用）。
      // 位置由错误值渲染不到的地方补齐：链上每一帧都带文件:行。
      builder_.CreateCall(mod_.getFunction("thesis_err_chain_print"), {});
      // 打印只**借用**这个值；所有权仍归这里，所以先释放再返回（和下面 Ok 一支同一个顺序）。
      if (needsRc(ret)) {
        dropValue(result, ret);
        builder_.CreateCall(mod_.getFunction("thesis_drain"), {});
      }
      builder_.CreateRet(llvm::ConstantInt::get(i32_, 1));
      builder_.SetInsertPoint(okBlock);
    }
    if (!target->getReturnType()->isVoidTy()) {
      if (found != typed_.fnRet.end() && needsRc(found->second)) {
        dropValue(result, found->second); builder_.CreateCall(mod_.getFunction("thesis_drain"), {});
      }
    }
  }
  builder_.CreateRet(llvm::ConstantInt::get(i32_, 0));
}

}  // namespace thesis::emit_detail
