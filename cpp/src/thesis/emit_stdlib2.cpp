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
  // 名字从结果类型来：导入模块里的它们是 `$m0$ProcessOutput` / `$m0$ProcessError`。
  const std::string outName =
      resultTy.ok != nullptr ? resultTy.ok->enumName : std::string("ProcessOutput");
  const std::string errName =
      resultTy.err != nullptr ? resultTy.err->enumName : std::string("ProcessError");
  const EnumLayout &outLayout = layoutOf(outName);
  const EnumLayout &errLayout = layoutOf(errName);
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
  llvm::Value *payload = llvm::Constant::getNullValue(slotType(outName));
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
  llvm::Value *slot = llvm::Constant::getNullValue(slotType(errName));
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

/// 装一个**单字段**变体：`{ i64 编号, 负载槽 }`。`format_time` 的两支失败各带一个
/// 不同类型的字段（`Int` / `Text`），槽的构造完全一样、只有编号与车道不同，
/// 所以归一处 —— 写两遍就是给自己两次让它们漂移的机会。
llvm::Value *Emitter::variantFor(const std::string &enumName, const std::string &variant,
                                 llvm::Value *value, unsigned lane) {
  const EnumLayout &layout = layoutOf(enumName);
  const auto tag = llvm::ConstantInt::get(i64_, layout.tags.at(variant));
  llvm::Value *slot = llvm::Constant::getNullValue(slotType(enumName));
  slot = builder_.CreateInsertValue(slot, tag, 0, "variant.tag");
  slot = builder_.CreateInsertValue(slot, value, lane, "variant.field");
  llvm::Value *out = llvm::Constant::getNullValue(layout.type);
  out = builder_.CreateInsertValue(out, tag, 0, "variant.outer.tag");
  return builder_.CreateInsertValue(out, slot, 1, "variant.payload");
}

/// 时钟的四个内建里除 `format_time` 之外的那三个（外加 `fake_clock`）。
///
/// 三个都是「一次调用、一个标量」：秒、毫秒、睡一觉。向下取整的除法
/// （1970 年之前要把 -1 ns 算成第 -1 秒）留在运行期算，IR 里不手搓。
llvm::Value *Emitter::emitClockBuiltin(const Expr &e, const std::string &name) {
  if (name == "fake_clock") {
    // `fake_clock(起始秒)`：4.5 之前它走的是「假能力 = 哨兵 1」那个通用分支，
    // 4.5 起它要**装住起点**（虚拟时钟），所以必须真的分配一个句柄。
    // 真假仍然只看「是不是 null」，这一点没变。
    llvm::Value *start = emitArgument(e.argAt(0)).ir;
    return builder_.CreateCall(
        runtimeFn("thesis_fake_clock_new", llvm::FunctionType::get(ptr_, {i64_}, false)), {start},
        "fake.clock");
  }
  if (name == "sleep_seconds") {
    // 返回**睡醒之后的读数**（不是 Unit）：见 runtime/clock.h 的那段理由——
    // 这门语言没有「语句位置上的 Unit 调用」，返回 Unit 会把它变成只能收尾。
    llvm::Value *clock = emitArgument(e.argAt(0)).ir;
    llvm::Value *seconds = emitArgument(e.argAt(1)).ir;
    return builder_.CreateCall(
        runtimeFn("thesis_clock_sleep_seconds",
                  llvm::FunctionType::get(i64_, {ptr_, i64_}, false)),
        {clock, seconds}, "clock.slept");
  }
  llvm::Value *clock = emitArgument(e.argAt(0)).ir;
  const char *entry =
      name == "now_seconds" ? "thesis_clock_now_seconds" : "thesis_clock_now_millis";
  return builder_.CreateCall(
      runtimeFn(entry, llvm::FunctionType::get(i64_, {ptr_}, false)), {clock}, "clock.now");
}

