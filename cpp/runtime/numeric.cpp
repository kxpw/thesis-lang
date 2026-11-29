// ROADMAP 7.4 的运行期原语：`Decimal` / `BigInt` / `FloatArray`。
//
// 这一层只做三件事：**上堆**、**边缘检查**（null、长度、越界）、**把失败变成
// 语言里的值**（`Option` / `Result` 的负载，或者陷阱）。算数在 `numeric_ops.h`
// —— 那个文件是纯头文件，前端的 example 常量求值 include 的是同一份。
//
// 三条必须守住的契约（照 `bytes.cpp` 的形状写，它是最近加的类型）：
//   1. 每个 `extern "C"` 入口都先做边界检查，失败走 `thesis_trap`（不下抛异常
//      给 C 调用者）。
//   2. 任何可能抛异常的 C++ 操作（`std::vector` 分配、`std::string`）都包在
//      `boundary` 里，异常一律变成陷阱 —— 和 `bytes.cpp` 的 `boundary` 同一个理由。
//   3. 返回托管指针的函数返回的是**持有一份引用**的对象；调用方接管。
//      不返回所有权的函数（`thesis_format_*`）只借用。

#include "numeric.h"

#include "bytes.h"
#include "float.h"
#include "float_format.h"
#include "hash.h"
#include "memory.h"
#include "numeric_ops.h"
#include "test_report.h"
#include "trap.h"

#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

[[noreturn]] void fail(const char *message) noexcept {
  (void)message;
  thesis_trap("运行时内部错误", nullptr, 0, nullptr);
}

template <class F> auto boundary(F f) noexcept -> decltype(f()) {
  try {
    return f();
  } catch (...) {
    fail("numeric operation failed");
  }
}

/* ---------- Decimal 的转换（运行期表示 ↔ 共享层的 Int128） ---------- */

thesis_runtime::numeric::Int128 toInt128(const ThesisDecimal &value) {
  thesis_runtime::numeric::Int128 out;
  out.lo = value.lo;
  out.hi = value.hi;
  return out;
}

ThesisDecimal fromInt128(const thesis_runtime::numeric::Int128 &value) {
  ThesisDecimal out;
  out.lo = value.lo;
  out.hi = value.hi;
  return out;
}

[[noreturn]] void overflowTrap() noexcept {
  // 定点的溢出是**程序算错了**，不是数据里出现了一个装不下的值：`Decimal` 有
  // 明确的上界，越过它说明这个算法不适合用 4 位小数。和 `Int` 除零同一处理。
  thesis_trap("Decimal 溢出", nullptr, 0, nullptr);
}

/* ---------- BigInt 的载荷读写 ---------- */

const ThesisBigInt *bigintOf(const void *payload) {
  if (!payload) fail("null BigInt");
  const auto *value = static_cast<const ThesisBigInt *>(payload);
  if (value->count < 0 || value->count > (std::numeric_limits<int64_t>::max() - 16) / 4)
    fail("invalid BigInt limb count");
  return value;
}

const uint32_t *bigintLimbs(const ThesisBigInt *value) {
  return reinterpret_cast<const uint32_t *>(value + 1);
}

uint64_t bigintPayloadSize(const ThesisBigInt *value) {
  return static_cast<uint64_t>(sizeof(ThesisBigInt)) +
         static_cast<uint64_t>(value->count) * sizeof(uint32_t);
}

/// 载荷 → 共享层的值。**逐 limb 复制**（共享层用的是 `std::vector`，
/// 运行期用的是紧凑载荷；两者刻意不共用内存布局——一个要可增长，一个要一条
/// `free` 收工）。
thesis_runtime::numeric::BigIntValue readBigInt(const void *payload) {
  const ThesisBigInt *value = bigintOf(payload);
  thesis_runtime::numeric::BigIntValue out;
  out.sign = static_cast<int>(value->sign);
  out.limbs.assign(bigintLimbs(value), bigintLimbs(value) + value->count);
  return out;
}

// count is the exact normalized length, including zero for a zero value.
ThesisBigInt *allocBigInt(int64_t sign, int64_t count) {
  const uint64_t bytes = sizeof(ThesisBigInt) + static_cast<uint64_t>(count) * sizeof(uint32_t);
  auto *payload = static_cast<ThesisBigInt *>(thesis_alloc(THESIS_HEAP_BIGINT, bytes));
  payload->count = count;
  payload->sign = count ? sign : 0;
  return payload;
}

ThesisBigInt *bigintFromMagnitude(int64_t sign, uint64_t magnitude) {
  const uint32_t high = static_cast<uint32_t>(magnitude >> 32);
  auto *payload = allocBigInt(sign, high ? 2 : magnitude != 0);
  auto *limbs = reinterpret_cast<uint32_t *>(payload + 1);
  if (magnitude) limbs[0] = static_cast<uint32_t>(magnitude);
  if (high) limbs[1] = high;
  return payload;
}

uint64_t bigintSize(const void *payload) {
  return bigintPayloadSize(bigintOf(payload));
}

