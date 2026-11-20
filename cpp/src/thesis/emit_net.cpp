// ROADMAP 6.2「网络能力 Net」的发射：阻塞 TCP + 最小 HTTP/1.1 服务端所依赖的
// 七个 `net_*` 内建与四个假 `Net` 构造器。设计见 specs/net-design.md §2 / §4。
//
// 为什么单开一个文件：和 `emit_stdlib2.cpp` 同一个理由 —— 这里要拼装
// `Result<…, NetError>` 的 PHI，而 `emit_calls.cpp` 已经是一个几百行的分派函数。
// 分派（一条 `if`）留在 `emit_calls.cpp`，组装留在本文件。
//
// 两条共同的约定（和 `emitFsResult` / `emitProcessResult` 一致）：
//   - 运行期只回报「一个负载（指针或整数）」+ 一个原因码；
//   - `Result` 与 `NetError` 的**布局归发射器**，运行期不碰编译器内部表示。
//
// 资源句柄（`Listener` / `Connection`）在 ABI 上是 `ptr`，**不参与引用计数**：
// 它由 `net_close` 显式释放（幂等），所以这里既不 retain 也不 release。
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

/// `NetError` 的十个变体，顺序必须与 `runtime/net.h` 的原因码一致（设计稿 §3）。
const char *const kNetErrorNames[] = {"BindFailed", "ConnectFailed", "ResolveFailed",
                                      "AcceptFailed", "SendFailed", "RecvFailed",
                                      "Closed",   "InvalidHandle", "PermissionDenied",
                                      "Cancelled"};

}  // namespace

