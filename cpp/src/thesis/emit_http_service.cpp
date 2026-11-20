#include "thesis/emit_internal.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

llvm::Value *Emitter::emitHttpServe(const Expr &e) {
  const std::string name = e.callee().text;
  const bool withFs = name == "http_serve_with_fs" || name == "http_serve_tls_with_fs";
  const bool tls = name == "http_serve_tls" || name == "http_serve_tls_with_fs";
  const size_t offset = (withFs ? 1 : 0) + (tls ? 2 : 0);
  const Ty &handlerType = e.argAt(4 + offset).ty;
  const Ty &requestType = handlerType.params.back();
  const Ty &replyType = *handlerType.ret;
  const auto savedPoint = builder_.saveIP();
  auto *contextType = llvm::StructType::get(ctx_, {llvmType(handlerType), ptr_});
  auto *thunkType = llvm::FunctionType::get(voidTy_,
      {ptr_, ptr_, ptr_, ptr_, ptr_, ptr_, ptr_, ptr_}, false);
  auto *thunk = llvm::Function::Create(thunkType, llvm::GlobalValue::InternalLinkage,
                                       nextLabel("http.handler"), mod_);
  builder_.SetInsertPoint(llvm::BasicBlock::Create(ctx_, "entry", thunk));
  auto arg = thunk->arg_begin();
  llvm::Value *context = &*arg++;
  llvm::Value *method = &*arg++;
  llvm::Value *target = &*arg++;
  llvm::Value *headers = &*arg++;
  llvm::Value *body = &*arg++;
  llvm::Value *statusOut = &*arg++;
  llvm::Value *headersOut = &*arg++;
  llvm::Value *bodyOut = &*arg++;
  const auto &layout = layoutOf(requestType.enumName);
  const auto tag = layout.tags.at("HttpRequest");
  const auto &lanes = layout.indices.at("HttpRequest");
  llvm::Value *payload = llvm::Constant::getNullValue(slotType(requestType.enumName));
  payload = builder_.CreateInsertValue(payload, llvm::ConstantInt::get(i64_, tag), 0);
  const std::vector<llvm::Value *> fields{method, target, headers, body};
  for (size_t i = 0; i < fields.size(); ++i)
    payload = builder_.CreateInsertValue(payload, fields[i], lanes.at(i));
  llvm::Value *request = llvm::Constant::getNullValue(layout.type);
  request = builder_.CreateInsertValue(request, llvm::ConstantInt::get(i64_, tag), 0);
  request = builder_.CreateInsertValue(request, payload, 1);
  llvm::Value *closure = builder_.CreateLoad(llvmType(handlerType),
                                            builder_.CreateStructGEP(contextType, context, 0));
  llvm::Value *code = builder_.CreateExtractValue(closure, 0);
  llvm::Value *environment = builder_.CreateExtractValue(closure, 1);
  std::vector<llvm::Type *> parameterTypes{ptr_};
  std::vector<llvm::Value *> parameters{environment};
  if (withFs) {
    parameterTypes.push_back(ptr_);
    parameters.push_back(builder_.CreateLoad(ptr_, builder_.CreateStructGEP(contextType, context, 1)));
  }
  parameterTypes.push_back(llvmType(requestType));
  parameters.push_back(request);
  llvm::Value *reply = builder_.CreateCall(
      llvm::FunctionType::get(llvmType(replyType), parameterTypes, false), code, parameters, "http.reply");
  builder_.CreateStore(fieldValue(builder_, reply, replyType.enumName, "HttpReply", 0), statusOut);
  builder_.CreateStore(fieldValue(builder_, reply, replyType.enumName, "HttpReply", 1), headersOut);
  builder_.CreateStore(fieldValue(builder_, reply, replyType.enumName, "HttpReply", 2), bodyOut);
  builder_.CreateRetVoid();
  builder_.restoreIP(savedPoint);

  std::vector<llvm::Value *> callArgs;
  std::vector<llvm::Type *> runtimeParams;
  for (size_t i = 0; i < 4 + offset; ++i) {
    callArgs.push_back(emitArgument(e.argAt(i)).ir);
    runtimeParams.push_back(llvmType(e.argAt(i).ty));
  }
  const auto closureValue = emitArgument(e.argAt(4 + offset));
  auto *contextSlot = createEntryAlloca(contextType, "http.handler.context");
  auto *closureSlot = builder_.CreateStructGEP(contextType, contextSlot, 0);
  builder_.CreateStore(closureValue.ir, closureSlot);
  builder_.CreateStore(withFs ? callArgs.at(1) : llvm::Constant::getNullValue(ptr_),
                        builder_.CreateStructGEP(contextType, contextSlot, 1));
  // The caller owns this closure for the whole synchronous serve call. All
  // children join before return; sharing makes capture RC safe across tasks.
  markShared(closureSlot, handlerType);
  auto *errorSlot = createEntryAlloca(i64_, "http.serve.error");
  builder_.CreateStore(llvm::ConstantInt::getSigned(i64_, -1), errorSlot);
  callArgs.push_back(thunk);
  callArgs.push_back(contextSlot);
  callArgs.push_back(llvm::ConstantInt::get(i32_, listHeapType(Ty(Ty::Text))));
  callArgs.push_back(errorSlot);
  runtimeParams.insert(runtimeParams.end(), {ptr_, ptr_, i32_, ptr_});
  const char *runtime = tls ? (withFs ? "thesis_http_serve_tls_with_fs_raw" : "thesis_http_serve_tls_raw")
                            : (withFs ? "thesis_http_serve_with_fs_raw" : "thesis_http_serve_raw");
  auto *count = builder_.CreateCall(runtimeFn(runtime,
      llvm::FunctionType::get(i64_, runtimeParams, false)), callArgs);
  auto *resultType = resultStruct(e.ty);
  llvm::Value *ok = llvm::Constant::getNullValue(resultType);
  ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0);
  ok = builder_.CreateInsertValue(ok, count, 1);
  const auto &errors = layoutOf(e.ty.err->enumName);
  const std::vector<std::string> names = tls ? std::vector<std::string>{"ListenFailed", "Configuration", "AcceptFailed", "Cancelled"}
      : std::vector<std::string>{"BindFailed", "ConnectFailed", "ResolveFailed", "AcceptFailed",
                        "SendFailed", "RecvFailed", "Closed", "InvalidHandle",
                        "PermissionDenied", "Cancelled"};
  auto *error = builder_.CreateLoad(i64_, errorSlot);
  llvm::Value *errorTag = llvm::ConstantInt::get(i64_, errors.tags.at(names[0]));
  for (size_t i = 1; i < names.size(); ++i)
    errorTag = builder_.CreateSelect(builder_.CreateICmpEQ(error, llvm::ConstantInt::get(i64_, i)),
                                    llvm::ConstantInt::get(i64_, errors.tags.at(names[i])), errorTag);
  llvm::Value *errorPayload = llvm::Constant::getNullValue(slotType(e.ty.err->enumName));
  errorPayload = builder_.CreateInsertValue(errorPayload, errorTag, 0);
  llvm::Value *errorValue = llvm::Constant::getNullValue(errors.type);
  errorValue = builder_.CreateInsertValue(errorValue, errorTag, 0);
  errorValue = builder_.CreateInsertValue(errorValue, errorPayload, 1);
  llvm::Value *failed = llvm::Constant::getNullValue(resultType);
  failed = builder_.CreateInsertValue(failed, errorValue, 2);
  return ownedResult(builder_.CreateSelect(builder_.CreateICmpEQ(error,
      llvm::ConstantInt::getSigned(i64_, -1)), ok, failed), e.ty);
}
}