/// 小整数的 limb 缓冲：热路径（Int 构造、加减、25 位以内的乘法）用栈，
/// 超过 64 个 limb 才退到 vector。避免每次 BigInt 运算都读进/写出两个
/// `std::vector`，那是 `bigint_compare` / `bigint_add` 之前的主要开销。
struct LimbBuffer {
  uint32_t stack[64];
  std::vector<uint32_t> heap;
  uint32_t *data = stack;
  explicit LimbBuffer(size_t count) {
    if (count > 64) {
      heap.resize(count);
      data = heap.data();
    }
  }
};

/// 规范化（去掉高位零，零的 sign 归 0）后分配一个**精确大小**的载荷。
void *writeBigIntRaw(int64_t sign, const uint32_t *limbs, int64_t count) {
  while (count > 0 && limbs[count - 1] == 0) --count;
  if (count == 0) sign = 0;
  else if (sign == 0) sign = 1;
  auto *payload = allocBigInt(sign, count);
  if (count)
    std::memcpy(reinterpret_cast<uint32_t *>(payload + 1), limbs,
                static_cast<size_t>(count) * sizeof(uint32_t));
  return payload;
}

void *writeBigInt(const thesis_runtime::numeric::BigIntValue &value) {
  return writeBigIntRaw(value.sign, value.limbs.data(), static_cast<int64_t>(value.limbs.size()));
}

int compareBigIntMagnitude(const ThesisBigInt *a, const ThesisBigInt *b) {
  if (a->count != b->count) return a->count < b->count ? -1 : 1;
  const uint32_t *left = bigintLimbs(a);
  const uint32_t *right = bigintLimbs(b);
  for (int64_t i = a->count; i-- > 0;) {
    if (left[i] != right[i]) return left[i] < right[i] ? -1 : 1;
  }
  return 0;
}

int compareBigIntPayload(const ThesisBigInt *a, const ThesisBigInt *b) {
  if (a->sign != b->sign) return a->sign < b->sign ? -1 : 1;
  if (a == b || a->sign == 0) return 0;
  const int magnitude = compareBigIntMagnitude(a, b);
  return a->sign < 0 ? -magnitude : magnitude;
}

/// `a ± b`，直接在紧凑载荷上算。`subtract` 为真时把 b 的符号取反。
void *bigintAddPayload(const ThesisBigInt *a, const ThesisBigInt *b, bool subtract) {
  const int signA = static_cast<int>(a->sign);
  const int signB = subtract ? -static_cast<int>(b->sign) : static_cast<int>(b->sign);
  if (signA == 0) return writeBigIntRaw(signB, bigintLimbs(b), b->count);
  if (signB == 0) return writeBigIntRaw(signA, bigintLimbs(a), a->count);
  if (a->count == 1 && b->count == 1) {
    const uint64_t x = bigintLimbs(a)[0], y = bigintLimbs(b)[0];
    if (signA == signB) return bigintFromMagnitude(signA, x + y);
    return x >= y ? bigintFromMagnitude(signA, x - y) : bigintFromMagnitude(signB, y - x);
  }
  if (signA == signB) {
    const int64_t count = (a->count > b->count ? a->count : b->count);
    LimbBuffer out(static_cast<size_t>(count) + 1);
    uint64_t carry = 0;
    for (int64_t i = 0; i < count; ++i) {
      const uint64_t left = i < a->count ? bigintLimbs(a)[i] : 0;
      const uint64_t right = i < b->count ? bigintLimbs(b)[i] : 0;
      const uint64_t sum = left + right + carry;
      out.data[i] = static_cast<uint32_t>(sum & 0xffffffffu);
      carry = sum >> 32;
    }
    out.data[count] = static_cast<uint32_t>(carry);
    return writeBigIntRaw(signA, out.data, count + 1);
  }
  const int order = compareBigIntMagnitude(a, b);
  if (order == 0) return writeBigIntRaw(0, nullptr, 0);
  const ThesisBigInt *larger = order > 0 ? a : b;
  const ThesisBigInt *smaller = order > 0 ? b : a;
  // `signB` 可能已经被 `subtract` 取反；结果符号必须用**有效符号**，
  // 不能回读 `larger->sign`（1 - 1000 的结果是 -999，不是 999）。
  const int resultSign = order > 0 ? signA : signB;
  LimbBuffer out(static_cast<size_t>(larger->count));
  int64_t borrow = 0;
  for (int64_t i = 0; i < larger->count; ++i) {
    const int64_t left = bigintLimbs(larger)[i];
    const int64_t right = (i < smaller->count ? bigintLimbs(smaller)[i] : 0) + borrow;
    if (left < right) {
      out.data[i] = static_cast<uint32_t>(left + 0x100000000LL - right);
      borrow = 1;
    } else {
      out.data[i] = static_cast<uint32_t>(left - right);
      borrow = 0;
    }
  }
  return writeBigIntRaw(resultSign, out.data, larger->count);
}

