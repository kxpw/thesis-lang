// 4.5「标准库第二层」的发射：子进程（`Process`）与时钟（`Clock`）。
//
// 为什么单开一个文件：这两个内建各自要组装一个 `Result<…, 具名枚举>`，
// 而 `emit_calls.cpp` 已经是一个几百行的分派函数；把 PHI 拼装摊在那里，
// 下次给 `ProcessOutput` 加一个字段就要在一堆不相关的分支里找位置。
// 分派（一条 `if`）留在 `emit_calls.cpp`，组装留在本文件。
//
// 两条共同的约定（和 `emitFsResult` 一致）：
//   - 运行期只回报「一个持有引用的值或 null」+ 一个原因码；
//   - `Result` 与枚举的**布局归发射器**，运行期不碰编译器内部表示。
#include "thesis/emit_internal.h"

#include <string>
#include <vector>

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"

#include "thesis/error.h"

namespace thesis::emit_detail {

/// `run_process(proc: Process, command: Text) -> Result<ProcessOutput, ProcessError>`。
///
/// 运行期给三样东西：退出码、stdout、stderr（都是**持有一份引用**的 `Text`），
/// 外加一个原因码。失败支的负载是**命令行本身**（ROADMAP §10 第 9 条：
/// 错误要带上是哪一层出的错），所以 `command` 那一份引用在两条支路上都归我们。
llvm::Value *Emitter::emitProcessResult(const Expr &e) {
  llvm::Value *proc = emitArgument(e.argAt(0)).ir;
  llvm::Value *command = take(emitArgument(e.argAt(1)));

  // 出口参数走入口块的 alloca：和 `emitFsResult` 的 `fs.err` 同一个理由——
  // 它们是运行期回填的，不能用 SSA 值。
  auto *codeSlot = createEntryAlloca(i64_, "proc.code");
  auto *outSlot = createEntryAlloca(ptr_, "proc.stdout");
  auto *errSlot = createEntryAlloca(ptr_, "proc.stderr");
  auto *reasonSlot = createEntryAlloca(i64_, "proc.reason");
  builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), codeSlot);
  builder_.CreateStore(llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_)),
                       outSlot);
  builder_.CreateStore(llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_)),
                       errSlot);
  // -1 = 成功，和 `capability.h` 那套管道的约定一致（0 是合法的原因码 `Denied`）。
  builder_.CreateStore(llvm::ConstantInt::get(i64_, -1), reasonSlot);

  llvm::Value *ran = builder_.CreateCall(
      runtimeFn("thesis_process_run_raw",
                llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_, ptr_, ptr_, ptr_}, false)),
      {proc, command, codeSlot, outSlot, errSlot, reasonSlot}, "proc.ran");

  const Ty &resultTy = e.ty;
  llvm::StructType *st = resultStruct(resultTy);
  const EnumLayout &outLayout = layoutOf("ProcessOutput");
  const EnumLayout &errLayout = layoutOf("ProcessError");
  const std::vector<unsigned> &outLanes = outLayout.indices.at("ProcessOutput");
  const auto outTag = outLayout.tags.at("ProcessOutput");
  const unsigned commandLane = errLayout.indices.at("Denied").front();

  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *okBlock = llvm::BasicBlock::Create(ctx_, "proc.ok", fn);
  auto *errBlock = llvm::BasicBlock::Create(ctx_, "proc.err", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "proc.done", fn);
  builder_.CreateCondBr(
      builder_.CreateICmpNE(ran, llvm::ConstantInt::get(i64_, 0), "proc.spawned?"), okBlock,
      errBlock);

  // 成功支：`Ok(ProcessOutput(command, code, stdout, stderr))`。
  // 三个负载各自持有一份引用（运行期给的），直接装进去，不再 retain。
  builder_.SetInsertPoint(okBlock);
  llvm::Value *payload = llvm::Constant::getNullValue(slotType("ProcessOutput"));
  payload = builder_.CreateInsertValue(payload, llvm::ConstantInt::get(i64_, outTag), 0,
                                       "out.tag");
  payload = builder_.CreateInsertValue(payload, command, outLanes.at(0), "out.command");
  payload = builder_.CreateInsertValue(payload, builder_.CreateLoad(i64_, codeSlot, "out.code"),
                                       outLanes.at(1), "out.code.value");
  payload = builder_.CreateInsertValue(payload, builder_.CreateLoad(ptr_, outSlot, "out.text"),
                                       outLanes.at(2), "out.stdout");
  payload = builder_.CreateInsertValue(payload, builder_.CreateLoad(ptr_, errSlot, "out.err"),
                                       outLanes.at(3), "out.stderr");
  llvm::Value *output = llvm::Constant::getNullValue(outLayout.type);
  output = builder_.CreateInsertValue(output, llvm::ConstantInt::get(i64_, outTag), 0,
                                      "output.tag");
  output = builder_.CreateInsertValue(output, payload, 1, "output.payload");
  llvm::Value *ok = llvm::Constant::getNullValue(st);
  ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0, "ok.tag");
  ok = builder_.CreateInsertValue(ok, output, 1, "ok.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *okEnd = builder_.GetInsertBlock();

  // 失败支：`Err(ProcessError.变体(command))`。原因码 → 变体名，
  // **永不假设枚举编号**（编号来自推断层，见 `emit_types.cpp` 的 `collectEnums`）。
  builder_.SetInsertPoint(errBlock);
  llvm::Value *reason = builder_.CreateLoad(i64_, reasonSlot, "proc.reason.read");
  llvm::Value *tag = llvm::ConstantInt::get(i64_, errLayout.tags.at("Denied"));
  tag = builder_.CreateSelect(builder_.CreateICmpEQ(reason, llvm::ConstantInt::get(i64_, 1)),
                              llvm::ConstantInt::get(i64_, errLayout.tags.at("SpawnFailed")), tag,
                              "err.spawn");
  tag = builder_.CreateSelect(builder_.CreateICmpEQ(reason, llvm::ConstantInt::get(i64_, 2)),
                              llvm::ConstantInt::get(i64_, errLayout.tags.at("InvalidOutput")),
                              tag, "err.output");
  llvm::Value *slot = llvm::Constant::getNullValue(slotType("ProcessError"));
  slot = builder_.CreateInsertValue(slot, tag, 0, "err.slot.tag");
  slot = builder_.CreateInsertValue(slot, command, commandLane, "err.slot.command");
  llvm::Value *variant = llvm::Constant::getNullValue(errLayout.type);
  variant = builder_.CreateInsertValue(variant, tag, 0, "err.variant.tag");
  variant = builder_.CreateInsertValue(variant, slot, 1, "err.variant.payload");
  llvm::Value *err = llvm::Constant::getNullValue(st);
  err = builder_.CreateInsertValue(err, llvm::ConstantInt::get(i8_, 0), 0, "err.tag");
  err = builder_.CreateInsertValue(err, variant, 2, "err.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *errEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(st, 2, "proc.result");
  phi->addIncoming(ok, okEnd);
  phi->addIncoming(err, errEnd);
  return ownedResult(phi, resultTy);
}

/// `fake_process()` / `fake_process_result(proc, command, code, stdout, stderr)`。
///
/// 和 `fake_fs_file` 同一个形状：预置数据只影响**输入**这一侧，句柄本身还是那个
/// 非 null 的哨兵——「假」的全部含义就是「不等于 null」。
llvm::Value *Emitter::emitFakeProcess(const Expr &e, const std::string &name) {
  if (name == "fake_process")
    return builder_.CreateCall(
        runtimeFn("thesis_fake_process_new", llvm::FunctionType::get(ptr_, {}, false)), {},
        "fake.process");
  llvm::Value *proc = emitArgument(e.argAt(0)).ir;
  llvm::Value *command = emitArgument(e.argAt(1)).ir;
  llvm::Value *code = emitArgument(e.argAt(2)).ir;
  llvm::Value *out = emitArgument(e.argAt(3)).ir;
  llvm::Value *err = emitArgument(e.argAt(4)).ir;
  return builder_.CreateCall(
      runtimeFn("thesis_fake_process_put",
                llvm::FunctionType::get(ptr_, {ptr_, ptr_, i64_, ptr_, ptr_}, false)),
      {proc, command, code, out, err}, "fake.process.result");
}

}  // namespace thesis::emit_detail
