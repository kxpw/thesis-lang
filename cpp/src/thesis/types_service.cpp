#include "thesis/types_internal.h"
#include "thesis/service_builtins.h"

namespace thesis::types_detail {
Ty serviceBuiltinResult(Impl &impl, Expr &e, const Scope &scope, const std::string &name) {
  std::vector<Ty> parameters;
  Ty payload(Ty::Bytes);
  const bool compression = name.rfind("gzip_", 0) == 0 || name.rfind("zstd_", 0) == 0;
  if (compression) parameters = {Ty(Ty::Bytes), Ty(Ty::Int)};
  else if (name == "crypto_sha256") parameters = {Ty(Ty::Bytes)};
  else if (name == "crypto_seal" || name == "crypto_open")
    parameters = {Ty(Ty::Bytes), Ty(Ty::Bytes), Ty(Ty::Bytes), Ty(Ty::Bytes)};
  else if (name == "crypto_random_bytes") parameters = {Ty::capability("Foreign"), Ty(Ty::Int)};
  else if (name == "crypto_password_hash") {
    parameters = {Ty::capability("Foreign"), Ty(Ty::Bytes), Ty(Ty::Int), Ty(Ty::Int)};
    payload = Ty(Ty::Text);
  } else if (name == "crypto_password_verify") {
    parameters = {Ty(Ty::Text), Ty(Ty::Bytes), Ty(Ty::Int), Ty(Ty::Int)};
    payload = Ty(Ty::Bool);
  }
  if (e.argCount() != parameters.size())
    throw impl.err(DiagCode::WrongArgCount, name + " 需要 " + std::to_string(parameters.size()) + " 个参数", e.line);
  if (serviceNeedsForeign(name) && impl.currentFn && !fnHasCapability(*impl.currentFn, "Foreign"))
    throw impl.err(DiagCode::ImpureCall, name + " 需要 Foreign 能力；纯函数不能生成随机数或随机盐", e.line)
        .withHint("给函数增加 ffi: Foreign 形参并显式传入；固定 nonce 的加密仍可保持纯函数");
  for (size_t i = 0; i < parameters.size(); ++i) {
    const Ty actual = implInfer(impl, e.argAt(i), scope, &parameters[i]);
    if (!tyMatches(actual, parameters[i]))
      throw impl.err(DiagCode::ArgTypeMismatch, name + " 第 " + std::to_string(i + 1) +
          " 个参数需要 " + parameters[i].displayName() + "，给的是 " + actual.displayName(), e.line);
  }
  const std::string error = (impl.currentFn ? impl.currentFn->modulePrefix : std::string()) +
      (compression ? "CompressionError" : "CryptoError");
  return Ty::result(payload, Ty::variant(error, ""));
}
} // namespace thesis::types_detail
