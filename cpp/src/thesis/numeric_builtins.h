// ROADMAP 7.4 的内建函数**名单**与签名表。
//
// 为什么名单单独放一个头文件：三处都要认这些名字，而三处分属不同的翻译单元
// （`types_call.cpp` 推断、`emit_calls.cpp` 发射、`imports.cpp` 的导入判定）。
// 分散写在三处最容易出的 bug 是「加了一个内建但漏了一处」，症状是
// 「能通过 check 但 emit 报后端 bug」或者反过来。一处定义，三处引用。

#pragma once

#include <string>

namespace thesis {

/// `Decimal` / `BigInt` / `FloatArray` 的全部内建函数名。
///
/// 这张表就是 `cpp/docs/numeric.md` 里那张表 —— 加一个函数要同时加三处
/// （这里、签名表、文档），tests/numeric.cpp 会核对。
inline bool isNumericBuiltinName(const std::string &name) {
  // Decimal
  if (name == "decimal_from_text" || name == "decimal_from_int") return true;
  if (name == "text_from_decimal" || name == "int_from_decimal") return true;
  if (name == "decimal_round") return true;
  // `Option<Decimal>` → `Decimal`。存在理由见 `types_numeric.cpp`：`Decimal` 没有
  // 字面量，而 example 的期望值只能折叠内建，所以需要一个内建的「取出」。
  if (name == "decimal_unwrap") return true;
  // BigInt
  if (name == "bigint_from_int" || name == "bigint_from_text") return true;
  if (name == "text_from_bigint" || name == "bigint_to_int") return true;
  if (name == "bigint_add" || name == "bigint_sub" || name == "bigint_mul") return true;
  if (name == "bigint_div" || name == "bigint_rem") return true;
  if (name == "bigint_negate" || name == "bigint_compare") return true;
  // `Option<BigInt>` → `BigInt`，理由同 `decimal_unwrap`。
  if (name == "bigint_unwrap") return true;
  // FloatArray
  if (name == "floatarray_new" || name == "floatarray_from_list") return true;
  if (name == "floatarray_to_list" || name == "floatarray_get") return true;
  if (name == "floatarray_set" || name == "floatarray_slice") return true;
  if (name == "floatarray_sum" || name == "floatarray_mean") return true;
  if (name == "floatarray_bytes_view") return true;
  return false;
}

}  // namespace thesis
