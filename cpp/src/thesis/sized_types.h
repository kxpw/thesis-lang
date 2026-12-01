// 定宽的整数与浮点类型（ROADMAP 4.2 之后补的能力）。
//
// 名字就是类型名：`I8` / `U8` / `I32` / `U32` / `I64` / `U64` / `F32`。
// `Int`（i64 二补码）与 `Float`（binary64）保留原名，所以 `I64` 与 `Int` 是
// **两个不同的类型**，值域相同；`F32` 是新类型，`Float` 就是 binary64。
//
// 三条约定：
//   1. **不做隐式转换**。`U8` 与 `Int` 之间只能走显式转换（`u8_from_int` 等），
//      和 `Int` / `Float` 之间那条已有的规矩一致。
//   2. 整数运算**在宽度内回绕**（wrapping），和 `Int` 的语义一致：溢出不是错误。
//      除法 / 取余按有符号 / 无符号各自解释。
//   3. `U64` 的最大值放不进 `Int`，所以 `int_from_u64` 返回 `Option<Int>`；
//      `u64_from_int` 只接受非负。
#pragma once

#include <string>
#include <vector>

namespace thesis {

struct SizedTypeInfo {
  const char *name;
  bool floating;
  bool isSigned;
  unsigned bits;
};

/// 支持的定宽类型。加一个类型**只需要改这张表**（再补它的转换内建）。
inline const std::vector<SizedTypeInfo> &sizedTypes() {
  static const std::vector<SizedTypeInfo> types = {
      {"I8", false, true, 8},   {"U8", false, false, 8},
      {"I32", false, true, 32}, {"U32", false, false, 32},
      {"I64", false, true, 64}, {"U64", false, false, 64},
      {"F32", true, true, 32},
  };
  return types;
}

inline const SizedTypeInfo *findSizedType(const std::string &name) {
  for (const SizedTypeInfo &type : sizedTypes())
    if (name == type.name) return &type;
  return nullptr;
}

/// 类型名的小写形式就是它的转换内建前缀：`U8` → `u8_from_int` / `int_from_u8`。
inline std::string sizedPrefix(const std::string &name) {
  std::string prefix;
  for (const char c : name)
    prefix.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
  return prefix;
}

/// 全部转换内建的名字（14 个）。内建名单表从这里取，避免两处各写一遍。
inline std::vector<std::string> sizedConversionNames() {
  std::vector<std::string> names;
  for (const SizedTypeInfo &type : sizedTypes()) {
    const std::string prefix = sizedPrefix(type.name);
    names.push_back(prefix + (type.floating ? "_from_float" : "_from_int"));
    names.push_back((type.floating ? "float_from_" : "int_from_") + prefix);
  }
  return names;
}

/// 一个转换内建的形态：`type` 指向表里的那一条，`toSized` 说明方向。
struct SizedConversion {
  const SizedTypeInfo *type;
  bool toSized;
};

/// 认出 `u8_from_int` / `int_from_u8` / `f32_from_float` / `float_from_f32`。
inline bool sizedConversion(const std::string &name, SizedConversion &out) {
  for (const SizedTypeInfo &type : sizedTypes()) {
    const std::string prefix = sizedPrefix(type.name);
    const std::string toSized = prefix + (type.floating ? "_from_float" : "_from_int");
    const std::string fromSized = (type.floating ? "float_from_" : "int_from_") + prefix;
    if (name == toSized) { out = {&type, true}; return true; }
    if (name == fromSized) { out = {&type, false}; return true; }
  }
  return false;
}

}  // namespace thesis