void *bigintMulPayload(const ThesisBigInt *a, const ThesisBigInt *b) {
  if (a->sign == 0 || b->sign == 0) return writeBigIntRaw(0, nullptr, 0);
  if (a->count == 1 && b->count == 1)
    return bigintFromMagnitude(a->sign * b->sign, static_cast<uint64_t>(bigintLimbs(a)[0]) * bigintLimbs(b)[0]);
  const int64_t count = a->count + b->count;
  LimbBuffer out(static_cast<size_t>(count));
  std::memset(out.data, 0, static_cast<size_t>(count) * sizeof(uint32_t));
  for (int64_t i = 0; i < a->count; ++i) {
    uint64_t carry = 0;
    for (int64_t j = 0; j < b->count; ++j) {
      const uint64_t product =
          static_cast<uint64_t>(bigintLimbs(a)[i]) * bigintLimbs(b)[j] + out.data[i + j] + carry;
      out.data[i + j] = static_cast<uint32_t>(product & 0xffffffffu);
      carry = product >> 32;
    }
    out.data[i + b->count] = static_cast<uint32_t>(carry);
  }
  return writeBigIntRaw(a->sign * b->sign, out.data, count);
}

/// 小操作数的除法快速路径：被除数 <= 4 limbs（<=128 位）、除数 <= 2 limbs
/// （<=64 位）时，直接拼成 128/64 走硬件除法，不再为 Knuth D 复制
/// divisor/dividend/q 三个 vector。商装不进 64 位时返回 false，交给通用路径。
void *bigintDivModSmall(const ThesisBigInt *a, const ThesisBigInt *b,
                        bool wantRemainder) {
  if (a->count > 4 || b->count > 2) return nullptr;
  if (a->sign == 0) return bigintFromMagnitude(0, 0);
  const uint32_t *left = bigintLimbs(a);
  const uint32_t *right = bigintLimbs(b);
  uint64_t lo = 0, hi = 0, divisor = 0;
  if (a->count > 0) lo = left[0];
  if (a->count > 1) lo |= static_cast<uint64_t>(left[1]) << 32;
  if (a->count > 2) hi = left[2];
  if (a->count > 3) hi |= static_cast<uint64_t>(left[3]) << 32;
  if (b->count > 0) divisor = right[0];
  if (b->count > 1) divisor |= static_cast<uint64_t>(right[1]) << 32;
  uint64_t quotient = 0, remainder = 0;
  if (!thesis_runtime::numeric::divU128ByU64(hi, lo, divisor, quotient, remainder))
    return nullptr;
  return wantRemainder ? bigintFromMagnitude(a->sign, remainder)
                       : bigintFromMagnitude(a->sign * b->sign, quotient);
}

void *bigintNegatePayload(const ThesisBigInt *value) {
  if (value->sign == 0) return writeBigIntRaw(0, nullptr, 0);
  return writeBigIntRaw(-value->sign, bigintLimbs(value), value->count);
}

// Render small values into a stack buffer. Larger values divide a single
// scratch copy into base-1e9 chunks and emit digits from the buffer end.
// Both consumers read the range synchronously, before it leaves scope.
template <class F> auto formatBigInt(const ThesisBigInt *value, F consume) {
  const uint32_t *limbs = bigintLimbs(value);
  if (value->count <= 2) {
    uint64_t magnitude = value->count ? limbs[0] : 0;
    if (value->count == 2) magnitude |= static_cast<uint64_t>(limbs[1]) << 32;
    char buf[22]; // sign, 20 digits, terminator
    char *first = buf;
    if (value->sign < 0) *first++ = '-';
    char *end = std::to_chars(first, buf + sizeof(buf) - 1, magnitude).ptr;
    *end = '\0';
    return consume(buf, end - buf);
  }
  const size_t count = static_cast<size_t>(value->count);
  std::string text;
  if (count > (text.max_size() - 1) / 10) fail("BigInt text too long");
  text.resize(1 + count * 10);  // each binary limb adds < 10 decimal digits
  char *end = text.data() + text.size();
  char *p = end;
  LimbBuffer work(count);
  std::memcpy(work.data, limbs, count * sizeof(*limbs));
  size_t used = count;
  while (used) {
    uint64_t remainder = 0;
    for (size_t i = used; i-- > 0;) {
      const uint64_t current = (remainder << 32) | work.data[i];
      work.data[i] = static_cast<uint32_t>(current / 1000000000u);
      remainder = current % 1000000000u;
    }
    while (used && !work.data[used - 1]) --used;
    for (int i = 0; i < 9; ++i) {
      *--p = static_cast<char>('0' + remainder % 10);
      remainder /= 10;
      if (!used && !remainder) break;
    }
  }
  if (value->sign < 0) *--p = '-';
  return consume(p, end - p);
}

/* ---------- FloatArray 的载荷读写 ---------- */

const ThesisFloatArray *floatarrayOf(const void *payload) {
  if (!payload) fail("null FloatArray");
  const auto *value = static_cast<const ThesisFloatArray *>(payload);
  if (value->count < 0 || value->capacity < value->count ||
      static_cast<uint64_t>(value->capacity) >
          (std::numeric_limits<uint64_t>::max() - sizeof(ThesisFloatArray)) / sizeof(double))
    fail("invalid FloatArray length");
  return value;
}

