// ROADMAP 7.4 的十进制算术：`Decimal` 与 `BigInt` 的**共用**算法。
//
// 为什么这个文件是纯头文件、只依赖标准库：同一份算法要被**两边**用
//   * 运行期（`numeric.cpp`，AOT 产物链进去的 runtime）；
//   * 前端的 example 常量求值（`types_example_constants.cpp`，编译期）。
// 1.7 的教训就在这儿：`float_format.h` 当初之所以单独抽出来，是因为「编译期算的
// 和运行期算的不一样」这种 bug 只在少数输入上出现，查起来极贵。这里用同一个办法
// ——**只有一份实现**，不存在分叉的可能。
//
// 三条不变量（改动这里之前先读 specs/numeric-design.md §2.2 / §3.2）：
//   1. `Decimal` 的值 = `unscaled / 10^4`，`unscaled` 是有符号 128 位整数。
//      **表示唯一**：同一个数只有一种 `unscaled`。于是 `==` 就是比整数，
//      于是它可以是 `Map` 的键。
//   2. `|unscaled| <= 10^18`（约 ±1e14，15 位整数位）。
//   3. `BigInt` 是符号 + 无符号量值，limb 是 `uint32_t`，小端，**规范唯一**
//      （零只有一种表示）。规范化必须在每一个造出它的地方做。
//
// **为什么不用 `__int128`**：MSVC 没有这个类型（`error C4235`），而本项目的构建
// 工具链是 MSVC 18 + LLVM 23。128 位在运行期是两个 int64 字（`{ i64, i64 }`），
// 在这个共享层也是一对 int64_t（`Int128`）—— 两者布局一字不差，发射器不需要转换。
//
// **长除法的算法全部写成 64 位**（`mulU64` + `divU128ByU64`）。`Decimal` 的
// 乘除只需要这两样：`|unscaled| <= 1e18` 保证每一步的中间值落在已知的界里，
// 见 `decimalMul` / `decimalDiv` 的推导。

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif

