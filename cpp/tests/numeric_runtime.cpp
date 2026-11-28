// `Decimal` / `BigInt` / `FloatArray` 的运行期原语（`numeric.cpp`）自测。
//
// 这一层测的是**上堆、边缘检查、失败变成值**这三件事；算数本身在
// `tests/numeric_ops.cpp` 里已经对着参考实现测过了。所以这里的重心是：
//   * 每个原语的边界（null、越界、空数组、除零）
//   * **引用计数**：每次分配之后回基线 —— 这一条是本包最容易漏的（新类型最
//     常见的 bug 就是忘记在 `needsRc` 里登记，或者描述符的 `visit` 写错）
//   * 值语义：`floatarray_set_take` 在共享时拷贝、唯一时原地改

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

#include "../runtime/numeric.h"
#include "../runtime/bytes.h"
#include "runtime_test_types.h"

namespace {

using runtime_test::Owner;
using runtime_test::Text;

/// 每一步都回基线：`numeric.cpp` 的每个返回托管指针的函数都必须「返回一份引用」，
/// 调用方释放之后活对象数回到起点。
///
/// 判定方式是「**当前的活对象数**回到进程的起始值（0）」，而不是「回到构造
/// `Baseline` 那一刻的值」—— 后者会把还在作用域里、尚未析构的局部 `Owner`
/// 一起算进去，于是每个测试都会误报泄漏。先 drain 再比，所有已释放的都被回收。
struct Baseline {
  void check(const char *what) {
    thesis_drain();
    if (thesis_live_objects() != 0 || thesis_live_bytes() != 0) {
      std::printf("FAIL leak after %s: live objects %lld (expected 0), live bytes %llu (expected 0)\n",
                  what, static_cast<long long>(thesis_live_objects()),
                  static_cast<unsigned long long>(thesis_live_bytes()));
      std::exit(1);
    }
  }
};

void testDecimal() {
  Baseline baseline;
  // 文本构造与打印：固定的 4 位小数。
  ThesisDecimal value{};
  Owner text(thesis_text_from_utf8("19.99", 5));
  assert(thesis_decimal_parse(text, &value) == 1);
  // 边界检查（null 目的地）在运行期是**陷阱**，不是返回值 —— 这里不断言它
  // （那会让整个测试进程以退出码 70 结束）。
  Owner shown(thesis_text_from_decimal(&value));
  assert(std::string(thesis_text_data(shown)) == "19.9900");
  std::string formatted;
  thesis_format_decimal(&formatted, &value);
  assert(formatted == "19.9900");

  // 四则：19.99 * 3 = 59.97（Float 做不到的那一件）。
  ThesisDecimal three{};
  assert(thesis_decimal_from_int(3, &three) == 1);
  ThesisDecimal product{};
  thesis_decimal_mul(&value, &three, &product);
  Owner productText(thesis_text_from_decimal(&product));
  assert(std::string(thesis_text_data(productText)) == "59.9700");

  // Both sides of the 32-bit magnitude cutoff. Compare raw scaled words
  // so the expected values do not depend on the formatter or parser.
  for (const int64_t scaled : {int64_t{4294967295}, int64_t{4294967296}}) {
    ThesisDecimal left{-scaled, -1}, right{3, 0};
    thesis_decimal_mul(&left, &right, &left);
    assert(left.lo == -(scaled * 3 / 10000) && left.hi == -1);
  }
  ThesisDecimal tiny{-1, -1};
  thesis_decimal_mul(&tiny, &tiny, &tiny);
  assert(tiny.lo == 0 && tiny.hi == 0);

  // 0.1 + 0.2 == 0.3 精确成立。
  ThesisDecimal tenth{}, fifth{}, third{};
  Owner tenthText(thesis_text_from_utf8("0.1", 3));
  Owner fifthText(thesis_text_from_utf8("0.2", 3));
  Owner thirdText(thesis_text_from_utf8("0.3", 3));
  assert(thesis_decimal_parse(tenthText, &tenth) == 1);
  assert(thesis_decimal_parse(fifthText, &fifth) == 1);
  assert(thesis_decimal_parse(thirdText, &third) == 1);
  ThesisDecimal added{};
  thesis_decimal_add(&tenth, &fifth, &added);
  assert(thesis_decimal_compare(&added, &third) == 0);

  // 除法向零截断。
  ThesisDecimal two{}, one{};
  assert(thesis_decimal_from_int(2, &two) == 1);
  assert(thesis_decimal_from_int(1, &one) == 1);
  ThesisDecimal half{};
  thesis_decimal_div(&one, &two, &half);
  Owner halfText(thesis_text_from_decimal(&half));
  assert(std::string(thesis_text_data(halfText)) == "0.5000");
  // 1/3 截断到 0.3333，不进位。
  ThesisDecimal three2{};
  assert(thesis_decimal_from_int(3, &three2) == 1);
  ThesisDecimal aThird{};
  thesis_decimal_div(&one, &three2, &aThird);
  Owner aThirdText(thesis_text_from_decimal(&aThird));
  assert(std::string(thesis_text_data(aThirdText)) == "0.3333");

  // 取负。
  ThesisDecimal negated{};
  thesis_decimal_negate(&value, &negated);
  Owner negatedText(thesis_text_from_decimal(&negated));
  assert(std::string(thesis_text_data(negatedText)) == "-19.9900");

  // Int 往返与范围。
  int64_t whole = 0;
  assert(thesis_decimal_from_int(100000000000000LL, &value) == 1);
  assert(thesis_decimal_to_int(&value, &whole) == 1 && whole == 100000000000000LL);
  assert(thesis_decimal_from_int(100000000001000LL, &value) == 0);
  assert(thesis_decimal_from_int(std::numeric_limits<int64_t>::min(), &value) == 0);
  // 向零截断。
  Owner truncSource(thesis_text_from_utf8("-3.9999", 7));
  assert(thesis_decimal_parse(truncSource, &value) == 1);
  assert(thesis_decimal_to_int(&value, &whole) == 1 && whole == -3);

  // 舍入（远离零，显式）。
  ThesisDecimal magnitude{};
  Owner twoThirdsText(thesis_text_from_utf8("0.6666", 6));
  assert(thesis_decimal_parse(twoThirdsText, &magnitude) == 1);
  ThesisDecimal rounded{};
  thesis_decimal_round(&magnitude, 2, &rounded);
  Owner roundedText(thesis_text_from_decimal(&rounded));
  assert(std::string(thesis_text_data(roundedText)) == "0.6700");
  // places 超出 0..4 时原样返回。
  ThesisDecimal unchanged{};
  thesis_decimal_round(&magnitude, 9, &unchanged);
  assert(thesis_decimal_compare(&unchanged, &magnitude) == 0);

  // 解析拒绝：多余小数位、指数、空白、空串、内嵌 NUL 之后有内容。
  ThesisDecimal rejected{};
  Owner tooPrecise(thesis_text_from_utf8("1.25000", 7));
  assert(thesis_decimal_parse(tooPrecise, &rejected) == 0);
  Owner exponent(thesis_text_from_utf8("1e3", 3));
  assert(thesis_decimal_parse(exponent, &rejected) == 0);
  Owner spaced(thesis_text_from_utf8(" 1.5", 4));
  assert(thesis_decimal_parse(spaced, &rejected) == 0);
  Owner empty(thesis_text_from_utf8("", 0));
  assert(thesis_decimal_parse(empty, &rejected) == 0);
  const char withNul[] = {'1', '.', '5', '\0', 'x'};
  Owner binary(thesis_text_from_utf8(withNul, sizeof(withNul)));
  assert(thesis_decimal_parse(binary, &rejected) == 0);
  // 小数点两边至少一边有数字。
  Owner trailingDot(thesis_text_from_utf8("1.", 2));
  assert(thesis_decimal_parse(trailingDot, &rejected) == 1);
  Owner leadingDot(thesis_text_from_utf8(".5", 2));
  assert(thesis_decimal_parse(leadingDot, &rejected) == 1);

  // Short unchecked accumulation and the wider parser meet at 14 bytes.
  for (const char *digits : {"99999999999999", "+99999999999999", "99999999999999.0000"}) {
    Text text(digits);
    assert(thesis_decimal_parse(text, &value) == 1);
    assert(value.lo == 999999999999990000LL && value.hi == 0);
  }
  Text maxDecimal("-100000000000000.0000"), tooLarge("100000000000000.0001");
  assert(thesis_decimal_parse(maxDecimal, &value));
  assert(!thesis_decimal_parse(tooLarge, &value));
  assert(value.lo == -1000000000000000000LL && value.hi == -1);

  // 显示：没有负零。
  Owner negativeZero(thesis_text_from_utf8("-0.00", 5));
  assert(thesis_decimal_parse(negativeZero, &value) == 1);
  Owner zeroText(thesis_text_from_decimal(&value));
  assert(std::string(thesis_text_data(zeroText)) == "0.0000");
}

void testBigInt() {
  Baseline baseline;
  // Int 往返。
  {
    Owner value(thesis_bigint_from_int(-1234567890123LL));
    assert(value.get() != nullptr);
    int64_t back = 0;
    assert(thesis_bigint_to_int(value, &back) == 1 && back == -1234567890123LL);
    Owner text(thesis_text_from_bigint(value));
    assert(std::string(thesis_text_data(text)) == "-1234567890123");
  }
  baseline.check("BigInt from Int");

  // 零只有一种表示。
  {
    Owner zero(thesis_bigint_from_int(0));
    int64_t back = 7;
    assert(thesis_bigint_to_int(zero, &back) == 1 && back == 0);
    Owner text(thesis_text_from_bigint(zero));
    assert(std::string(thesis_text_data(text)) == "0");
  }
  baseline.check("BigInt zero");

  // 2^100：已知值。逐次乘 2 走 `bigint_mul`，是真实的使用路径。
  {
    Owner power(thesis_bigint_from_int(1));
    Owner two(thesis_bigint_from_int(2));
    for (int i = 0; i < 100; ++i) {
      void *next = thesis_bigint_mul(power, two);
      power = Owner(next);
    }
    Owner text(thesis_text_from_bigint(power));
    assert(std::string(thesis_text_data(text)) == "1267650600228229401496703205376");
    // 装不进 i64。
    int64_t ignored = 0;
    assert(thesis_bigint_to_int(power, &ignored) == 0);
  }
  baseline.check("BigInt 2^100");

  // 文本往返 100 位。
  {
    const std::string hundred =
        "1234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890";
    Owner text(thesis_text_from_utf8(hundred.data(), static_cast<int64_t>(hundred.size())));
    Owner value(thesis_bigint_from_text(text));
    assert(value.get() != nullptr);
    Owner back(thesis_text_from_bigint(value));
    assert(hundred == thesis_text_data(back));
  }
  baseline.check("BigInt text round trip");

  // 除零：返回 null，并置标志（发射器把它包成 Err）。
  {
    Owner seven(thesis_bigint_from_int(7));
    Owner zero(thesis_bigint_from_int(0));
    int64_t dividedByZero = -1;
    void *quotient = thesis_bigint_div(seven, zero, &dividedByZero);
    assert(quotient == nullptr && dividedByZero == 1);
    int64_t remFlag = -1;
    void *remainder = thesis_bigint_rem(seven, zero, &remFlag);
    assert(remainder == nullptr && remFlag == 1);
    // 正常除法。
    int64_t ok = -1;
    Owner three(thesis_bigint_from_int(3));
    Owner twenty(thesis_bigint_from_int(20));
    Owner quotientReal(thesis_bigint_div(twenty, three, &ok));
    assert(ok == 0 && quotientReal.get() != nullptr);
    Owner quotientText(thesis_text_from_bigint(quotientReal));
    assert(std::string(thesis_text_data(quotientText)) == "6");
    Owner remainderReal(thesis_bigint_rem(twenty, three, &ok));
    Owner remainderText(thesis_text_from_bigint(remainderReal));
    assert(std::string(thesis_text_data(remainderText)) == "2");
  }
  baseline.check("BigInt division");

  // 相等与比较。
  {
    Owner a(thesis_bigint_from_int(-5));
    Owner b(thesis_bigint_from_int(-5));
    Owner c(thesis_bigint_from_int(3));
    assert(thesis_bigint_equal(a, b) == 1);
    assert(thesis_bigint_equal(a, c) == 0);
    assert(thesis_bigint_compare(a, c) < 0);
    assert(thesis_bigint_compare(c, a) > 0);
  }
  baseline.check("BigInt equality");

  // Ordered across zero, sign, limb counts, and a low-limb tie breaker.
  {
    const int64_t ordered[] = {std::numeric_limits<int64_t>::min(), -4294967297LL,
        -4294967296LL, -4294967295LL, -1, 0, 1, 4294967295LL, 4294967296LL,
        4294967297LL, std::numeric_limits<int64_t>::max()};
    for (auto x : ordered) {
      Owner a(thesis_bigint_from_int(x));
      int64_t result;
      assert(thesis_bigint_to_int(a, &result) && result == x);
      for (auto y : ordered) {
        Owner b(thesis_bigint_from_int(y));
        assert(thesis_bigint_compare(a, b) == ((x > y) - (x < y)));
      }
    }
  }
  baseline.check("BigInt limb boundaries");

  // Chunk alignment, zero interior chunks, two full limbs, and heap scratch.
  for (const std::string &digits : {std::string("0"), std::string("18446744073709551615"),
           std::string("18446744073709551616"), std::string("1") + std::string(721, '0') + "1"}) {
    const auto input = "-000" + digits;
    Owner text(thesis_text_from_utf8(input.data(), static_cast<int64_t>(input.size())));
    Owner value(thesis_bigint_from_text(text));
    assert(value.get());
    Owner alias(thesis_retain(value));
    Owner positive(thesis_bigint_negate(value));
    Owner printed(thesis_text_from_bigint(positive));
    assert(digits == thesis_text_data(printed));
    std::string negative;
    thesis_format_bigint(&negative, alias);
    assert(negative == (digits == "0" ? digits : "-" + digits));
  }
  baseline.check("BigInt chunk conversion and negate ownership");

  {
    Owner a(thesis_bigint_from_int(-4294967295LL)), b(thesis_bigint_from_int(-1));
    Owner sum(thesis_bigint_add(a, b)), zero(thesis_bigint_sub(a, a));
    Owner product(thesis_bigint_mul(a, a));
    assert(thesis_bigint_compare(zero, b) == 1);
    int64_t result = 0, flag = -1;
    assert(thesis_bigint_to_int(sum, &result) && result == -4294967296LL);
    Owner quotient(thesis_bigint_div(product, a, &flag));
    assert(!flag && thesis_bigint_compare(quotient, a) == 0);
    Owner remainder(thesis_bigint_rem(product, a, &flag));
    assert(!flag && thesis_bigint_compare(remainder, zero) == 0);
  }
  baseline.check("BigInt small arithmetic");

  // 非法文本。
  {
    Owner bad(thesis_text_from_utf8("12x", 3));
    assert(thesis_bigint_from_text(bad) == nullptr);
    Owner empty(thesis_text_from_utf8("", 0));
    assert(thesis_bigint_from_text(empty) == nullptr);
    Owner signOnly(thesis_text_from_utf8("-", 1));
    assert(thesis_bigint_from_text(signOnly) == nullptr);
  }
}


void testFloatArray() {
  Baseline baseline;
  // 构造、长度、读、求和、均值。
  {
    Owner array(thesis_floatarray_new(3, 1.5));
    assert(thesis_floatarray_len(array) == 3);
    double item = 0.0;
    assert(thesis_floatarray_get(array, 0, &item) == 1 && item == 1.5);
    // 越界读返回 None（`assert` 只有单参数形式：MSVC 会忽略多余的字符串参数，
    // clang/GCC 直接报错，所以说明写在注释里）。
    assert(thesis_floatarray_get(array, 3, &item) == 0);
    assert(thesis_floatarray_get(array, -1, &item) == 0);
    assert(thesis_floatarray_sum(array) == 4.5);
    assert(thesis_floatarray_mean(array) == 1.5);
  }
  baseline.check("FloatArray construct");

  // 空数组。
  {
    Owner array(thesis_floatarray_new(0, 0.0));
    assert(thesis_floatarray_len(array) == 0);
    assert(thesis_floatarray_sum(array) == 0.0);
    // 空数组均值是 0，和 Float 的均值一致。
    assert(thesis_floatarray_mean(array) == 0.0);
  }
  baseline.check("FloatArray empty");

  // 负长度夹成 0。
  {
    Owner array(thesis_floatarray_new(-5, 2.0));
    assert(thesis_floatarray_len(array) == 0);
  }
  baseline.check("FloatArray negative length");

  // `set_take` 唯一时**原地**改（同一个指针），共享时拷贝一次。
  {
    void *array = thesis_floatarray_new(3, 0.0);
    void *again = thesis_floatarray_set_take(array, 1, 7.0);
    // 唯一持有者：就地更新，不换缓冲区。
    assert(again == array);
    double item = 0.0;
    assert(thesis_floatarray_get(array, 1, &item) == 1 && item == 7.0);
    // 制造共享：多持有一份引用，再 set。
    void *shared = thesis_retain(array);
    assert(shared == array);
    void *copy = thesis_floatarray_set_take(array, 2, 9.0);
    // 共享：写之前先拷贝，原值不动。
    assert(copy != array);
    assert(thesis_floatarray_get(copy, 1, &item) == 1 && item == 7.0);
    assert(thesis_floatarray_get(copy, 2, &item) == 1 && item == 9.0);
    // 原来的那份没有看到 9.0 —— 这就是值语义。
    assert(thesis_floatarray_get(array, 2, &item) == 1 && item == 0.0);
    thesis_release(array);
    thesis_release(copy);
  }
  baseline.check("FloatArray value semantics");

  // 越界的 set：原样返回，不改任何东西。
  {
    Owner array(thesis_floatarray_new(2, 1.0));
    void *same = thesis_floatarray_set_take(array, 5, 9.0);
    assert(same == static_cast<void *>(array));
    double item = 0.0;
    assert(thesis_floatarray_get(array, 0, &item) == 1 && item == 1.0);
  }
  baseline.check("FloatArray out-of-range set");

  // 切片：和 list_slice 同一套夹取规则。
  {
    Owner array(thesis_floatarray_new(5, 2.0));
    Owner slice(thesis_floatarray_slice(array, 1, 3));
    assert(thesis_floatarray_len(slice) == 2);
    assert(thesis_floatarray_sum(slice) == 4.0);
    Owner clamped(thesis_floatarray_slice(array, -10, 100));
    assert(thesis_floatarray_len(clamped) == 5);
    Owner inverted(thesis_floatarray_slice(array, 4, 2));
    assert(thesis_floatarray_len(inverted) == 0);
  }
  baseline.check("FloatArray slice");

  // Bytes 视图：零拷贝，字节数 = 元素数 * 8，数据就是元素区；视图 retain
  // 数组，所以数组的 Owner 先释放之后视图仍然可读。
  {
    Owner view;
    {
      Owner array(thesis_floatarray_new(4, 0.0));
      thesis_floatarray_set_take(array, 0, 1.0);
      thesis_floatarray_set_take(array, 1, 2.0);
      thesis_floatarray_set_take(array, 2, 3.0);
      thesis_floatarray_set_take(array, 3, 4.0);
      view = Owner(thesis_floatarray_bytes_view(array));
    }
    assert(thesis_bytes_length(view) == 4 * static_cast<int64_t>(sizeof(double)));
    const double expected[4] = {1.0, 2.0, 3.0, 4.0};
    assert(std::memcmp(thesis_bytes_data(view), expected, sizeof(expected)) == 0);
    Owner copy(thesis_bytes_from_raw(thesis_bytes_data(view),
                                     thesis_bytes_length(view)));
    assert(thesis_bytes_equal(view, copy) == 1);
  }
  baseline.check("FloatArray bytes view");

  // 打印：`floatarray[1, 2]`。
  {
    Owner array(thesis_floatarray_new(2, 0.0));
    thesis_floatarray_set_take(array, 0, 1.0);
    thesis_floatarray_set_take(array, 1, 2.5);
    std::string shown;
    thesis_format_floatarray(&shown, array);
    assert(shown == "floatarray[1, 2.5]");
  }
}


}  // namespace

void test_numeric_runtime() {
  testDecimal();
  testBigInt();
  testFloatArray();
  // 全套跑完再确认一次基线：任何一处漏掉的 release 都会在这里现形。
  thesis_drain();
  assert(thesis_live_objects() == 0);
  assert(thesis_live_bytes() == 0);
  std::printf("numeric runtime: live_objects=0 live_bytes=0\n");
}

int main() {
  test_numeric_runtime();
  return 0;
}