const double *floatarrayItems(const ThesisFloatArray *value) {
  return reinterpret_cast<const double *>(value + 1);
}

double *floatarrayItems(ThesisFloatArray *value) {
  return reinterpret_cast<double *>(value + 1);
}

uint64_t floatarrayPayloadSize(const ThesisFloatArray *value) {
  return sizeof(ThesisFloatArray) +
         static_cast<uint64_t>(value->capacity) * sizeof(double);
}

uint64_t floatarraySize(const void *payload) {
  return floatarrayPayloadSize(floatarrayOf(payload));
}

}  // namespace

extern const ThesisHeapTypeInfo thesis_bigint_heap_type{0, bigintSize, nullptr, nullptr};
// `visit == nullptr` 是必须的，不是省事：`memory.cpp` 的 `drain` 只在这一支非空时
// 遍历 RC 边。limbs 和 items 里没有指针，给了 `visit` 就会把数值当指针读。
extern const ThesisHeapTypeInfo thesis_floatarray_heap_type{0, floatarraySize, nullptr, nullptr};

/* ==================================================================== */
/* Decimal                                                              */
/* ==================================================================== */

extern "C" int64_t thesis_decimal_parse(const void *text, ThesisDecimal *out) noexcept {
  return boundary([&] {
    if (!out) fail("null Decimal destination");
    const char *begin = thesis_text_data(text);
    const char *end = begin + thesis_text_byte_length(text);
    using namespace thesis_runtime::numeric;
    // Up to 14 characters (including sign and dot): even with four
    // padding zeros the magnitude is below the 10^18 scaled limit.
    if (end - begin <= 14) {
      bool negative = false;
      if (begin != end && (*begin == '+' || *begin == '-')) negative = *begin++ == '-';
      int64_t magnitude = 0;
      const char *firstDigit = begin;
      while (begin != end && *begin >= '0' && *begin <= '9')
        magnitude = magnitude * 10 + (*begin++ - '0');
      bool hasWhole = begin != firstDigit;
      int places = 0;
      if (begin != end && *begin == '.') {
        ++begin;
        while (begin != end && *begin >= '0' && *begin <= '9' && places < kDecimalScale) {
          magnitude = magnitude * 10 + (*begin++ - '0');
          ++places;
        }
      }
      if (begin != end || (!hasWhole && !places)) return int64_t{0};
      while (places++ < kDecimalScale) magnitude *= 10;
      *out = fromInt128(int128FromInt64(negative ? -magnitude : magnitude));
      return int64_t{1};
    }
    DecimalValue parsed;
    if (!decimalParse(begin, end, parsed)) return int64_t{0};
    *out = fromInt128(parsed.unscaled);
    return int64_t{1};
  });
}

extern "C" int64_t thesis_decimal_from_int(int64_t value, ThesisDecimal *out) noexcept {
  return boundary([&] {
    if (!out) fail("null Decimal destination");
    thesis_runtime::numeric::DecimalValue converted;
    if (!thesis_runtime::numeric::decimalFromInt(value, converted)) return int64_t{0};
    *out = fromInt128(converted.unscaled);
    return int64_t{1};
  });
}

extern "C" int64_t thesis_decimal_to_int(const ThesisDecimal *value, int64_t *out) noexcept {
  return boundary([&] {
    if (!out || !value) fail("null Decimal or Int destination");
    thesis_runtime::numeric::DecimalValue source;
    source.unscaled = toInt128(*value);
    return thesis_runtime::numeric::decimalToInt(source, *out) ? int64_t{1} : int64_t{0};
  });
}

extern "C" void *thesis_text_from_decimal(const ThesisDecimal *value) noexcept {
  return boundary([&]() -> void * {
    if (!value) fail("null Decimal");
    thesis_runtime::numeric::DecimalValue source;
    source.unscaled = toInt128(*value);
    const std::string text = thesis_runtime::numeric::decimalFormat(source);
    return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
  });
}

extern "C" void thesis_format_decimal(void *sink, const ThesisDecimal *value) noexcept {
  boundary([&] {
    if (!value) fail("null Decimal");
    thesis_runtime::numeric::DecimalValue source;
    source.unscaled = toInt128(*value);
    const std::string text = thesis_runtime::numeric::decimalFormat(source);
    thesis_format_raw(sink, text.c_str());
  });
}

extern "C" void thesis_decimal_add(const ThesisDecimal *a, const ThesisDecimal *b, ThesisDecimal *out) noexcept {
  boundary([&] {
    thesis_runtime::numeric::DecimalValue left, right, result;
    left.unscaled = toInt128(*a);
    right.unscaled = toInt128(*b);
    if (!thesis_runtime::numeric::decimalAdd(left, right, result)) overflowTrap();
    *out = fromInt128(result.unscaled);
  });
}

