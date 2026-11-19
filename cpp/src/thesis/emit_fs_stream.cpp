// 流式文件 I/O 的发射：文件句柄（`FileReader` / `FileWriter`）的打开/读块/
// 读行/写块/关闭，以及三个文件系统变更与 `fs_stat`。
//
// 为什么单开一个文件：和 `emit_net.cpp` 同一个理由 —— 这里要拼装
// `Result<…, IoError>`（`fs_read_line` 还要再套一层 `Option`）的 PHI，而
// `emit_calls.cpp` 已经是一个几百行的分派函数。分派（几条 `if`）留在
// `emit_calls.cpp`，组装留在本文件。
//
// 两条共同的约定（和 `emitFsResult` / `emitNetBuiltin` 一致）：
//   - 运行期只回报「一个负载（指针或整数）」+ 一个原因码（-1 = 成功）；
//   - `Result`、`Option` 与 `IoError` 的**布局归发射器**，运行期不碰编译器内部表示。
//
// 资源句柄（`FileReader` / `FileWriter`）在 ABI 上是 `ptr`，**不参与引用计数**：
// 它由 `fs_close` 显式释放（幂等），所以这里既不 retain 也不 release。
#include "thesis/emit_internal.h"

#include <string>

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"

#include "thesis/error.h"

namespace thesis::emit_detail {

namespace {

/// `IoError` 的四个变体里，带路径的三个（`Other` 带 message）。
/// 原因码 → 变体名：**永不假设枚举编号**，只按名字查 `layout.tags`。
llvm::Value *ioErrorTag(llvm::IRBuilder<> &builder, const EnumLayout &layout,
                        llvm::Type *i64, llvm::Value *code, const char *prefix) {
  llvm::Value *tag = llvm::ConstantInt::get(i64, layout.tags.at("Other"));
  tag = builder.CreateSelect(
      builder.CreateICmpEQ(code, llvm::ConstantInt::get(i64, 2)),
      llvm::ConstantInt::get(i64, layout.tags.at("Invalid")), tag,
      std::string(prefix) + ".invalid");
  tag = builder.CreateSelect(
      builder.CreateICmpEQ(code, llvm::ConstantInt::get(i64, 1)),
      llvm::ConstantInt::get(i64, layout.tags.at("Denied")), tag, std::string(prefix) + ".denied");
  tag = builder.CreateSelect(
      builder.CreateICmpEQ(code, llvm::ConstantInt::get(i64, 0)),
      llvm::ConstantInt::get(i64, layout.tags.at("NotFound")), tag,
      std::string(prefix) + ".tag");
  return tag;
}

}  // namespace

llvm::Value *Emitter::emitFsStream(const Expr &e, const std::string &name) {
  if (name == "fs_close") {
    // `fs_close(fs, handle) -> Unit`：幂等，对不认识的句柄是空操作。
    // 和 `net_close` 同一条规则：关闭失败不为不会改变决策的失败开错误支。
    llvm::Value *fs = emitArgument(e.argAt(0)).ir;
    llvm::Value *handle = emitArgument(e.argAt(1)).ir;
    builder_.CreateCall(
        runtimeFn("thesis_fs_close_raw", llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false)),
        {fs, handle});
    return nullptr;
  }

  llvm::Value *fs = emitArgument(e.argAt(0)).ir;
  // 出口参数走入口块的 alloca：和 `emitFsResult` 的 `fs.err` 同一个理由 ——
  // 它们是运行期回填的，不能用 SSA 值。-1 = 成功。
  auto *errSlot = createEntryAlloca(i64_, "fs.err");
  builder_.CreateStore(llvm::ConstantInt::get(i64_, -1), errSlot);

  // 失败支要用哪个路径写进 `IoError.变体(path)`。
  //   - 路径类内建：路径实参本身（`take` 之后所有权随错误走）；
  //   - 句柄类内建：句柄里记着的路径（失败支才调用 `thesis_fs_handle_path`，
  //     成功支不为错误值多分配一份 Text）。
  llvm::Value *path = nullptr;       // 已经 `take` 的路径值（Text，可空）
  bool pathTaken = false;
  llvm::Value *handle = nullptr;     // 句柄类内建：从它反查路径
  llvm::Value *extraText = nullptr;  // `fs_rename` 的 from：成功/失败都要释放
  bool extraTaken = false;
  llvm::Value *bytes = nullptr;  // `fs_write_bytes` 的负载：调用后被释放
  bool bytesTaken = false;

  llvm::Value *payload = nullptr;  // 成功支的负载（ptr 或 i64）
  bool byCode = false;             // 成败看原因码（没有指针负载的写类）
  bool statMode = false;
  bool lineMode = false;
  llvm::AllocaInst *statSizeSlot = nullptr;
  llvm::AllocaInst *statDirSlot = nullptr;
  llvm::AllocaInst *eofSlot = nullptr;