namespace thesis_runtime {
namespace numeric {

/* ==================================================================== */
/* 有符号 128 位整数                                                     */
/* ==================================================================== */

/// 二补码 128 位，拆成 `lo:hi` 两个 int64。**布局就是 `Decimal` 的运行期表示**
/// （LLVM 的 `{ i64, i64 }`）：`lo` 是第一个字。
struct Int128 {
  int64_t lo = 0;
  int64_t hi = 0;
};

inline Int128 int128FromInt64(int64_t value) {
  Int128 out;
  out.lo = value;
  out.hi = value < 0 ? -1 : 0;
  return out;
}

inline bool int128IsNegative(const Int128 &value) { return value.hi < 0; }
inline bool int128IsZero(const Int128 &value) { return value.hi == 0 && value.lo == 0; }

inline Int128 int128Negate(const Int128 &value) {
  // 二补码取负：~x + 1。进位从 lo 进 hi。
  Int128 out;
  const auto lo = static_cast<uint64_t>(value.lo);
  const auto hi = static_cast<uint64_t>(value.hi);
  const uint64_t negLo = ~lo + 1;
  out.lo = static_cast<int64_t>(negLo);
  out.hi = static_cast<int64_t>(~hi + (negLo == 0 ? 1 : 0));
  return out;
}

/// 量值（绝对值）作为无符号 64 位。调用方保证值在 `±2^63` 以内 ——
/// `Decimal` 的上界 1e18 远小于它，所以这个前提恒成立。
inline uint64_t int128MagnitudeU64(const Int128 &value) {
  return int128IsNegative(value) ? ~static_cast<uint64_t>(value.lo) + 1
                                 : static_cast<uint64_t>(value.lo);
}

inline int int128Compare(const Int128 &a, const Int128 &b) {
  if (a.hi != b.hi) return a.hi < b.hi ? -1 : 1;
  if (a.lo != b.lo) return a.lo < b.lo ? -1 : 1;
  return 0;
}

inline Int128 int128Add(const Int128 &a, const Int128 &b) {
  Int128 out;
  const auto loSum = static_cast<uint64_t>(a.lo) + static_cast<uint64_t>(b.lo);
  out.lo = static_cast<int64_t>(loSum);
  const uint64_t carry = loSum < static_cast<uint64_t>(a.lo) ? 1 : 0;
  out.hi = static_cast<int64_t>(static_cast<uint64_t>(a.hi) + static_cast<uint64_t>(b.hi) + carry);
  return out;
}

inline Int128 int128Sub(const Int128 &a, const Int128 &b) { return int128Add(a, int128Negate(b)); }

/* ==================================================================== */
/* 64 位的两件套：128×128→256 的低位、128÷64                        */
/* ==================================================================== */

/// 无符号 64 × 64 → 128。用四个 32 位半字的乘积拼出来（MSVC 没有 `__int128`，
/// 这里也不用 `_umul128`：编译器前端和运行期库要的是**同一份代码**）。
/// `constexpr`：下面用它算越界判定的常量，而不是手写十六进制。
constexpr void mulU64(uint64_t a, uint64_t b, uint64_t &hi, uint64_t &lo) {
  const uint64_t a0 = a & 0xffffffffULL, a1 = a >> 32;
  const uint64_t b0 = b & 0xffffffffULL, b1 = b >> 32;
  const uint64_t p00 = a0 * b0;
  const uint64_t p01 = a0 * b1;
  const uint64_t p10 = a1 * b0;
  const uint64_t p11 = a1 * b1;
  // 中间列：p00 的高半 + p01 的低半 + p10 的低半，最多 3·(2^32-1) < 2^34。
  const uint64_t middle = (p00 >> 32) + (p01 & 0xffffffffULL) + (p10 & 0xffffffffULL);
  lo = (p00 & 0xffffffffULL) | (middle << 32);
  hi = p11 + (p01 >> 32) + (p10 >> 32) + (middle >> 32);
}

/// 无符号 128 ÷ 无符号 64 → 商与余数，**逐位长除法**（恢复余数法）。
///
/// 为什么逐位而不是「两次 64 位除法」：后者要处理 `(hi % d) * 2^64 + lo` 这个
/// 128 位中间值，每拆一层都要重新论证不溢出。逐位长除法只有两条不变量要看：
/// 循环体维持 `remainder < divisor`；「余数左移一位再补一位」最多到 `2*divisor`，
/// 所以一次减法就够。128 次迭代，除法不在热路径上。
/// 商装不进 64 位时返回 false —— 调用方必须自己证明不会发生。
inline bool divU128ByU64(uint64_t hi, uint64_t lo, uint64_t divisor,
                         uint64_t &quotient, uint64_t &remainder) {
  if (divisor == 0) return false;
  // 商能装进 64 位的充要条件是 `hi < divisor`；否则 128/64 的商至少 2^64。
  // 这条判据之后，MSVC 的 `_udiv128` / GCC 的 `__int128` 都是一条硬件除法，
  // 而 old 逐位长除法要 128 次迭代 —— Decimal 的乘除每一步都走这里。
  // clang-cl 定义了 `_MSC_VER` 但没有 `_udiv128`，不能进这一支。
#if defined(_MSC_VER) && defined(_M_X64) && !defined(__clang__)
  if (hi < divisor) {
    unsigned __int64 rem = 0;
    quotient = static_cast<uint64_t>(_udiv128(
        static_cast<unsigned __int64>(hi), static_cast<unsigned __int64>(lo),
        static_cast<unsigned __int64>(divisor), &rem));
    remainder = static_cast<uint64_t>(rem);
    return true;
  }
  return false;
#elif defined(__SIZEOF_INT128__)
  if (hi < divisor) {
    const unsigned __int128 numerator =
        (static_cast<unsigned __int128>(hi) << 64) | static_cast<unsigned __int128>(lo);
    quotient = static_cast<uint64_t>(numerator / divisor);
    remainder = static_cast<uint64_t>(numerator % divisor);
    return true;
  }
  return false;
#else
  uint64_t q = 0;
  uint64_t r = 0;
  for (int bit = 127; bit >= 0; --bit) {
    // `r < divisor <= 2^64-1`，左移可能溢出 64 位，所以用最高位当第 65 位。
    const bool carryOut = (r & 0x8000000000000000ULL) != 0;
    const uint64_t sourceBit = bit >= 64 ? ((hi >> (bit - 64)) & 1ULL) : ((lo >> bit) & 1ULL);
    r = (r << 1) | sourceBit;
    const bool subtract = carryOut || r >= divisor;
    if (subtract) r -= divisor;
    if (bit < 64) {
      if (subtract) q |= (1ULL << bit);
    } else if (subtract) {
      return false;  // 商的高 64 位非零：装不进 64 位
    }
  }
  quotient = q;
  remainder = r;
  return true;
#endif
}

/* ==================================================================== */
/* Decimal                                                              */
/* ==================================================================== */

constexpr int kDecimalScale = 4;
constexpr int64_t kDecimalScalePower = 10000;  // 10^4
/// `|unscaled|` 的上界：1e18，也就是 |值| <= 1e14。
constexpr int64_t kDecimalMaxUnscaled = 1000000000000000000LL;

struct DecimalValue {
  Int128 unscaled;
};

inline bool decimalInRange(const Int128 &value) {
  const auto magnitude = int128MagnitudeU64(value);
  if (magnitude > static_cast<uint64_t>(kDecimalMaxUnscaled)) return false;
  // hi 必须是 0 或 -1（符号扩展），否则量值就不是 `magnitude` 那一个数。
  return value.hi == 0 || value.hi == -1;
}

/// 值 x 的十进制文本：**永远 4 位小数**，符号在前，没有前导 `+`，没有负零。
inline std::string decimalFormat(const DecimalValue &value) {
  const auto magnitude = int128MagnitudeU64(value.unscaled);
  const auto whole = magnitude / static_cast<uint64_t>(kDecimalScalePower);
  auto fraction = magnitude % static_cast<uint64_t>(kDecimalScalePower);
  std::string digits = std::to_string(whole);
  digits.push_back('.');
  char padded[kDecimalScale];
  for (int i = kDecimalScale - 1; i >= 0; --i) {
    padded[i] = static_cast<char>('0' + static_cast<int>(fraction % 10));
    fraction /= 10;
  }
  digits.append(padded, kDecimalScale);
  if (int128IsNegative(value.unscaled)) digits.insert(digits.begin(), '-');
  return digits;
}

/// 文本 → `Decimal`。整串消费，不 trim，不认指数/千分位。
/// 小数点两边**至少一边有数字**（`1.` 和 `.5` 都接受，和 `text_to_float` 一致；
/// 语法层的 `Float` 字面量更严，但那是为了让 `0..n` 无歧义，和一串外部文本无关）。
/// 小数位**超过 4 位返回 false**（不静默截断）。值越界也返回 false。
inline bool decimalParse(const char *begin, const char *end, DecimalValue &out) {
  if (begin == end) return false;
  bool negative = false;
  if (*begin == '+' || *begin == '-') {
    negative = *begin == '-';
    ++begin;
    if (begin == end) return false;
  }
  uint64_t digits = 0;
  int fractionDigits = 0;
  bool seenDot = false, anyDigit = false;
  // 累加的是「去掉小数点之后的整数」，最多 1e18 + 4 位（10^22）。**不能**用
  // 1e18 当累加上限：`922337203685477` 后面还要补 4 个零，中途就该放过它。
  // 所以累加上限是 1e18 * 10^4，最后再判「乘完小数位之后」是否 <= 1e18。
  constexpr uint64_t kDigitCeiling = 10000000000000000000ULL;  // 1e19，uint64 内
  for (const char *p = begin; p != end; ++p) {
    if (*p == '.') {
      if (seenDot) return false;
      seenDot = true;
      continue;
    }
    if (*p < '0' || *p > '9') return false;
    anyDigit = true;
    if (seenDot) {
      if (fractionDigits == kDecimalScale) return false;
      ++fractionDigits;
    }
    const auto digit = static_cast<uint64_t>(*p - '0');
    if (digits > (kDigitCeiling - digit) / 10) return false;
    digits = digits * 10 + digit;
  }
  if (!anyDigit) return false;
  // 补足小数位，然后判上界。
  for (int i = fractionDigits; i < kDecimalScale; ++i) {
    if (digits > kDigitCeiling / 10) return false;
    digits *= 10;
  }
  if (digits > static_cast<uint64_t>(kDecimalMaxUnscaled)) return false;
  out.unscaled = int128FromInt64(negative ? -static_cast<int64_t>(digits)
                                          : static_cast<int64_t>(digits));
  return true;
}

/// `Int` → `Decimal`。`|n| > 922337203685477` 时装不进 4 位小数。
inline bool decimalFromInt(int64_t value, DecimalValue &out) {
  const bool negative = value < 0;
  // `INT64_MIN` 取不了绝对值，先挪一格再取。
  const uint64_t magnitude = negative ? static_cast<uint64_t>(-(value + 1)) + 1
                                      : static_cast<uint64_t>(value);
  if (magnitude > static_cast<uint64_t>(kDecimalMaxUnscaled) /
                      static_cast<uint64_t>(kDecimalScalePower))
    return false;
  const auto scaled = static_cast<int64_t>(magnitude * static_cast<uint64_t>(kDecimalScalePower));
  out.unscaled = int128FromInt64(negative ? -scaled : scaled);
  return true;
}

/// `Decimal` → `Int`，**向零截断**（和 `Int / Int`、`int_from_float` 一致）。
inline bool decimalToInt(const DecimalValue &value, int64_t &out) {
  if (!decimalInRange(value.unscaled)) return false;
  out = value.unscaled.lo / kDecimalScalePower;
  return true;
}

/// 四舍五入、**远离零**，保留 `places ∈ 0..4` 位小数；其它 `places` 原样返回。
inline DecimalValue decimalRound(const DecimalValue &value, int64_t places) {
  if (places < 0 || places > kDecimalScale) return value;
  int64_t step = 1;
  for (int i = 0; i < kDecimalScale - static_cast<int>(places); ++i) step *= 10;
  const bool negative = int128IsNegative(value.unscaled);
  const auto magnitude = static_cast<int64_t>(int128MagnitudeU64(value.unscaled));
  int64_t rounded = (magnitude / step) * step;
  // 远离零：余数达到半个 step 就进一位。只在量值上算，正负两侧同一条规则。
  if (magnitude % step * 2 >= step) rounded += step;
  DecimalValue out;
  out.unscaled = int128FromInt64(negative ? -rounded : rounded);
  return out;
}

inline bool decimalAdd(const DecimalValue &a, const DecimalValue &b, DecimalValue &out) {
  const Int128 sum = int128Add(a.unscaled, b.unscaled);
  if (!decimalInRange(sum)) return false;
  out.unscaled = sum;
  return true;
}

inline bool decimalSub(const DecimalValue &a, const DecimalValue &b, DecimalValue &out) {
  const Int128 difference = int128Sub(a.unscaled, b.unscaled);
  if (!decimalInRange(difference)) return false;
  out.unscaled = difference;
  return true;
}

inline DecimalValue decimalNegate(const DecimalValue &value) {
  DecimalValue out;
  out.unscaled = int128Negate(value.unscaled);
  return out;
}

/// 定点乘法：`A * B / 1e4`，向零截断，符号跟着操作数。
///
/// 难点是**先判越界**：`A * B` 最多 1e36，没有 128 位乘法栈就算不出来。办法是把
/// 「结果是否装得下」写成一个**只涉及 64 位**的除法：
///   结果越界 ⇔ `|A| * |B| / 1e4 > 1e18` ⇔ `|A| * |B| > 1e22`
/// 而 `1e22` 装不进 `uint64_t`（上限约 1.8e19）。所以两边先各降 1e4：
///   `|A| * |B| > 1e22  ⇔  (|A| / 1e4) * (|B| / 1e4) > 1e22 / 1e8 = 1e14` **不对**
/// ——除法会丢余数，这个等价不成立。改用**分步的乘法**：
///   设 `A*B = P`。要判 `P > 1e22`。把 `A` 拆成 `Ah * 2^32 + Al`（各 32 位），
///   则 `P = (Ah * B) * 2^32 + Al * B`。`Al * B <= (2^32-1) * 1e18 < 2^92` —— 超 64 位。
/// 于是不用「一次性判」，改成**逐步构造** 128 位积并顺手检查它是否已经超过 1e22：
/// `mulU64` 直接给 128 位积，只要它的 `hi > 0` 且 `hi * 2^64 + lo > 1e22` 就拒绝。
/// 判「128 位 > 1e22」本身就是一次比较：`1e22 = 542 * 2^64 + R`，所以
/// `hi > 542` 或 `hi == 542 && lo > R` 即越界。**这一步全是 64 位**。
inline bool decimalMul(const DecimalValue &a, const DecimalValue &b, DecimalValue &out) {
  const bool negative = int128IsNegative(a.unscaled) != int128IsNegative(b.unscaled);
  const uint64_t left = int128MagnitudeU64(a.unscaled);
  const uint64_t right = int128MagnitudeU64(b.unscaled);
  uint64_t high = 0, low = 0;
  mulU64(left, right, high, low);
  // 判 128 位的积是否 > 1e22（= `kDecimalMaxUnscaled * kDecimalScalePower`）。
  // 上界常量**从 `mulU64` 算出来**，不手写十六进制：手写的那两个数已经错过一次
  // （1e22 的低 64 位是 0x19e0c9bab2400000，不是 0x0351e5c7b5cb8a00），而这种
  // 错误只在边界输入上暴露。
  constexpr uint64_t kCeilingHigh = []() constexpr {
    uint64_t hi = 0, lo = 0;
    mulU64(kDecimalMaxUnscaled, kDecimalScalePower, hi, lo);
    return hi;
  }();
  constexpr uint64_t kCeilingLow = []() constexpr {
    uint64_t hi = 0, lo = 0;
    mulU64(kDecimalMaxUnscaled, kDecimalScalePower, hi, lo);
    return lo;
  }();
  if (high > kCeilingHigh || (high == kCeilingHigh && low > kCeilingLow)) return false;
  // 积 <= 1e22 < 2^74，商 <= 1e18 < 2^63，一定能装进 64 位。
  uint64_t quotient = 0, remainder = 0;
  if (!divU128ByU64(high, low, static_cast<uint64_t>(kDecimalScalePower), quotient, remainder))
    return false;
  if (quotient > static_cast<uint64_t>(kDecimalMaxUnscaled)) return false;
  out.unscaled = int128FromInt64(negative ? -static_cast<int64_t>(quotient)
                                          : static_cast<int64_t>(quotient));
  return true;
}

/// 定点除法：`(A * 1e4) / B`，向零截断。
///
/// 选向零截断而不是银行家舍入：和 `Int / Int`、`int_from_float` 同一条规则；
/// 误差界单边；业务上的「四舍五入」由 `decimalRound` 显式说出来。
///
/// `|A * 1e4| <= 1e22 < 2^74`，所以 `mulU64` 就够，不需要 128×128 的除法。
inline bool decimalDiv(const DecimalValue &a, const DecimalValue &b, DecimalValue &out) {
  if (int128IsZero(b.unscaled)) return false;
  const bool negative = int128IsNegative(a.unscaled) != int128IsNegative(b.unscaled);
  const uint64_t left = int128MagnitudeU64(a.unscaled);
  const uint64_t right = int128MagnitudeU64(b.unscaled);
  uint64_t high = 0, low = 0;
  mulU64(left, static_cast<uint64_t>(kDecimalScalePower), high, low);
  uint64_t quotient = 0, remainder = 0;
  if (!divU128ByU64(high, low, right, quotient, remainder)) return false;
  // 商可能超过上界：`|A| * 1e4 / |B|` 最大是 1e22 / 1 = 1e22。
  if (quotient > static_cast<uint64_t>(kDecimalMaxUnscaled)) return false;
  out.unscaled = int128FromInt64(negative ? -static_cast<int64_t>(quotient)
                                          : static_cast<int64_t>(quotient));
  return true;
}

inline int decimalCompare(const DecimalValue &a, const DecimalValue &b) {
  return int128Compare(a.unscaled, b.unscaled);
}

/* ==================================================================== */
/* BigInt                                                               */
/* ==================================================================== */

/// 规范化的符号-量值大整数。limbs 没有高位零，零是 `{ sign = 0, limbs = {} }`。
struct BigIntValue {
  int sign = 0;
  std::vector<uint32_t> limbs;  // 小端：limbs[0] 是最低 32 位
};

inline void bigintNormalize(BigIntValue &value) {
  while (!value.limbs.empty() && value.limbs.back() == 0) value.limbs.pop_back();
  if (value.limbs.empty()) value.sign = 0;
  else if (value.sign == 0) value.sign = 1;
}

inline int bigintCompareMagnitude(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
  if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
  for (size_t i = a.size(); i-- > 0;) {
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  }
  return 0;
}

inline std::vector<uint32_t> bigintAddMagnitude(const std::vector<uint32_t> &a,
                                               const std::vector<uint32_t> &b) {
  const size_t count = a.size() > b.size() ? a.size() : b.size();
  std::vector<uint32_t> out(count + 1, 0);
  uint64_t carry = 0;
  for (size_t i = 0; i < count; ++i) {
    const uint64_t left = i < a.size() ? a[i] : 0;
    const uint64_t right = i < b.size() ? b[i] : 0;
    const uint64_t sum = left + right + carry;
    out[i] = static_cast<uint32_t>(sum & 0xffffffffu);
    carry = sum >> 32;
  }
  out[count] = static_cast<uint32_t>(carry);
  return out;
}

/// 前提：`a >= b`（量值）。
inline std::vector<uint32_t> bigintSubMagnitude(const std::vector<uint32_t> &a,
                                               const std::vector<uint32_t> &b) {
  std::vector<uint32_t> out(a.size(), 0);
  int64_t borrow = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    const int64_t left = static_cast<int64_t>(a[i]);
    const int64_t right = (i < b.size() ? static_cast<int64_t>(b[i]) : 0) + borrow;
    if (left < right) {
      out[i] = static_cast<uint32_t>(left + 0x100000000LL - right);
      borrow = 1;
    } else {
      out[i] = static_cast<uint32_t>(left - right);
      borrow = 0;
    }
  }
  return out;
}

inline int bigintCompare(const BigIntValue &a, const BigIntValue &b) {
  if (a.sign != b.sign) return a.sign < b.sign ? -1 : 1;
  const int magnitude = bigintCompareMagnitude(a.limbs, b.limbs);
  return a.sign < 0 ? -magnitude : magnitude;
}

inline BigIntValue bigintAdd(const BigIntValue &a, const BigIntValue &b) {
  BigIntValue out;
  if (a.sign == 0) return b;
  if (b.sign == 0) return a;
  if (a.sign == b.sign) {
    out.limbs = bigintAddMagnitude(a.limbs, b.limbs);
    out.sign = a.sign;
  } else {
    const int order = bigintCompareMagnitude(a.limbs, b.limbs);
    if (order == 0) return BigIntValue{};  // a + (-a) = 0
    if (order > 0) {
      out.limbs = bigintSubMagnitude(a.limbs, b.limbs);
      out.sign = a.sign;
    } else {
      out.limbs = bigintSubMagnitude(b.limbs, a.limbs);
      out.sign = b.sign;
    }
  }
  bigintNormalize(out);
  return out;
}

inline BigIntValue bigintNegate(const BigIntValue &value) {
  BigIntValue out = value;
  out.sign = -out.sign;
  return out;
}

inline BigIntValue bigintSub(const BigIntValue &a, const BigIntValue &b) {
  return bigintAdd(a, bigintNegate(b));
}

/// 教科书式 `O(n·m)`。**明确不做** Karatsuba：验收要的是 100 位数量级，
/// 那是 12 个 limb、144 次 32×32→64 —— 快速乘法会把这一包拖成两包。
inline BigIntValue bigintMul(const BigIntValue &a, const BigIntValue &b) {
  if (a.sign == 0 || b.sign == 0) return BigIntValue{};
  BigIntValue out;
  out.limbs.assign(a.limbs.size() + b.limbs.size(), 0);
  out.sign = a.sign * b.sign;
  for (size_t i = 0; i < a.limbs.size(); ++i) {
    uint64_t carry = 0;
    for (size_t j = 0; j < b.limbs.size(); ++j) {
      // `a[i]*b[j] + out[i+j] + carry` 的最大值 < 2^64，uint64_t 够。
      const uint64_t product = static_cast<uint64_t>(a.limbs[i]) * b.limbs[j] +
                               out.limbs[i + j] + carry;
      out.limbs[i + j] = static_cast<uint32_t>(product & 0xffffffffu);
      carry = product >> 32;
    }
    out.limbs[i + b.limbs.size()] = static_cast<uint32_t>(carry);
  }
  bigintNormalize(out);
  return out;
}

/// Knuth Algorithm D。**不用**重复减法：那是 `O(2^n)`，`2^400 / 3` 跑不完。
/// 商与余数都带符号、向零截断（和 `Int / Int` 一致）。除数为零返回 false。
inline bool bigintDivMod(const BigIntValue &a, const BigIntValue &b,
                         BigIntValue &quotient, BigIntValue &remainder) {
  if (b.sign == 0) return false;
  if (bigintCompareMagnitude(a.limbs, b.limbs) < 0) {
    quotient = BigIntValue{};
    remainder = a;
    return true;
  }
  const size_t n = b.limbs.size();
  const size_t m = a.limbs.size() - n;
  // D1 规范化：左移若干位让除数的最高 limb 的最高位变成 1，D3 估的商位误差 <= 2。
  // shift 的定义（在 limbs.back() 上数前导零）保证除数**不会**因此多出一个 limb：
  // 最高位左移 shift 次之后恰好落在 bit 31，不会进位出去。被除数同移，比例不变，
  // 所以被除数**可能**多出一个 limb —— 那里正好要多留一个位置给 D4。
  int shift = 0;
  for (uint32_t top = b.limbs.back(); (top & 0x80000000u) == 0; top <<= 1) ++shift;
  std::vector<uint32_t> divisor = b.limbs;
  std::vector<uint32_t> dividend = a.limbs;
  for (int s = 0; s < shift; ++s) {
    uint64_t carry = 0;
    for (auto &limb : divisor) {
      const uint64_t next = (static_cast<uint64_t>(limb) << 1) | carry;
      limb = static_cast<uint32_t>(next & 0xffffffffu);
      carry = next >> 32;
    }
    // shift 的定义保证这里恒为 0；留一条断言性的分支，破了就不返回错的商。
    if (carry) return false;
    carry = 0;
    for (auto &limb : dividend) {
      const uint64_t next = (static_cast<uint64_t>(limb) << 1) | carry;
      limb = static_cast<uint32_t>(next & 0xffffffffu);
      carry = next >> 32;
    }
    if (carry) dividend.push_back(static_cast<uint32_t>(carry));
  }
  if (divisor.size() != n) return false;
  if (dividend.size() < a.limbs.size() + 1) dividend.resize(a.limbs.size() + 1, 0);
  std::vector<uint32_t> q(m + 1, 0);
  const uint64_t base = 0x100000000ULL;
  for (size_t j = m + 1; j-- > 0;) {
    // D3 估商（Knuth 4.3.1 Algorithm D 的 qhat）。
    //
    // 只考虑 `n >= 2` 的常规路径：`n == 1` 时 `divisor[n-2]` 会越界，而那种情况
    // 用不着估商——一个 limb 的除数可以直接从上往下算（见循环末尾的特例）。
    uint64_t estimate = 0;
    if (n >= 2) {
      const uint64_t numerator = (static_cast<uint64_t>(dividend[j + n]) << 32) | dividend[j + n - 1];
      estimate = numerator / divisor[n - 1];
      uint64_t rem = numerator % divisor[n - 1];
      // Knuth 的两条修正。第一条：`qhat >= 2^32` 时降下来（被除数高位太大，
      // 说明商位超过一个 limb —— 规范化之后不会发生，防御性保留）。
      while (estimate >= base) {
        --estimate;
        rem += divisor[n - 1];
        if (rem >= base) break;
      }
      // 第二条：`qhat * v[n-2] > rem * b + u[j+n-2]` 时降一。
      // 两边都可能到 2^64 以上，所以用**分半比较**：
      //   qhat * v[n-2] 的上 32 位 = (qhat >> 32) * v[n-2] + …
      // 这里用一次 `mulU64` 拿到真正的 128 位积，再和 `rem * b + u` 比 —— 优雅而且
      // 不会算错（正确性比省两条指令重要）。
      while (true) {
        uint64_t productHigh = 0, productLow = 0;
        mulU64(estimate, divisor[n - 2], productHigh, productLow);
        // 比较 `productHigh:productLow` 与 `0:rem * b + u[j+n-2]`。
        // 右边：`rem < divisor[n-1] <= 2^32-1`，所以 `rem * b + u` 最多 2^64-1 ——
        // 一定能装进 64 位（这是 Knuth 的 D3 的前提，靠 D1 规范化保证）。
        const uint64_t right = (rem << 32) | dividend[j + n - 2];
        if (productHigh == 0 && productLow <= right) break;
        --estimate;
        rem += divisor[n - 1];
        if (rem >= base) break;
      }
    } else {
      // `n == 1`：直接用两个 limb 除一个 limb，不需要估商也不需要修正。
      const uint64_t numerator = (static_cast<uint64_t>(dividend[j + 1]) << 32) | dividend[j];
      estimate = numerator / divisor[0];
      // 商位可能 >= 2^32（当被除数高位 >= 除数时）—— 规范化之后不会，防御性拒绝。
      if (estimate >= base) return false;
    }
    // D4 乘减：dividend[j .. j+n] -= estimate * divisor。
    int64_t borrow = 0;
    uint64_t carry = 0;
    for (size_t i = 0; i < n; ++i) {
      const uint64_t product = estimate * divisor[i] + carry;
      carry = product >> 32;
      const int64_t next = static_cast<int64_t>(dividend[i + j]) -
                           static_cast<int64_t>(product & 0xffffffffu) - borrow;
      if (next < 0) {
        dividend[i + j] = static_cast<uint32_t>(next + 0x100000000LL);
        borrow = 1;
      } else {
        dividend[i + j] = static_cast<uint32_t>(next);
        borrow = 0;
      }
    }
    const int64_t top = static_cast<int64_t>(dividend[j + n]) - static_cast<int64_t>(carry) - borrow;
    if (top < 0) {
      // D6 加回去：估商多了 1。
      dividend[j + n] = static_cast<uint32_t>(top + 0x100000000LL);
      --estimate;
      uint64_t addCarry = 0;
      for (size_t i = 0; i < n; ++i) {
        const uint64_t sum = static_cast<uint64_t>(dividend[i + j]) + divisor[i] + addCarry;
        dividend[i + j] = static_cast<uint32_t>(sum & 0xffffffffu);
        addCarry = sum >> 32;
      }
      dividend[j + n] = static_cast<uint32_t>(static_cast<uint64_t>(dividend[j + n]) + addCarry);
    } else {
      dividend[j + n] = static_cast<uint32_t>(top);
    }
    q[j] = static_cast<uint32_t>(estimate);
  }
  // D8 反规范化余数：右移 shift 位。
  std::vector<uint32_t> rest(dividend.begin(), dividend.begin() + static_cast<std::ptrdiff_t>(n));
  for (int s = 0; s < shift; ++s) {
    uint32_t carry = 0;
    for (size_t k = rest.size(); k-- > 0;) {
      const uint32_t next = (rest[k] >> 1) | (carry << 31);
      carry = rest[k] & 1u;
      rest[k] = next;
    }
  }
  quotient.limbs = std::move(q);
  quotient.sign = a.sign * b.sign;
  bigintNormalize(quotient);
  remainder.limbs = std::move(rest);
  remainder.sign = a.sign;
  bigintNormalize(remainder);
  return true;
}

/// 十进制文本 → BigInt。可选符号 + 十进制数字，整串消费（不 trim、不认 `_`）。
/// `"-0"` 得到 `0`（规范唯一）。空串、只有符号、非数字都失败。
inline bool bigintParse(const char *begin, const char *end, BigIntValue &out) {
  if (begin == end) return false;
  int sign = 1;
  if (*begin == '+' || *begin == '-') {
    sign = *begin == '-' ? -1 : 1;
    ++begin;
    if (begin == end) return false;
  }
  BigIntValue value;
  for (const char *p = begin; p != end; ++p) {
    if (*p < '0' || *p > '9') return false;
    // value = value * 10 + digit
    uint64_t carry = static_cast<uint64_t>(*p - '0');
    for (auto &limb : value.limbs) {
      const uint64_t next = static_cast<uint64_t>(limb) * 10 + carry;
      limb = static_cast<uint32_t>(next & 0xffffffffu);
      carry = next >> 32;
    }
    if (carry) value.limbs.push_back(static_cast<uint32_t>(carry));
  }
  value.sign = sign;
  bigintNormalize(value);
  out = std::move(value);
  return true;
}

/// BigInt → 最短的十进制文本，负号在前，零是 `"0"`。
/// 每轮除一次 `10^9`（一次吐 9 位），不是逐位除 10。
inline std::string bigintFormat(const BigIntValue &value) {
  if (value.sign == 0) return "0";
  std::vector<uint32_t> work = value.limbs;
  std::string digits;
  while (!work.empty()) {
    uint64_t remainder = 0;
    for (size_t i = work.size(); i-- > 0;) {
      const uint64_t current = (remainder << 32) | work[i];
      work[i] = static_cast<uint32_t>(current / 1000000000ULL);
      remainder = current % 1000000000ULL;
    }
    while (!work.empty() && work.back() == 0) work.pop_back();
    for (int i = 0; i < 9; ++i) {
      digits.push_back(static_cast<char>('0' + static_cast<int>(remainder % 10)));
      remainder /= 10;
    }
  }
  while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
  if (value.sign < 0) digits.push_back('-');
  return std::string(digits.rbegin(), digits.rend());
}

}  // namespace numeric
}  // namespace thesis_runtime