extern "C" void thesis_decimal_sub(const ThesisDecimal *a, const ThesisDecimal *b, ThesisDecimal *out) noexcept {
  boundary([&] {
    thesis_runtime::numeric::DecimalValue left, right, result;
    left.unscaled = toInt128(*a);
    right.unscaled = toInt128(*b);
    if (!thesis_runtime::numeric::decimalSub(left, right, result)) overflowTrap();
    *out = fromInt128(result.unscaled);
  });
}

extern "C" void thesis_decimal_mul(const ThesisDecimal *a, const ThesisDecimal *b, ThesisDecimal *out) noexcept {
  boundary([&] {
    thesis_runtime::numeric::DecimalValue left, right, result;
    left.unscaled = toInt128(*a);
    right.unscaled = toInt128(*b);
    const uint64_t x = thesis_runtime::numeric::int128MagnitudeU64(left.unscaled);
    const uint64_t y = thesis_runtime::numeric::int128MagnitudeU64(right.unscaled);
    if (((x | y) >> 32) == 0) {
      // Product fits in uint64_t and the scaled result is < 2e15.
      const auto scaled = static_cast<int64_t>((x * y) / thesis_runtime::numeric::kDecimalScalePower);
      const bool negative = (a->hi < 0) != (b->hi < 0);
      *out = fromInt128(thesis_runtime::numeric::int128FromInt64(negative ? -scaled : scaled));
      return;
    }
    if (!thesis_runtime::numeric::decimalMul(left, right, result)) overflowTrap();
    *out = fromInt128(result.unscaled);
  });
}

extern "C" void thesis_decimal_div(const ThesisDecimal *a, const ThesisDecimal *b, ThesisDecimal *out) noexcept {
  boundary([&] {
    thesis_runtime::numeric::DecimalValue left, right, result;
    left.unscaled = toInt128(*a);
    right.unscaled = toInt128(*b);
    if (thesis_runtime::numeric::int128IsZero(right.unscaled)) {
      // 除零和 `Int` 一样是陷阱：`Decimal` 没有 inf/NaN，那正是它存在的理由。
      thesis_trap("除以零", nullptr, 0, nullptr);
    }
    if (!thesis_runtime::numeric::decimalDiv(left, right, result)) overflowTrap();
    *out = fromInt128(result.unscaled);
  });
}

extern "C" void thesis_decimal_negate(const ThesisDecimal *value, ThesisDecimal *out) noexcept {
  thesis_runtime::numeric::DecimalValue source;
  source.unscaled = toInt128(*value);
  *out = fromInt128(thesis_runtime::numeric::decimalNegate(source).unscaled);
}

extern "C" int64_t thesis_decimal_compare(const ThesisDecimal *a, const ThesisDecimal *b) noexcept {
  thesis_runtime::numeric::DecimalValue left, right;
  left.unscaled = toInt128(*a);
  right.unscaled = toInt128(*b);
  return thesis_runtime::numeric::decimalCompare(left, right);
}

extern "C" void thesis_decimal_round(const ThesisDecimal *value, int64_t places, ThesisDecimal *out) noexcept {
  thesis_runtime::numeric::DecimalValue source;
  source.unscaled = toInt128(*value);
  *out = fromInt128(thesis_runtime::numeric::decimalRound(source, places).unscaled);
}

/* ==================================================================== */
/* BigInt                                                               */
/* ==================================================================== */

extern "C" void *thesis_bigint_from_int(int64_t value) noexcept {
  return boundary([&]() -> void * {
    const uint64_t bits = static_cast<uint64_t>(value);
    return bigintFromMagnitude(value < 0 ? -1 : 1, value < 0 ? uint64_t{0} - bits : bits);
  });
}

extern "C" void *thesis_bigint_from_text(const void *text) noexcept {
  return boundary([&]() -> void * {
    const char *begin = thesis_text_data(text);
    const char *end = begin + thesis_text_byte_length(text);
    if (begin == end) return nullptr;
    const int sign = *begin == '-' ? -1 : 1;
    if (*begin == '-' || *begin == '+') ++begin;
    if (begin == end) return nullptr;
    while (begin != end && *begin == '0') ++begin;
    if (begin == end) return bigintFromMagnitude(0, 0);
    if (end - begin <= 19) {
      uint64_t magnitude = 0;
      auto parsed = std::from_chars(begin, end, magnitude);
      return parsed.ptr == end && parsed.ec == std::errc{} ? bigintFromMagnitude(sign, magnitude) : nullptr;
    }
    // One multiply-add per nine decimal digits. Each base-1e9 chunk
    // contributes at most one base-2^32 limb. Validate before reserving.
    for (const char *p = begin; p != end; ++p)
      if (*p < '0' || *p > '9') return nullptr;
    const size_t digits = static_cast<size_t>(end - begin);
    LimbBuffer work(1 + (digits - 1) / 9);
    size_t used = 0;
    size_t chunkSize = 1 + (digits - 1) % 9;
    while (begin != end) {
      uint64_t carry = 0;
      for (size_t i = 0; i < chunkSize; ++i) carry = carry * 10 + (*begin++ - '0');
      for (size_t i = 0; i < used; ++i) {
        carry += static_cast<uint64_t>(work.data[i]) * 1000000000u;
        work.data[i] = static_cast<uint32_t>(carry);
        carry >>= 32;
      }
      if (carry) work.data[used++] = static_cast<uint32_t>(carry);
      chunkSize = 9;
    }
    return writeBigIntRaw(sign, work.data, static_cast<int64_t>(used));
  });
}

