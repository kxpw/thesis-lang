#pragma once

// ROADMAP 7.4 的三个数值类型的运行期表示与原语。
//
// 这一层只做「上堆」和「边缘检查」；算数本身在 `numeric_ops.h`（纯头文件，
// 前端常量求值和这里共用同一份）。
//
// 三个类型的运行期表示（和 `Ty::Kind` 的注释一致）：
//
//   Decimal      `{ i64, i64 }` 两个机器字，**不是**托管指针，**没有** RC 边。
//                和 `Float` 同性质：纯值，进出参数/返回值/List 元素都只是搬 16 字节。
//   BigInt       `ptr` → `ThesisBigInt { i64 count, i64 sign, uint32_t limbs[] }`，
//                载荷长度可变，走 1.4 的统一对象头（`THESIS_HEAP_BIGINT`）。
//                limbs 里没有指针，所以描述符的 `visit` 是 null。
//   FloatArray   `ptr` → `ThesisFloatArray { i64 count, i64 capacity, double items[] }`
//                （`THESIS_HEAP_FLOATARRAY`）。元素是**裸 double**，不是装箱的
//                `Float` —— 这是它存在的唯一理由：一次遍历没有一次引用计数。

#include <cstdint>

#include "memory.h"

/// `Decimal` 的运行期值：Lo 在前，Hi 在后（i128 的二补码，小端字序）。
/// 发射器直接把它当 `{ i64, i64 }` 用，不做任何转换。
struct ThesisDecimal {
  int64_t lo;
  int64_t hi;
};
static_assert(sizeof(ThesisDecimal) == 16, "Decimal is two machine words");

/// `BigInt` 的载荷头。limbs 跟在后面，小端（limbs[0] 是最低位），
/// **没有高位零**，`sign == 0` 当且仅当 `count == 0`。
struct ThesisBigInt {
  int64_t count;
  int64_t sign;
  // uint32_t limbs[count] follows.
};
static_assert(sizeof(ThesisBigInt) == 16, "BigInt payload prefix must be 16 bytes");

/// `FloatArray` 的载荷。16 字节前缀之后是 `count` 个 `double`
/// （`capacity >= count`，容量外的元素不初始化、不参与打印和相等）。
struct ThesisFloatArray {
  int64_t count;
  int64_t capacity;
  // double items[capacity] follows.
};
static_assert(sizeof(ThesisFloatArray) == 16, "FloatArray payload prefix must be 16 bytes");

extern const ThesisHeapTypeInfo thesis_bigint_heap_type;
extern const ThesisHeapTypeInfo thesis_floatarray_heap_type;

