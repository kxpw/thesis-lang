#include "thesis/types_internal.h"
#include "thesis/service_builtins.h"

namespace thesis::types_detail {
void validateServiceErrorShape(Impl &impl, const std::string &name,
                              const std::string &prefix, size_t line) {
  const bool compression = name.rfind("gzip_", 0) == 0 || name.rfind("zstd_", 0) == 0;
  const std::string error = prefix + (compression ? "CompressionError" : "CryptoError");
  const auto found = impl.enumNames.find(error);
  bool valid = found != impl.enumNames.end();
  const auto &required = compression ? compressionErrorNames() : cryptoErrorNames();
  if (valid) {
    const auto &decl = impl.program.decls.at(found->second).en;
    valid = decl.typeParams.empty() && decl.variants.size() == required.size();
    for (const char *variant : required) {
      size_t count = 0;
      for (const auto &item : decl.variants)
        if (item.name == variant && item.params.empty()) ++count;
      valid = valid && count == 1;
    }
  }
  if (!valid)
    throw impl.err(DiagCode::ArgTypeMismatch, error + " 与内建服务错误类型的形状不一致", line)
        .withHint("使用标准错误枚举，或者保留全部标准无字段变体；不能增加泛型参数或变体字段");
}

Ty serviceBuiltinResult(Impl &impl, Expr &e, const Scope &scope, const std::string &name) {
  validateServiceErrorShape(impl, name, impl.currentFn ? impl.currentFn->modulePrefix : std::string(), e.line);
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