extern "C" void *thesis_text_from_bigint(const void *value) noexcept {
  return boundary([&]() -> void * {
    return formatBigInt(bigintOf(value), [](const char *text, int64_t length) {
      return thesis_text_from_utf8(text, length);
    });
  });
}

extern "C" void thesis_format_bigint(void *sink, const void *value) noexcept {
  boundary([&] {
    formatBigInt(bigintOf(value), [&](const char *text, int64_t) {
      thesis_format_raw(sink, text);
    });
  });
}

extern "C" int64_t thesis_bigint_compare(const void *a, const void *b) noexcept {
  // 纯比较，不分配也不抛：不套 boundary，省掉 try/catch 的固定成本。
  return static_cast<int64_t>(compareBigIntPayload(bigintOf(a), bigintOf(b)));
}

extern "C" int64_t thesis_bigint_equal(const void *a, const void *b) noexcept {
  // 表示规范唯一，所以「相等」就是「符号和 limb 序列都一样」——
  // `compareBigIntPayload` 的 0 分支正好是它。
  return compareBigIntPayload(bigintOf(a), bigintOf(b)) == 0 ? int64_t{1} : int64_t{0};
}

extern "C" uint64_t thesis_bigint_hash(const void *value) noexcept {
  const ThesisBigInt *big = bigintOf(value);
  const uint64_t limbs = thesis_runtime::hash::bytes(
      bigintLimbs(big), static_cast<size_t>(big->count) * sizeof(uint32_t));
  return thesis_runtime::hash::word(limbs ^ static_cast<uint64_t>(big->sign));
}

extern "C" void *thesis_bigint_add(const void *a, const void *b) noexcept {
  return boundary([&]() -> void * {
    return bigintAddPayload(bigintOf(a), bigintOf(b), false);
  });
}

extern "C" void *thesis_bigint_sub(const void *a, const void *b) noexcept {
  return boundary([&]() -> void * {
    return bigintAddPayload(bigintOf(a), bigintOf(b), true);
  });
}

extern "C" void *thesis_bigint_mul(const void *a, const void *b) noexcept {
  return boundary([&]() -> void * {
    return bigintMulPayload(bigintOf(a), bigintOf(b));
  });
}

extern "C" void *thesis_bigint_negate(const void *value) noexcept {
  return boundary([&]() -> void * {
    return bigintNegatePayload(bigintOf(value));
  });
}

extern "C" void *thesis_bigint_div(const void *a, const void *b, int64_t *divideByZero) noexcept {
  return boundary([&]() -> void * {
    if (!divideByZero) fail("null BigInt division status");
    *divideByZero = 0;
    const ThesisBigInt *left = bigintOf(a);
    const ThesisBigInt *right = bigintOf(b);
    if (right->sign == 0) {
      *divideByZero = 1;
      return nullptr;
    }
    if (void *q = bigintDivModSmall(left, right, false)) return q;
    thesis_runtime::numeric::BigIntValue q, r;
    if (!thesis_runtime::numeric::bigintDivMod(readBigInt(a), readBigInt(b), q, r)) {
      *divideByZero = 1;
      return nullptr;
    }
    return writeBigInt(q);
  });
}

extern "C" void *thesis_bigint_rem(const void *a, const void *b, int64_t *divideByZero) noexcept {
  return boundary([&]() -> void * {
    if (!divideByZero) fail("null BigInt division status");
    *divideByZero = 0;
    const ThesisBigInt *left = bigintOf(a);
    const ThesisBigInt *right = bigintOf(b);
    if (right->sign == 0) {
      *divideByZero = 1;
      return nullptr;
    }
    if (void *r = bigintDivModSmall(left, right, true)) return r;
    thesis_runtime::numeric::BigIntValue q, r;
    if (!thesis_runtime::numeric::bigintDivMod(readBigInt(a), readBigInt(b), q, r)) {
      *divideByZero = 1;
      return nullptr;
    }
    return writeBigInt(r);
  });
}

extern "C" int64_t thesis_bigint_to_int(const void *value, int64_t *out) noexcept {
  return boundary([&] {
    if (!out) fail("null Int destination");
    const ThesisBigInt *source = bigintOf(value);
    // 装进 i64 的判据：量值 < 2^63（负数可以到 2^63）。
    // limb 数多于 2 时一定超范围；等于 2 时要看具体位。
    if (source->count > 2) return int64_t{0};
    const uint32_t *limbs = bigintLimbs(source);
    uint64_t magnitude = 0;
    if (source->count == 2) {
      magnitude = (static_cast<uint64_t>(limbs[1]) << 32) | limbs[0];
    } else if (source->count == 1) {
      magnitude = limbs[0];
    }
    const uint64_t limit = source->sign < 0 ? 9223372036854775808ULL : 9223372036854775807ULL;
    if (magnitude > limit) return int64_t{0};
    if (source->sign < 0) {
      *out = magnitude == 9223372036854775808ULL ? std::numeric_limits<int64_t>::min()
                                                 : -static_cast<int64_t>(magnitude);
    } else {
      *out = static_cast<int64_t>(magnitude);
    }
    return int64_t{1};
  });
}