  if (name == "fs_open_read" || name == "fs_open_write" || name == "fs_open_append") {
    path = take(emitArgument(e.argAt(1)));
    pathTaken = true;
    const int64_t mode = name == "fs_open_read" ? 0 : (name == "fs_open_write" ? 1 : 2);
    payload = builder_.CreateCall(
        runtimeFn("thesis_fs_open_raw",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, i64_, ptr_}, false)),
        {fs, path, llvm::ConstantInt::get(i64_, mode), errSlot},
        name == "fs_open_read" ? "fs.reader" : "fs.writer");
  } else if (name == "fs_read_chunk") {
    handle = emitArgument(e.argAt(1)).ir;
    llvm::Value *limit = emitArgument(e.argAt(2)).ir;
    payload = builder_.CreateCall(
        runtimeFn("thesis_fs_read_chunk_raw",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, i64_, ptr_}, false)),
        {fs, handle, limit, errSlot}, "fs.chunk");
  } else if (name == "fs_read_line") {
    // EOF 是一个**正常**结果（`Ok(None)`），所以成败不能看负载是否为 null，
    // 只能看原因码；`eof` 出口参数决定 `Option` 的标签。
    handle = emitArgument(e.argAt(1)).ir;
    eofSlot = createEntryAlloca(i64_, "fs.eof");
    builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), eofSlot);
    payload = builder_.CreateCall(
        runtimeFn("thesis_fs_read_line_raw",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_, ptr_}, false)),
        {fs, handle, errSlot, eofSlot}, "fs.line");
    lineMode = true;
  } else if (name == "fs_write_bytes") {
    handle = emitArgument(e.argAt(1)).ir;
    bytes = take(emitArgument(e.argAt(2)));
    bytesTaken = true;
    llvm::Value *code = builder_.CreateCall(
        runtimeFn("thesis_fs_write_bytes_raw",
                  llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_}, false)),
        {fs, handle, bytes}, "fs.wrote");
    builder_.CreateStore(code, errSlot);
    byCode = true;
  } else if (name == "fs_remove" || name == "fs_mkdir") {
    path = take(emitArgument(e.argAt(1)));
    pathTaken = true;
    llvm::Value *code = builder_.CreateCall(
        runtimeFn(name == "fs_remove" ? "thesis_fs_remove_raw" : "thesis_fs_mkdir_raw",
                  llvm::FunctionType::get(i64_, {ptr_, ptr_}, false)),
        {fs, path}, "fs.code");
    builder_.CreateStore(code, errSlot);
    byCode = true;
  } else if (name == "fs_rename") {
    // 错误值只有一个路径位置：用**目标**路径（操作失败时读者最需要知道
    // 「想写到哪」）。源路径在两条支路上都要释放。
    extraText = take(emitArgument(e.argAt(1)));
    extraTaken = true;
    path = take(emitArgument(e.argAt(2)));
    pathTaken = true;
    llvm::Value *code = builder_.CreateCall(
        runtimeFn("thesis_fs_rename_raw",
                  llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_}, false)),
        {fs, extraText, path}, "fs.code");
    builder_.CreateStore(code, errSlot);
    byCode = true;
  } else if (name == "fs_stat") {
    path = take(emitArgument(e.argAt(1)));
    pathTaken = true;
    statSizeSlot = createEntryAlloca(i64_, "fs.stat.size");
    statDirSlot = createEntryAlloca(i64_, "fs.stat.dir");
    builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), statSizeSlot);
    builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), statDirSlot);
    payload = builder_.CreateCall(
        runtimeFn("thesis_fs_stat_raw",
                  llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_, ptr_, ptr_}, false)),
        {fs, path, statSizeSlot, statDirSlot, errSlot}, "fs.stat");
    statMode = true;
  } else {
    bug("未知的流式文件内建 " + name);
  }

  const Ty &resultTy = e.ty;
  llvm::StructType *st = resultStruct(resultTy);
  const auto &errorName = resultTy.err->enumName;
  const EnumLayout &layout = layoutOf(errorName);
  const unsigned pathLane = layout.indices.at("NotFound").front();

  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *okBlock = llvm::BasicBlock::Create(ctx_, "fs.ok", fn);
  auto *errBlock = llvm::BasicBlock::Create(ctx_, "fs.err", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "fs.done", fn);
  // 指针负载看 null；写类 / 变更类 / 读行看原因码；`fs_stat` 看「成功返回 1」。
  llvm::Value *success = nullptr;
  if (byCode || lineMode) {
    success = builder_.CreateICmpEQ(builder_.CreateLoad(i64_, errSlot, "fs.code.read"),
                                    llvm::ConstantInt::get(i64_, -1), "fs.ok?");
  } else if (statMode) {
    success = builder_.CreateICmpNE(payload, llvm::ConstantInt::get(i64_, 0), "fs.stat.ok?");
  } else {
    success = builder_.CreateIsNull(payload, "fs.missing?");
    success = builder_.CreateNot(success, "fs.ok?");
  }
  builder_.CreateCondBr(success, okBlock, errBlock);

  // 对支：`Ok(负载)`。读类的负载已经是一份带引用的值，直接装进去，不再 retain。
  builder_.SetInsertPoint(okBlock);
  llvm::Value *ok = llvm::Constant::getNullValue(st);
  ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0, "ok.tag");
  if (statMode) {
    // `FileStat { size, is_dir }`：两个出口参数在 ok 块里读，装进单变体枚举。
    const auto &statName = resultTy.ok->enumName;
    const EnumLayout &statLayout = layoutOf(statName);
    const std::vector<unsigned> &lanes = statLayout.indices.at("FileStat");
    const auto tag = statLayout.tags.at("FileStat");
    llvm::Value *statSlot = llvm::Constant::getNullValue(slotType(statName));
    statSlot = builder_.CreateInsertValue(statSlot, llvm::ConstantInt::get(i64_, tag), 0,
                                          "stat.slot.tag");
    statSlot = builder_.CreateInsertValue(statSlot,
                                          builder_.CreateLoad(i64_, statSizeSlot, "fs.stat.size"),
                                          lanes.at(0), "stat.slot.size");
    llvm::Value *isDir = builder_.CreateICmpNE(
        builder_.CreateLoad(i64_, statDirSlot, "fs.stat.dir"), llvm::ConstantInt::get(i64_, 0),
        "fs.stat.is_dir");
    statSlot = builder_.CreateInsertValue(statSlot, isDir, lanes.at(1), "stat.slot.dir");
    llvm::Value *stat = llvm::Constant::getNullValue(statLayout.type);
    stat = builder_.CreateInsertValue(stat, llvm::ConstantInt::get(i64_, tag), 0, "stat.tag");
    stat = builder_.CreateInsertValue(stat, statSlot, 1, "stat.slot");
    ok = builder_.CreateInsertValue(ok, stat, 1, "ok.value");
  } else if (lineMode) {
    // `Option<Text>`：EOF 时标签 0、负载留 null（和 `read_line` 的 None 一致）；
    // 否则标签 1、负载是运行期给的 Text（已持有一份引用）。
    llvm::StructType *optTy = llvm::cast<llvm::StructType>(st->getElementType(1));
    llvm::Value *eof = builder_.CreateICmpNE(builder_.CreateLoad(i64_, eofSlot, "fs.line.eof"),
                                             llvm::ConstantInt::get(i64_, 0), "fs.line.at_eof?");
    llvm::Value *opt = llvm::Constant::getNullValue(optTy);
    opt = builder_.CreateInsertValue(
        opt,
        builder_.CreateSelect(eof, llvm::ConstantInt::get(i8_, 0), llvm::ConstantInt::get(i8_, 1),
                              "fs.line.tag"),
        0, "fs.line.opt.tag");
    opt = builder_.CreateInsertValue(opt, payload, 1, "fs.line.opt.text");
    ok = builder_.CreateInsertValue(ok, opt, 1, "ok.value");
  } else if (!byCode) {
    ok = builder_.CreateInsertValue(ok, payload, 1, "ok.value");
  }
  if (pathTaken) dropValue(path, Ty(Ty::Text));
  if (extraTaken) dropValue(extraText, Ty(Ty::Text));
  if (bytesTaken) dropValue(bytes, Ty(Ty::Bytes));
  builder_.CreateBr(done);
  llvm::BasicBlock *okEnd = builder_.GetInsertBlock();

  // 错支：`Err(IoError.变体(path))`。
  builder_.SetInsertPoint(errBlock);
  llvm::Value *code = builder_.CreateLoad(i64_, errSlot, "fs.err.code");
  llvm::Value *tag = ioErrorTag(builder_, layout, i64_, code, "err");
  llvm::Value *errorPath = path;
  if (!pathTaken) {
    // 句柄类：错误值要用句柄里记着的路径。这是一份**持有一份引用**的新 Text。
    errorPath = builder_.CreateCall(
        runtimeFn("thesis_fs_handle_path", llvm::FunctionType::get(ptr_, {ptr_}, false)),
        {handle}, "fs.err.path");
  }
  llvm::Value *slot = llvm::Constant::getNullValue(slotType(errorName));
  slot = builder_.CreateInsertValue(slot, tag, 0, "err.slot.tag");
  slot = builder_.CreateInsertValue(slot, errorPath, pathLane, "err.slot.path");
  llvm::Value *io = llvm::Constant::getNullValue(layout.type);
  io = builder_.CreateInsertValue(io, tag, 0, "err.io.tag");
  io = builder_.CreateInsertValue(io, slot, 1, "err.io.slot");
  llvm::Value *err = llvm::Constant::getNullValue(st);
  err = builder_.CreateInsertValue(err, llvm::ConstantInt::get(i8_, 0), 0, "err.tag");
  err = builder_.CreateInsertValue(err, io, 2, "err.value");
  if (extraTaken) dropValue(extraText, Ty(Ty::Text));
  if (bytesTaken) dropValue(bytes, Ty(Ty::Bytes));
  builder_.CreateBr(done);
  llvm::BasicBlock *errEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(st, 2, "fs.result");
  phi->addIncoming(ok, okEnd);
  phi->addIncoming(err, errEnd);
  return ownedResult(phi, resultTy);
}

}  // namespace thesis::emit_detail
