#include "thesis/sized_types.h"
#include "thesis/types_internal.h"

namespace thesis::types_detail {

Ty inferSizedConversion(Impl &impl, Expr &e, const Scope &scope, const std::string &name) {
  SizedConversion conversion{nullptr, false};
  if (!sizedConversion(name, conversion))
    throw impl.err(DiagCode::UnknownFunction, "没有登记的定宽转换: " + name, e.line);
  const SizedTypeInfo &info = *conversion.type;
  if (e.argCount() != 1)
    throw impl.err(DiagCode::WrongArgCount,
                   name + " 需要 1 个参数，给了 " + std::to_string(e.argCount()) + " 个", e.line);
  if (conversion.toSized) {
    const Ty source(info.floating ? Ty::Float : Ty::Int);
    if (implInfer(impl, e.argAt(0), scope, &source).kind != source.kind)
      throw impl.err(DiagCode::ArgTypeMismatch,
                     name + " 的参数需要 " + source.displayName(), e.line)
          .withHint("定宽类型没有隐式转换：从 " + source.displayName() + " 显式转过来");
    // 收窄（或 U64）要范围检查，所以是 Option；I64 与来源同宽，直接给值。
    if (info.floating) return Ty::sized(info.name);
    if (info.bits == 64 && info.isSigned) return Ty::sized(info.name);
    return Ty::option(Ty::sized(info.name));
  }
  const Ty sized = Ty::sized(info.name);
  if (implInfer(impl, e.argAt(0), scope, &sized).kind != Ty::Sized ||
      e.argAt(0).ty.enumName != info.name)
    throw impl.err(DiagCode::ArgTypeMismatch, name + " 的参数需要 " + info.name, e.line);
  if (info.floating) return Ty(Ty::Float);
  // `U64` 的最大值放不进 `Int`，所以回程也要检查。
  if (!info.isSigned && info.bits == 64) return Ty::option(Ty(Ty::Int));
  return Ty(Ty::Int);
}

}  // namespace thesis::types_detail