/* ==================================================================== */
/* FloatArray                                                           */
/* ==================================================================== */

extern "C" void *thesis_floatarray_new(int64_t count, double fill) noexcept {
  return boundary([&]() -> void * {
    // `count < 0` 视为 0（和 `floatarray_slice` 的夹取一致：负数不是错误，
    // 是「没有元素」）。
    if (count < 0) count = 0;
    // 空数组也保留一格：发射器对 `floatarray_get` 用「夹紧下标 + 无条件加载」
    // 的标量快路径（和 `list_get` 同形），会读到 items[0] 再 select 成 None。
    // capacity=1 让这次读落在分配内；count 仍是 0，`len` 和切片语义不变。
    const int64_t capacity = count > 0 ? count : 1;
    if (static_cast<uint64_t>(capacity) >
        (std::numeric_limits<uint64_t>::max() - sizeof(ThesisFloatArray)) / sizeof(double))
      fail("FloatArray length overflow");
    const uint64_t bytes = sizeof(ThesisFloatArray) + static_cast<uint64_t>(capacity) * sizeof(double);
    auto *array = static_cast<ThesisFloatArray *>(thesis_alloc(THESIS_HEAP_FLOATARRAY, bytes));
    array->count = count;
    array->capacity = capacity;
    double *items = floatarrayItems(array);
    for (int64_t i = 0; i < count; ++i) items[i] = fill;
    if (count == 0) items[0] = fill;
    return array;
  });
}

extern "C" void *thesis_floatarray_from_list(const void *list) noexcept {
  return boundary([&]() -> void * {
    if (!list) fail("null List");
    // List 载荷头：`{ i64 count, i64 capacity }`，元素从 +16 开始（memory.h）。
    const int64_t count = *static_cast<const int64_t *>(list);
    if (count < 0) fail("invalid List length");
    const auto *source = reinterpret_cast<const double *>(static_cast<const char *>(list) + 16);
    void *array = thesis_floatarray_new(count, 0.0);
    std::memcpy(floatarrayItems(static_cast<ThesisFloatArray *>(array)), source,
                static_cast<size_t>(count) * sizeof(double));
    return array;
  });
}

extern "C" void *thesis_floatarray_to_list_typed(const void *array, uint32_t heap_type,
                                                 int64_t stride) noexcept {
  return boundary([&]() -> void * {
    const ThesisFloatArray *source = floatarrayOf(array);
    if (stride != static_cast<int64_t>(sizeof(double))) fail("FloatArray list stride must be 8");
    // 列表的元素堆类型编号只有发射器知道（它按元素类型分配），所以由调用方传进来
    // —— 和 `thesis_list_append_take` 同一个形状。
    if (source->count == 0) return thesis_empty_list();
    auto *list = static_cast<ThesisListPayload *>(
        thesis_list_alloc(heap_type, source->count, static_cast<int64_t>(sizeof(double))));
    std::memcpy(reinterpret_cast<char *>(list) + sizeof(ThesisListPayload),
                floatarrayItems(source), static_cast<size_t>(source->count) * sizeof(double));
    list->count = source->count;
    return list;
  });
}

extern "C" int64_t thesis_floatarray_len(const void *array) noexcept {
  return boundary([&] { return floatarrayOf(array)->count; });
}

extern "C" int64_t thesis_floatarray_get(const void *array, int64_t index, double *out) noexcept {
  return boundary([&] {
    if (!out) fail("null Float destination");
    const ThesisFloatArray *source = floatarrayOf(array);
    if (index < 0 || index >= source->count) return int64_t{0};
    *out = floatarrayItems(source)[index];
    return int64_t{1};
  });
}

extern "C" void *thesis_floatarray_set_take(void *array, int64_t index, double value) noexcept {
  // 热路径不套 boundary：原地写和越界返回都不做可能抛异常的 C++ 操作。
  // 旧实现每次写都要经过 try/catch + 完整长度校验，而唯一持有者的写入
  // 只该是一次引用计数检查和一次 store。
  const ThesisFloatArray *source = floatarrayOf(array);
  // 越界：原样返回（不陷阱）。「越界是 bug」由调用方在 `i < len` 上判 ——
  // 一个纯函数不该因为调用者算错下标就杀掉整个进程。
  if (index < 0 || index >= source->count) return array;
  // 唯一持有者：原地写，不拷贝（1.8 对 `List` 的「不慢」是同一条保证）。
  if (thesis_is_unique(array)) {
    floatarrayItems(static_cast<ThesisFloatArray *>(array))[index] = value;
    return array;
  }
  // 共享：复制一份再改。
  void *copy = thesis_floatarray_new(source->count, 0.0);
  std::memcpy(floatarrayItems(static_cast<ThesisFloatArray *>(copy)),
              floatarrayItems(source), static_cast<size_t>(source->count) * sizeof(double));
  floatarrayItems(static_cast<ThesisFloatArray *>(copy))[index] = value;
  thesis_release(array);
  return copy;
}

