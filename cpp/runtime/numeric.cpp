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
#include "memory.h"
#include "numeric_ops.h"
#include "test_report.h"
#include "trap.h"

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

/// 共享层的值 → **新分配的**托管载荷。
void *writeBigInt(const thesis_runtime::numeric::BigIntValue &value) {
  thesis_runtime::numeric::BigIntValue normalized = value;
  thesis_runtime::numeric::bigintNormalize(normalized);
  const uint64_t bytes = sizeof(ThesisBigInt) +
      static_cast<uint64_t>(normalized.limbs.size()) * sizeof(uint32_t);
  auto *payload = static_cast<ThesisBigInt *>(thesis_alloc(THESIS_HEAP_BIGINT, bytes));
  payload->count = static_cast<int64_t>(normalized.limbs.size());
  payload->sign = normalized.sign;
  if (!normalized.limbs.empty())
    std::memcpy(reinterpret_cast<uint32_t *>(payload + 1), normalized.limbs.data(),
                normalized.limbs.size() * sizeof(uint32_t));
  return payload;
}

uint64_t bigintSize(const void *payload) {
  return bigintPayloadSize(bigintOf(payload));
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
    thesis_runtime::numeric::DecimalValue parsed;
    if (!thesis_runtime::numeric::decimalParse(begin, end, parsed)) return int64_t{0};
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
    thesis_runtime::numeric::BigIntValue out;
    if (value != 0) {
      const bool negative = value < 0;
      uint64_t magnitude = negative ? static_cast<uint64_t>(-(value + 1)) + 1
                                    : static_cast<uint64_t>(value);
      while (magnitude != 0) {
        out.limbs.push_back(static_cast<uint32_t>(magnitude & 0xffffffffu));
        magnitude >>= 32;
      }
      out.sign = negative ? -1 : 1;
    }
    return writeBigInt(out);
  });
}

extern "C" void *thesis_bigint_from_text(const void *text) noexcept {
  return boundary([&]() -> void * {
    const char *begin = thesis_text_data(text);
    const char *end = begin + thesis_text_byte_length(text);
    thesis_runtime::numeric::BigIntValue parsed;
    if (!thesis_runtime::numeric::bigintParse(begin, end, parsed)) return nullptr;
    return writeBigInt(parsed);
  });
}

extern "C" void *thesis_text_from_bigint(const void *value) noexcept {
  return boundary([&]() -> void * {
    const std::string text = thesis_runtime::numeric::bigintFormat(readBigInt(value));
    return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
  });
}

extern "C" void thesis_format_bigint(void *sink, const void *value) noexcept {
  boundary([&] {
    const std::string text = thesis_runtime::numeric::bigintFormat(readBigInt(value));
    thesis_format_raw(sink, text.c_str());
  });
}

extern "C" int64_t thesis_bigint_compare(const void *a, const void *b) noexcept {
  return boundary([&] {
    return static_cast<int64_t>(
        thesis_runtime::numeric::bigintCompare(readBigInt(a), readBigInt(b)));
  });
}

extern "C" int64_t thesis_bigint_equal(const void *a, const void *b) noexcept {
  return boundary([&] {
    // 表示规范唯一，所以「相等」就是「符号和 limb 序列都一样」——`bigintCompare`
    // 的 0 分支正好是它。
    return thesis_runtime::numeric::bigintCompare(readBigInt(a), readBigInt(b)) == 0
               ? int64_t{1}
               : int64_t{0};
  });
}

extern "C" void *thesis_bigint_add(const void *a, const void *b) noexcept {
  return boundary([&]() -> void * {
    return writeBigInt(thesis_runtime::numeric::bigintAdd(readBigInt(a), readBigInt(b)));
  });
}

extern "C" void *thesis_bigint_sub(const void *a, const void *b) noexcept {
  return boundary([&]() -> void * {
    return writeBigInt(thesis_runtime::numeric::bigintSub(readBigInt(a), readBigInt(b)));
  });
}

extern "C" void *thesis_bigint_mul(const void *a, const void *b) noexcept {
  return boundary([&]() -> void * {
    return writeBigInt(thesis_runtime::numeric::bigintMul(readBigInt(a), readBigInt(b)));
  });
}

extern "C" void *thesis_bigint_negate(const void *value) noexcept {
  return boundary([&]() -> void * {
    return writeBigInt(thesis_runtime::numeric::bigintNegate(readBigInt(value)));
  });
}