/// `format_time(clock, epoch_seconds, format) -> Result<Text, TimeError>`。
///
/// 失败有两支，负载类型不同（`Int` / `Text`），所以槽要在两条支路上分别装：
/// 运行期给一个原因码，这里按码分流到两个基本块，各自装自己的负载。
/// 格式串那一份引用只在 `InvalidFormat` 支被用掉，另外两条路径都要释放。
llvm::Value *Emitter::emitClockFormat(const Expr &e) {
  llvm::Value *clock = emitArgument(e.argAt(0)).ir;
  llvm::Value *seconds = emitArgument(e.argAt(1)).ir;
  llvm::Value *pattern = take(emitArgument(e.argAt(2)));
  // 第四个别是**可选**的时区偏移（东正西负）；不给就是 0 = 沿用默认规则。
  llvm::Value *offset = e.argCount() > 3
                            ? emitArgument(e.argAt(3)).ir
                            : llvm::ConstantInt::get(i64_, 0);

  auto *reasonSlot = createEntryAlloca(i64_, "time.reason");
  builder_.CreateStore(llvm::ConstantInt::get(i64_, -1), reasonSlot);
  llvm::Value *payload = builder_.CreateCall(
      runtimeFn("thesis_clock_format_raw",
                llvm::FunctionType::get(ptr_, {ptr_, i64_, ptr_, i64_, ptr_}, false)),
      {clock, seconds, pattern, offset, reasonSlot}, "time.text");

  const Ty &resultTy = e.ty;
  llvm::StructType *st = resultStruct(resultTy);
  const std::string errName =
      resultTy.err != nullptr ? resultTy.err->enumName : std::string("TimeError");
  const EnumLayout &layout = layoutOf(errName);
  const unsigned instantLane = layout.indices.at("InvalidInstant").front();
  const unsigned formatLane = layout.indices.at("InvalidFormat").front();

  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *okBlock = llvm::BasicBlock::Create(ctx_, "time.ok", fn);
  auto *errBlock = llvm::BasicBlock::Create(ctx_, "time.err", fn);
  auto *formatBlock = llvm::BasicBlock::Create(ctx_, "time.format", fn);
  auto *instantBlock = llvm::BasicBlock::Create(ctx_, "time.instant", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "time.done", fn);
  builder_.CreateCondBr(builder_.CreateIsNull(payload, "time.failed?"), errBlock, okBlock);

  // 成功支：`Ok(Text)`。负载持有一份引用，直接装进去。
  builder_.SetInsertPoint(okBlock);
  llvm::Value *ok = llvm::Constant::getNullValue(st);
  ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0, "ok.tag");
  ok = builder_.CreateInsertValue(ok, payload, 1, "ok.value");
  dropValue(pattern, Ty(Ty::Text));
  builder_.CreateBr(done);
  llvm::BasicBlock *okEnd = builder_.GetInsertBlock();

  // 失败支：原因码 1 = InvalidFormat，其余（0 = InvalidInstant）归另一支。
  builder_.SetInsertPoint(errBlock);
  llvm::Value *reason = builder_.CreateLoad(i64_, reasonSlot, "time.reason.read");
  builder_.CreateCondBr(
      builder_.CreateICmpEQ(reason, llvm::ConstantInt::get(i64_, 1), "time.is-format"),
      formatBlock, instantBlock);

  builder_.SetInsertPoint(formatBlock);
  llvm::Value *formatVariant = variantFor(errName, "InvalidFormat", pattern, formatLane);
  llvm::Value *formatErr = llvm::Constant::getNullValue(st);
  formatErr = builder_.CreateInsertValue(formatErr, llvm::ConstantInt::get(i8_, 0), 0, "err.tag");
  formatErr = builder_.CreateInsertValue(formatErr, formatVariant, 2, "err.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *formatEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(instantBlock);
  llvm::Value *instantVariant = variantFor(errName, "InvalidInstant", seconds, instantLane);
  llvm::Value *instantErr = llvm::Constant::getNullValue(st);
  instantErr =
      builder_.CreateInsertValue(instantErr, llvm::ConstantInt::get(i8_, 0), 0, "err.tag");
  instantErr = builder_.CreateInsertValue(instantErr, instantVariant, 2, "err.value");
  dropValue(pattern, Ty(Ty::Text));  // 这一支用不上格式串
  builder_.CreateBr(done);
  llvm::BasicBlock *instantEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(st, 3, "time.result");
  phi->addIncoming(ok, okEnd);
  phi->addIncoming(formatErr, formatEnd);
  phi->addIncoming(instantErr, instantEnd);
  return ownedResult(phi, resultTy);
}

}  // namespace thesis::emit_detail