llvm::Value *Emitter::emitNetBuiltin(const Expr &e, const std::string &name) {
  if (name == "net_close") {
    // `net_close(net, handle) -> Unit`：幂等，对已关闭的句柄是空操作。
    // 不返回 `Result` 的理由和 `fs_exists` 同源：关闭失败只发生在操作系统层面，
    // 那时进程也快结束了（设计稿 §2）。
    llvm::Value *net = emitArgument(e.argAt(0)).ir;
    llvm::Value *handle = emitArgument(e.argAt(1)).ir;
    builder_.CreateCall(
        runtimeFn("thesis_net_close_raw",
                  llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false)),
        {net, handle});
    return nullptr;
  }

  llvm::Value *net = emitArgument(e.argAt(0)).ir;
  // 出口参数走入口块的 alloca：和 `emitFsResult` 的 `fs.err` 同一个理由 ——
  // 它们是运行期回填的，不能用 SSA 值。-1 = 成功。
  auto *errSlot = createEntryAlloca(i64_, "net.err");
  builder_.CreateStore(llvm::ConstantInt::get(i64_, -1), errSlot);

  // 每个函数的实参形状不同，但「调用运行期 → 一个负载 + 原因码」是一样的。
  // 负载是 `ptr`（Listener / Connection / Bytes）或 `i64`（端口 / 字节数）。
  llvm::Value *payload = nullptr;
  if (name == "net_listen" || name == "net_connect") {
    llvm::Value *host = emitArgument(e.argAt(1)).ir;
    llvm::Value *port = emitArgument(e.argAt(2)).ir;
    payload = builder_.CreateCall(
        runtimeFn(name == "net_listen" ? "thesis_net_listen_raw" : "thesis_net_connect_raw",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, i64_, ptr_}, false)),
        {net, host, port, errSlot}, name == "net_listen" ? "net.listener" : "net.connection");
  } else if (name == "net_local_port" || name == "net_accept") {
    llvm::Value *handle = emitArgument(e.argAt(1)).ir;
    if (name == "net_local_port") {
      payload = builder_.CreateCall(
          runtimeFn("thesis_net_local_port_raw",
                    llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_}, false)),
          {net, handle, errSlot}, "net.port");
    } else {
      payload = builder_.CreateCall(
          runtimeFn("thesis_net_accept_raw",
                    llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_}, false)),
          {net, handle, errSlot}, "net.connection");
    }
  } else if (name == "net_send") {
    llvm::Value *handle = emitArgument(e.argAt(1)).ir;
    llvm::Value *bytes = emitArgument(e.argAt(2)).ir;
    payload = builder_.CreateCall(
        runtimeFn("thesis_net_send_raw",
                  llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_, ptr_}, false)),
        {net, handle, bytes, errSlot}, "net.sent");
  } else {
    // `net_recv`：负载是 `Bytes`；EOF 是 `Ok(b"")`，不是错误（设计稿 §2.1）。
    llvm::Value *handle = emitArgument(e.argAt(1)).ir;
    llvm::Value *limit = emitArgument(e.argAt(2)).ir;
    payload = builder_.CreateCall(
        runtimeFn("thesis_net_recv_raw",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, i64_, ptr_}, false)),
        {net, handle, limit, errSlot}, "net.bytes");
  }

  if (name == "net_listen" || name == "net_connect" || name == "net_accept")
    registerNetworkResource(e, payload);

  const Ty &resultTy = e.ty;
  llvm::StructType *st = resultStruct(resultTy);
  const std::string errName = resultTy.err != nullptr ? resultTy.err->enumName : std::string("NetError");
  const EnumLayout &errLayout = layoutOf(errName);

  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *okBlock = llvm::BasicBlock::Create(ctx_, "net.ok", fn);
  auto *errBlock = llvm::BasicBlock::Create(ctx_, "net.err", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "net.done", fn);
  llvm::Value *resultCode = builder_.CreateLoad(i64_, errSlot, "net.code");
  builder_.CreateCondBr(
      builder_.CreateICmpEQ(resultCode, llvm::ConstantInt::get(i64_, -1)), okBlock, errBlock);

  // 对支：`Ok(负载)`。句柄与 `Bytes` 都不归发射器所有（前者由 net_close 释放，
  // 后者是运行期给的持有一份引用的值），直接装进去。
  builder_.SetInsertPoint(okBlock);
  llvm::Value *ok = llvm::Constant::getNullValue(st);
  ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0, "ok.tag");
  ok = builder_.CreateInsertValue(ok, payload, 1, "ok.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *okEnd = builder_.GetInsertBlock();

  // 错支：`Err(NetError.变体)`。十个变体都不带字段，槽里只有编号。
  // 原因码 → 变体编号：**永不假设枚举编号**（编号来自推断层，见
  // `emit_types.cpp` 的 `collectEnums`），只按名字查 `layout.tags`。
  // 默认 BindFailed（0），其余九个按名字覆盖；链式 select 只读一次原因码，
  // 没有基本块、没有 PHI —— 变体表是静态的，不需要控制流。
  builder_.SetInsertPoint(errBlock);
  llvm::Value *code = builder_.CreateLoad(i64_, errSlot, "net.err.code");
  llvm::Value *tag = llvm::ConstantInt::get(i64_, errLayout.tags.at(kNetErrorNames[0]));
  for (size_t i = 1; i < sizeof(kNetErrorNames) / sizeof(kNetErrorNames[0]); ++i) {
    tag = builder_.CreateSelect(
        builder_.CreateICmpEQ(code, llvm::ConstantInt::get(i64_, static_cast<uint64_t>(i))),
        llvm::ConstantInt::get(i64_, errLayout.tags.at(kNetErrorNames[i])), tag,
        "net.err.tag");
  }
  llvm::Value *slot = llvm::Constant::getNullValue(slotType(errName));
  slot = builder_.CreateInsertValue(slot, tag, 0, "err.slot.tag");
  llvm::Value *variant = llvm::Constant::getNullValue(errLayout.type);
  variant = builder_.CreateInsertValue(variant, tag, 0, "err.variant.tag");
  variant = builder_.CreateInsertValue(variant, slot, 1, "err.variant.payload");
  llvm::Value *err = llvm::Constant::getNullValue(st);
  err = builder_.CreateInsertValue(err, llvm::ConstantInt::get(i8_, 0), 0, "err.tag");
  err = builder_.CreateInsertValue(err, variant, 2, "err.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *errEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(st, 2, "net.result");
  phi->addIncoming(ok, okEnd);
  phi->addIncoming(err, errEnd);
  return ownedResult(phi, resultTy);
}

/// `fake_net()` / `fake_net_incoming(net, request)` / `fake_net_listener(port)` /
/// `fake_net_connection(request)`（设计稿 §4）。
///
/// 前两个返回 `Net` 能力（非 null = 假），后两个返回**资源句柄**。它们都不碰
/// 外部世界，所以纯函数也能造 —— 这正是 example 能拿假网络跑完 accept → recv →
/// send → close 的原因。
llvm::Value *Emitter::emitFakeNet(const Expr &e, const std::string &name) {
  if (name == "fake_net")
    return builder_.CreateCall(
        runtimeFn("thesis_fake_net_new", llvm::FunctionType::get(ptr_, {}, false)), {},
        "fake.net");
  if (name == "fake_net_incoming") {
    llvm::Value *net = emitArgument(e.argAt(0)).ir;
    llvm::Value *request = emitArgument(e.argAt(1)).ir;
    return builder_.CreateCall(
        runtimeFn("thesis_fake_net_incoming",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false)),
        {net, request}, "fake.net.incoming");
  }
  if (name == "fake_net_listener") {
    llvm::Value *port = emitArgument(e.argAt(0)).ir;
    auto *handle = builder_.CreateCall(
        runtimeFn("thesis_fake_net_listener",
                  llvm::FunctionType::get(ptr_, {i64_}, false)),
        {port}, "fake.net.listener");
    registerNetworkResource(e, handle);
    return handle;
  }
  llvm::Value *request = emitArgument(e.argAt(0)).ir;
  auto *handle = builder_.CreateCall(
      runtimeFn("thesis_fake_net_connection",
                llvm::FunctionType::get(ptr_, {ptr_}, false)),
      {request}, "fake.net.connection");
  registerNetworkResource(e, handle);
  return handle;
}

}  // namespace thesis::emit_detail
