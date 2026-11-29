// ROADMAP 7.4 的内建函数**名单**与签名表。
//
// 为什么名单单独放一个头文件：三处都要认这些名字，而三处分属不同的翻译单元
// （`types_call.cpp` 推断、`emit_calls.cpp` 发射、`imports.cpp` 的导入判定）。
// 分散写在三处最容易出的 bug 是「加了一个内建但漏了一处」，症状是
// 「能通过 check 但 emit 报后端 bug」或者反过来。一处定义，三处引用。

#pragma once

#include <string>
#include <vector>

namespace thesis {

/// `Decimal` / `BigInt` / `FloatArray` 的全部内建函数名。
///
/// 这张表就是 `cpp/docs/numeric.md` 里那张表 —— 加一个函数要同时加三处
/// （这里、签名表、文档），tests/numeric.cpp 会核对。`builtinNames()` 也从这里
/// 取名单（`tests/stdlib_docs.cpp` 的覆盖门），所以标准库参考不会静默漏掉一个。
inline const std::vector<std::string> &numericBuiltinNames() {
  static const std::vector<std::string> names = {
      // Decimal
      "decimal_from_text", "decimal_from_int", "text_from_decimal", "int_from_decimal",
      "decimal_round",
      // `Option<Decimal>` → `Decimal`。存在理由见 `types_numeric.cpp`：`Decimal` 没有
      // 字面量，而 example 的期望值只能折叠内建，所以需要一个内建的「取出」。
      "decimal_unwrap",
      // BigInt
      "bigint_from_int", "bigint_from_text", "text_from_bigint", "bigint_to_int",
      "bigint_add", "bigint_sub", "bigint_mul", "bigint_div", "bigint_rem",
      "bigint_negate", "bigint_compare",
      // `Option<BigInt>` → `BigInt`，理由同 `decimal_unwrap`。
      "bigint_unwrap",
      // FloatArray
      "floatarray_new", "floatarray_from_list", "floatarray_to_list", "floatarray_get",
      "floatarray_set", "floatarray_slice", "floatarray_sum", "floatarray_mean",
      "floatarray_bytes_view",
      // 浮点数学（通用性缺口清单里的一项）。只有 libm 里那些「输入一个、输出一个」
      // 的函数；不做 `pow` 之外的多参数版本。定义在 `runtime/numeric.cpp`。
      "float_sqrt", "float_sin", "float_cos", "float_tan", "float_log", "float_exp",
      "float_floor", "float_ceil", "float_round", "float_abs", "float_pow"};
  return names;
}

inline bool isNumericBuiltinName(const std::string &name) {
  for (const std::string &candidate : numericBuiltinNames())
    if (candidate == name) return true;
  return false;
}

}  // namespace thesis