extern "C" {

/* ---------- Decimal ---------- */
// `Decimal` 不在堆上，所以原语都是**值进出**。但**不按值传结构体**：
// MSVC 对「16 字节返回值」用隐藏指针 ABI（`sret`），而 LLVM 的默认约定返回
// 两个寄存器 —— 两者对不上，生成的程序会在调用点崩溃（本包踩过这个坑）。
// 所以统一走 `ThesisDecimal *out` + 指针参数：任何 C ABI 都一致。
//
// 失败统一返回 0 并把结果写到 out；`Decimal` 没有「失败的值」这一说：
// 构造失败是 `None`，运算溢出是陷阱。

/// 文本 → Decimal。整串消费、小数位 <= 4、值 <= 1e14。成功 1 / 失败 0。
int64_t thesis_decimal_parse(const void *text, ThesisDecimal *out) noexcept;
/// Int → Decimal。|n| 超出 1e14 时 0。
int64_t thesis_decimal_from_int(int64_t value, ThesisDecimal *out) noexcept;
/// Decimal → Int（向零截断）。成功 1 / 0。
int64_t thesis_decimal_to_int(const ThesisDecimal *value, int64_t *out) noexcept;
/// 固定的 4 位小数（specs/numeric-design.md §2.6）。
void *thesis_text_from_decimal(const ThesisDecimal *value) noexcept;
/// 格式化进 example 字符串 sink。
void thesis_format_decimal(void *sink, const ThesisDecimal *value) noexcept;

/// 四则：**溢出是运行期陷阱**（和 `Int` 除零同一处理），不返回 Option。
/// 结果写进 `out`。
void thesis_decimal_add(const ThesisDecimal *a, const ThesisDecimal *b, ThesisDecimal *out) noexcept;
void thesis_decimal_sub(const ThesisDecimal *a, const ThesisDecimal *b, ThesisDecimal *out) noexcept;
void thesis_decimal_mul(const ThesisDecimal *a, const ThesisDecimal *b, ThesisDecimal *out) noexcept;
void thesis_decimal_div(const ThesisDecimal *a, const ThesisDecimal *b, ThesisDecimal *out) noexcept;
void thesis_decimal_negate(const ThesisDecimal *value, ThesisDecimal *out) noexcept;
int64_t thesis_decimal_compare(const ThesisDecimal *a, const ThesisDecimal *b) noexcept;
void thesis_decimal_round(const ThesisDecimal *value, int64_t places, ThesisDecimal *out) noexcept;

/* ---------- BigInt ---------- */
// 全部返回**拥有的**托管指针（调用方接管一份引用）。

void *thesis_bigint_from_int(int64_t value) noexcept;
void *thesis_bigint_from_text(const void *text) noexcept;  // 失败 null（= None）
void *thesis_text_from_bigint(const void *value) noexcept;
void thesis_format_bigint(void *sink, const void *value) noexcept;
int64_t thesis_bigint_compare(const void *a, const void *b) noexcept;
int64_t thesis_bigint_equal(const void *a, const void *b) noexcept;
/// 表示规范唯一，所以对符号和 limb 序列求值就和 `thesis_bigint_equal` 一致。
uint64_t thesis_bigint_hash(const void *value) noexcept;
void *thesis_bigint_add(const void *a, const void *b) noexcept;
void *thesis_bigint_sub(const void *a, const void *b) noexcept;
void *thesis_bigint_mul(const void *a, const void *b) noexcept;
void *thesis_bigint_negate(const void *value) noexcept;
/// 除零时返回 null，并把 `divideByZero` 置 1 —— 调用方把它包成
/// `Err(BigIntError.DivideByZero)`。
void *thesis_bigint_div(const void *a, const void *b, int64_t *divideByZero) noexcept;
void *thesis_bigint_rem(const void *a, const void *b, int64_t *divideByZero) noexcept;
/// BigInt → Option<Int> 的负载位置。装不下时返回 0（不写 out）。
int64_t thesis_bigint_to_int(const void *value, int64_t *out) noexcept;

/* ---------- FloatArray ---------- */
// 全部返回**拥有的**托管指针。

void *thesis_floatarray_new(int64_t count, double fill) noexcept;
void *thesis_floatarray_from_list(const void *list) noexcept;
/// `FloatArray` → `List<Float>`。列表的元素堆类型编号只有发射器知道（它按元素
/// 类型分配），所以由调用方传进来（和 `thesis_list_append_take` 同一个形状）。
void *thesis_floatarray_to_list_typed(const void *array, uint32_t heap_type, int64_t stride) noexcept;
int64_t thesis_floatarray_len(const void *array) noexcept;
/// 越界返回 0（打包成 `Option<Float>` 的 None 由发射器做）。
int64_t thesis_floatarray_get(const void *array, int64_t index, double *out) noexcept;
/// 值语义：唯一持有者时**原地**改并返回同一个指针；否则分配 + 拷贝。
/// 越界时**原样返回**（不陷阱）——「越界是 bug」由调用方在 `i < len` 上判。
void *thesis_floatarray_set_take(void *array, int64_t index, double value) noexcept;
void *thesis_floatarray_slice(const void *array, int64_t begin, int64_t end) noexcept;
// ---- 浮点数学 ------------------------------------------------------------
// 只做 `<cmath>` 里「一个进一个出」的那些，外加 `pow`。输入输出都是 IEEE
// binary64；NaN / 无穷按 IEEE 原样传出，不在这里改语义（见 docs/floats.md）。
// `float_floor` / `float_ceil` / `float_round` 返回的仍是 `Float`：语言里
// 没有隐式转换，要整数就显式写 `int_from_float`。
double thesis_float_sqrt(double value) noexcept;
double thesis_float_sin(double value) noexcept;
double thesis_float_cos(double value) noexcept;
double thesis_float_tan(double value) noexcept;
double thesis_float_log(double value) noexcept;
double thesis_float_exp(double value) noexcept;
double thesis_float_floor(double value) noexcept;
double thesis_float_ceil(double value) noexcept;
double thesis_float_round(double value) noexcept;
double thesis_float_abs(double value) noexcept;
double thesis_float_pow(double base, double exponent) noexcept;

double thesis_floatarray_sum(const void *array) noexcept;
double thesis_floatarray_mean(const void *array) noexcept;
void thesis_format_floatarray(void *sink, const void *array) noexcept;
/// `FloatArray` → `Bytes` 的**借用**视图（ROADMAP 4.1 的接缝，见设计稿 §5.3）。
/// 返回的 `Bytes` 指向数组自己的字节（`count * 8` 个），**不拷贝** —— 这让
/// BLAS 的 `A`/`B`/`C` 三个参数能直接落到 `floatarray` 的缓冲区上。
/// 因为它是借用，`Bytes` 的生命周期不长于数组；4.1 的外部函数契约正好是
/// 「指针只在调用期间有效」，两者对得上。
void *thesis_floatarray_bytes_view(const void *array) noexcept;
}

namespace thesis_runtime {
/// 给 `numeric.cpp` 以外的地方（测试）用：把 BigInt 的载荷读成一个值。
/// 定义在 `numeric.cpp`，因为它要用内部的读法。
}