extern "C" void *thesis_floatarray_slice(const void *array, int64_t begin, int64_t end) noexcept {
  return boundary([&]() -> void * {
    const ThesisFloatArray *source = floatarrayOf(array);
    // 和 `list_slice` / `text_slice` 同一套夹取规则。
    if (begin < 0) begin = 0;
    if (end < 0) end = 0;
    if (begin > source->count) begin = source->count;
    if (end > source->count) end = source->count;
    if (end < begin) end = begin;
    void *out = thesis_floatarray_new(end - begin, 0.0);
    std::memcpy(floatarrayItems(static_cast<ThesisFloatArray *>(out)),
                floatarrayItems(source) + begin, static_cast<size_t>(end - begin) * sizeof(double));
    return out;
  });
}

extern "C" double thesis_float_sqrt(double value) noexcept { return std::sqrt(value); }
extern "C" double thesis_float_sin(double value) noexcept { return std::sin(value); }
extern "C" double thesis_float_cos(double value) noexcept { return std::cos(value); }
extern "C" double thesis_float_tan(double value) noexcept { return std::tan(value); }
extern "C" double thesis_float_log(double value) noexcept { return std::log(value); }
extern "C" double thesis_float_exp(double value) noexcept { return std::exp(value); }
extern "C" double thesis_float_floor(double value) noexcept { return std::floor(value); }
extern "C" double thesis_float_ceil(double value) noexcept { return std::ceil(value); }
extern "C" double thesis_float_round(double value) noexcept { return std::round(value); }
extern "C" double thesis_float_abs(double value) noexcept { return std::fabs(value); }
extern "C" double thesis_float_pow(double base, double exponent) noexcept {
  return std::pow(base, exponent);
}

extern "C" double thesis_floatarray_sum(const void *array) noexcept {
  return boundary([&] {
    const ThesisFloatArray *source = floatarrayOf(array);
    const double *items = floatarrayItems(source);
    // 从左到右顺序累加，**不做**两两归约、不做 Kahan：每一步都是确定的
    // binary64 运算，换算法就换答案，而 example 要钉住的是确定的答案。
    double total = 0.0;
    for (int64_t i = 0; i < source->count; ++i) total += items[i];
    return total;
  });
}

extern "C" double thesis_floatarray_mean(const void *array) noexcept {
  return boundary([&] {
    const ThesisFloatArray *source = floatarrayOf(array);
    if (source->count == 0) return 0.0;  // 和 1.7 的 `mean` 一致
    double total = 0.0;
    const double *items = floatarrayItems(source);
    for (int64_t i = 0; i < source->count; ++i) total += items[i];
    return total / static_cast<double>(source->count);
  });
}

/// `FloatArray` 的结构文本（`floatarray[1, 2.5]`）。`println` 和 example 的
/// 打印共用这一个函数，所以两处的格式**不可能**分叉。
std::string floatarrayText(const ThesisFloatArray *source) {
  const double *items = floatarrayItems(source);
  std::string out = "floatarray[";
  for (int64_t i = 0; i < source->count; ++i) {
    if (i) out += ", ";
    // 和 `thesis_format_float` 同一个格式化（最短可往返）。
    out += thesis_runtime::formatFloat(items[i]);
  }
  out += "]";
  return out;
}

extern "C" void thesis_format_floatarray(void *sink, const void *array) noexcept {
  boundary([&] {
    const std::string text = floatarrayText(floatarrayOf(array));
    thesis_format_raw(sink, text.c_str());
  });
}

extern "C" void *thesis_text_from_floatarray(const void *array) noexcept {
  return boundary([&]() -> void * {
    const std::string text = floatarrayText(floatarrayOf(array));
    return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
  });
}

extern "C" void *thesis_floatarray_bytes_view(const void *array) noexcept {
  return boundary([&]() -> void * {
    const ThesisFloatArray *source = floatarrayOf(array);
    // **零拷贝**：返回一个只读 `Bytes` 视图，数据指针就是数组的元素区。
    // 视图 retain 数组作为 owner；对原数组的 `floatarray_set` 会看到 refs > 1
    // 并走写时复制，所以视图内容不会被原地改写。`cblas_dgemm` 的 `C` 是输出
    // 参数，仍然需要可写视图；语言里的 `floatarray_bytes_view` 契约是只读。
    return thesis_bytes_view(reinterpret_cast<const char *>(floatarrayItems(source)),
                             source->count * static_cast<int64_t>(sizeof(double)),
                             const_cast<void *>(array));
  });
}
