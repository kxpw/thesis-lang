// HTTP/1.1 客户端的发射：`http_get` / `http_post` 组装 `Result<HttpResponse, HttpError>`，
// 外加假 `Net` 的第三个构造器 `fake_net_response`。
// 接口形状见 specs/stdlib2-design.md §4，运行期原语在 `runtime/http.h`。
//
// 为什么单开一个文件：和 `emit_net.cpp` / `emit_stdlib2.cpp` 同一个理由——
// 这里要拼 `Result` 的 PHI，还要从 `HttpResponse` 里拆字段，而
// `emit_calls.cpp` 已经是一个几百行的分派函数。分派（一条 `if`）留在
// `emit_calls.cpp`，组装留在本文件。
//
// 两条共同的约定（和 `emitNetBuiltin` / `emitProcessResult` 一致）：
//   - 运行期只回报「几个出口值」+ 一个原因码；
//   - `Result` 与两个枚举的**布局归发射器**，运行期不碰编译器内部表示。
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

namespace {

/// `HttpError` 的六个变体，顺序必须与 `runtime/http.h` 的原因码一致：
/// 0 Connect / 1 Tls / 2 Timeout / 3 TooLarge / 4 BadUrl / 5 BadResponse。
const char *const kHttpErrorNames[] = {"Connect", "Tls", "Timeout",
                                       "TooLarge", "BadUrl", "BadResponse"};

constexpr size_t kHttpErrorCount = sizeof(kHttpErrorNames) / sizeof(kHttpErrorNames[0]);

}  // namespace

