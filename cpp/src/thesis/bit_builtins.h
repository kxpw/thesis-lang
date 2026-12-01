// 位运算的内建名单。
//
// 为什么是**函数**而不是运算符：语言层没有 `&` / `|` / `^` / `<<` / `>>` 这些
// 记号（词法层直接拒绝），加运算符要动优先级表与规格；而位运算在库里的用法
// 几乎总是「把几个字节拼起来」这种固定形状，写成函数反而更清楚。
//
// 语义（和 C 的 i64 一致）：
//   int_and(a, b)   按位与
//   int_or(a, b)    按位或
//   int_xor(a, b)   按位异或
//   int_not(a)      按位取反（结果仍是 i64 二补码）
//   int_shl(a, n)   左移；n 不在 0..63 时结果是 0（不是未定义，也不陷阱）
//   int_shr(a, n)   算术右移（符号位跟着走）；n 不在 0..63 时：a < 0 给 -1，
//                   否则给 0 —— 也就是「移光」的自然结果
//
// `n` 越界不报错是刻意的：调用方常常是「按位扫一遍」，写到 n = 64 时给 0
// 比让整个程序停下来更合适。要断言范围就自己写 `when n < 64`。
#pragma once

#include <string>

namespace thesis {

inline bool isBitBuiltin(const std::string &name) {
  return name == "int_and" || name == "int_or" || name == "int_xor" ||
         name == "int_not" || name == "int_shl" || name == "int_shr";
}

/// `int_not` 是一元的，其余都是二元。
inline bool isUnaryBitBuiltin(const std::string &name) { return name == "int_not"; }

}  // namespace thesis