extern "C" void *thesis_bigint_div(const void *a, const void *b, int64_t *divideByZero) noexcept {
  return boundary([&]() -> void * {
    if (!divideByZero) fail("null BigInt division status");
    *divideByZero = 0;
    thesis_runtime::numeric::BigIntValue quotient, remainder;
    if (!thesis_runtime::numeric::bigintDivMod(readBigInt(a), readBigInt(b), quotient, remainder)) {
      *divideByZero = 1;
      return nullptr;
    }
    return writeBigInt(quotient);
  });
}

extern "C" void *thesis_bigint_rem(const void *a, const void *b, int64_t *divideByZero) noexcept {
  return boundary([&]() -> void * {
    if (!divideByZero) fail("null BigInt division status");
    *divideByZero = 0;
    thesis_runtime::numeric::BigIntValue quotient, remainder;
    if (!thesis_runtime::numeric::bigintDivMod(readBigInt(a), readBigInt(b), quotient, remainder)) {
      *divideByZero = 1;
      return nullptr;
    }
    return writeBigInt(remainder);
  });
}

extern "C" int64_t thesis_bigint_to_int(const void *value, int64_t *out) noexcept {
  return boundary([&] {
    if (!out) fail("null Int destination");
    const thesis_runtime::numeric::BigIntValue source = readBigInt(value);
    // 装进 i64 的判据：量值 < 2^63（负数可以到 2^63）。
    // limb 数多于 2 时一定超范围；等于 2 时要看具体位。
    if (source.limbs.size() > 2) return int64_t{0};
    uint64_t magnitude = 0;
    if (source.limbs.size() == 2) {
      magnitude = (static_cast<uint64_t>(source.limbs[1]) << 32) | source.limbs[0];
    } else if (source.limbs.size() == 1) {
      magnitude = source.limbs[0];
    }
    const uint64_t limit = source.sign < 0 ? 9223372036854775808ULL : 9223372036854775807ULL;
    if (magnitude > limit) return int64_t{0};
    if (source.sign < 0) {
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
    if (static_cast<uint64_t>(count) >
        (std::numeric_limits<uint64_t>::max() - sizeof(ThesisFloatArray)) / sizeof(double))
      fail("FloatArray length overflow");
    const uint64_t bytes = sizeof(ThesisFloatArray) + static_cast<uint64_t>(count) * sizeof(double);
    auto *array = static_cast<ThesisFloatArray *>(thesis_alloc(THESIS_HEAP_FLOATARRAY, bytes));
    array->count = count;
    array->capacity = count;
    double *items = floatarrayItems(array);
    for (int64_t i = 0; i < count; ++i) items[i] = fill;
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
  return boundary([&]() -> void * {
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
  });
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
    // **零拷贝**：返回的 `Bytes` 载荷**就是数组的元素区**，不是副本。
    //
    // 怎么做到：`Bytes` 的载荷是「8 字节长度 + 字节」，而 `FloatArray` 的载荷是
    // 「[i64 个数][i64 容量] + double 元素」—— 元素的起始偏移是 16，前面两个 i64。
    // 把「长度」放在 `count` 那个槽（偏移 0）就冲突了（它是元素个数，字节数是它的
    // 8 倍），所以**不能**直接在原地解释。
    //
    // 因此真正的零拷贝需要一个「头」，而头的所有权属于数组。做法是：让
    // `FloatArray` 的载荷头**同时是**那个 `Bytes` 视图的头 —— 也就是把
    // 「字节数」放在 capacity 之后、元素之前。但这会改 `FloatArray` 的布局，
    // 而且视图的 `Bytes` 长度必须等于 `count * 8`，不是 `count`。
    //
    // 结论：零拷贝在**不改 FloatArray 布局**的前提下做不出来，而改动布局会让
    // 「元素从 +16 开始」这个已经公开的约定变复杂。所以这里明确**拷贝**，
    // 并把「BLAS 需要零拷贝」记成 4.1 的接入前置条件（设计稿 §5.5 第 2 步）。
    // 这一条不能悄悄写成「已就绪」：`cblas_dgemm` 的 `C` 是输出参数，拷贝版
    // 视图的写入调用者看不到。
    return thesis_bytes_from_raw(reinterpret_cast<const char *>(floatarrayItems(source)),
                                 source->count * static_cast<int64_t>(sizeof(double)));
  });
}