llvm::Value *Emitter::emitHttpBuiltin(const Expr &e, const std::string &name) {
  if (name == "http_serve" || name == "http_serve_with_fs" || name == "http_serve_tls" || name == "http_serve_tls_with_fs") return emitHttpServe(e);
  if (name == "fake_net_response") {
    // `fake_net_response(net, url, response) -> Net`：把 `HttpResponse` 的三个字段
    // 拆出来交给运行期存进预置表，`net` 原样返回（和 `fake_fs_file` 一样，让发射器
    // 把它当成一次自更新）。`response` 那份引用仍归本次表达式，运行期自己 retain。
    llvm::Value *net = emitArgument(e.argAt(0)).ir;
    llvm::Value *url = emitArgument(e.argAt(1)).ir;
    const EmitValue response = emitArgument(e.argAt(2));
    const std::string enumName = e.argAt(2).ty.enumName;
    const char *const variant = "HttpResponse";
    llvm::Value *status = fieldValue(builder_, response.ir, enumName, variant, 0);
    llvm::Value *headers = fieldValue(builder_, response.ir, enumName, variant, 1);
    llvm::Value *body = fieldValue(builder_, response.ir, enumName, variant, 2);
    return builder_.CreateCall(
        runtimeFn("thesis_fake_net_response_put",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, i64_, ptr_, ptr_}, false)),
        {net, url, status, headers, body}, "fake.net.response");
  }

  // ---- `http_get` / `http_post` ----
  llvm::Value *net = emitArgument(e.argAt(0)).ir;
  llvm::Value *url = emitArgument(e.argAt(1)).ir;
  llvm::Value *body = nullptr;
  llvm::Value *contentType = nullptr;
  if (name == "http_post") {
    body = emitArgument(e.argAt(2)).ir;
    contentType = emitArgument(e.argAt(3)).ir;
  } else {
    // GET 没有正文：运行期用 `body == nullptr` 区分两个方法（空 Text 不是 null）。
    body = llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_));
    contentType = body;  // GET 不看 content_type，但也不能留一个 C++ 的 nullptr 进去
  }

  // 出口参数走入口块的 alloca：和 `emitFsResult` 的 `fs.err` 同一个理由——
  // 它们是运行期回填的，不能用 SSA 值。
  auto *statusSlot = createEntryAlloca(i64_, "http.status");
  auto *headersSlot = createEntryAlloca(ptr_, "http.headers");
  auto *bodySlot = createEntryAlloca(ptr_, "http.body");
  auto *text1Slot = createEntryAlloca(ptr_, "http.text1");
  auto *text2Slot = createEntryAlloca(ptr_, "http.text2");
  auto *numberSlot = createEntryAlloca(i64_, "http.number");
  llvm::Value *nullPtr = llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_));
  builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), statusSlot);
  builder_.CreateStore(nullPtr, headersSlot);
  builder_.CreateStore(nullPtr, bodySlot);
  builder_.CreateStore(nullPtr, text1Slot);
  builder_.CreateStore(nullPtr, text2Slot);
  builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), numberSlot);

  // 头列表要一个**真的** `List<Text>` 堆类型，元素引用计数才接得上
  // （和 `text_lines` 的最后一个实参同一个来源）。
  const unsigned heapType = listHeapType(Ty(Ty::Text));
  llvm::Value *code = builder_.CreateCall(
      runtimeFn("thesis_http_request_raw",
                llvm::FunctionType::get(
                    i64_, {ptr_, ptr_, ptr_, ptr_, i32_, ptr_, ptr_, ptr_, ptr_, ptr_, ptr_},
                    false)),
      {net, url, body, contentType, llvm::ConstantInt::get(i32_, heapType), statusSlot,
       headersSlot, bodySlot, text1Slot, text2Slot, numberSlot},
      "http.code");

  const Ty &resultTy = e.ty;
  llvm::StructType *st = resultStruct(resultTy);
  // 名字从结果类型来：导入模块里的它们是 `$m0$HttpResponse` / `$m0$HttpError`。
  const std::string okName =
      resultTy.ok != nullptr ? resultTy.ok->enumName : std::string("HttpResponse");
  const std::string errName =
      resultTy.err != nullptr ? resultTy.err->enumName : std::string("HttpError");
  const EnumLayout &okLayout = layoutOf(okName);
  const EnumLayout &errLayout = layoutOf(errName);
  const long long okTag = okLayout.tags.at("HttpResponse");
  const std::vector<unsigned> &okLanes = okLayout.indices.at("HttpResponse");
  // `HttpError` 的六个变体共享车道：每个变体的第一个字段都是 `Text`，第二个字段
  // 要么是 `Text`（Connect / Tls / BadResponse），要么是 `Int`（Timeout / TooLarge），
  // BadUrl 只有第一个字段。车道由 layout 给出，**不假设编号**（编号来自推断层）。
  // 于是同一份「装三个字段」的代码对六个变体都成立：多余的车道在那个变体里
  // 不是字段，引用计数的 visitor 按 tag 只走自己的车道（emit_heap.cpp），
  // 所以那几格里的空指针不会被当成引用。
  const std::vector<unsigned> &connectLanes = errLayout.indices.at("Connect");
  const std::vector<unsigned> &timeoutLanes = errLayout.indices.at("Timeout");
  const unsigned text1Lane = connectLanes.at(0);
  const unsigned text2Lane = connectLanes.at(1);
  const unsigned numberLane = timeoutLanes.at(1);

  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *okBlock = llvm::BasicBlock::Create(ctx_, "http.ok", fn);
  auto *errBlock = llvm::BasicBlock::Create(ctx_, "http.err", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "http.done", fn);
  builder_.CreateCondBr(
      builder_.CreateICmpEQ(code, llvm::ConstantInt::get(i64_, -1), "http.ok?"), okBlock,
      errBlock);

  // 成功支：`Ok(HttpResponse(status, headers, body))`。三个负载各自持有一份引用
  // （运行期给的），直接装进去，不再 retain。
  builder_.SetInsertPoint(okBlock);
  llvm::Value *payload = llvm::Constant::getNullValue(slotType(okName));
  payload = builder_.CreateInsertValue(payload, llvm::ConstantInt::get(i64_, okTag), 0,
                                       "resp.tag");
  payload = builder_.CreateInsertValue(
      payload, builder_.CreateLoad(i64_, statusSlot, "http.status.read"), okLanes.at(0),
      "resp.status");
  payload = builder_.CreateInsertValue(
      payload, builder_.CreateLoad(ptr_, headersSlot, "http.headers.read"), okLanes.at(1),
      "resp.headers");
  payload = builder_.CreateInsertValue(
      payload, builder_.CreateLoad(ptr_, bodySlot, "http.body.read"), okLanes.at(2),
      "resp.body");
  llvm::Value *response = llvm::Constant::getNullValue(okLayout.type);
  response = builder_.CreateInsertValue(response, llvm::ConstantInt::get(i64_, okTag), 0,
                                        "resp.outer.tag");
  response = builder_.CreateInsertValue(response, payload, 1, "resp.payload");
  llvm::Value *ok = llvm::Constant::getNullValue(st);
  ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0, "ok.tag");
  ok = builder_.CreateInsertValue(ok, response, 1, "ok.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *okEnd = builder_.GetInsertBlock();

  // 失败支：`Err(HttpError.变体(…))`。原因码 → 变体编号用一条 select 链
  // （变体表是静态的，不需要控制流），字段照上面那三条车道装。
  builder_.SetInsertPoint(errBlock);
  llvm::Value *tag = llvm::ConstantInt::get(i64_, errLayout.tags.at(kHttpErrorNames[0]));
  for (size_t i = 1; i < kHttpErrorCount; ++i) {
    tag = builder_.CreateSelect(
        builder_.CreateICmpEQ(code, llvm::ConstantInt::get(i64_, static_cast<uint64_t>(i))),
        llvm::ConstantInt::get(i64_, errLayout.tags.at(kHttpErrorNames[i])), tag,
        "http.err.tag");
  }
  llvm::Value *errorSlot = llvm::Constant::getNullValue(slotType(errName));
  errorSlot = builder_.CreateInsertValue(errorSlot, tag, 0, "http.err.slot.tag");
  errorSlot = builder_.CreateInsertValue(
      errorSlot, builder_.CreateLoad(ptr_, text1Slot, "http.text1.read"), text1Lane,
      "http.err.text1");
  errorSlot = builder_.CreateInsertValue(
      errorSlot, builder_.CreateLoad(ptr_, text2Slot, "http.text2.read"), text2Lane,
      "http.err.text2");
  errorSlot = builder_.CreateInsertValue(
      errorSlot, builder_.CreateLoad(i64_, numberSlot, "http.number.read"), numberLane,
      "http.err.number");
  llvm::Value *variant = llvm::Constant::getNullValue(errLayout.type);
  variant = builder_.CreateInsertValue(variant, tag, 0, "http.err.variant.tag");
  variant = builder_.CreateInsertValue(variant, errorSlot, 1, "http.err.variant.payload");
  llvm::Value *err = llvm::Constant::getNullValue(st);
  err = builder_.CreateInsertValue(err, llvm::ConstantInt::get(i8_, 0), 0, "err.tag");
  err = builder_.CreateInsertValue(err, variant, 2, "err.value");
  builder_.CreateBr(done);
  llvm::BasicBlock *errEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(st, 2, "http.result");
  phi->addIncoming(ok, okEnd);
  phi->addIncoming(err, errEnd);
  return ownedResult(phi, resultTy);
}

}  // namespace thesis::emit_detail
