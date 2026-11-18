// 纯算法层（numeric_ops.h）的自测：不依赖运行期堆、不依赖编译器。
//
// 为什么单独先测这一层：十进制除法和 Knuth Algorithm D 是这一包唯一「写错了
// 就悄悄错」的地方（加法乘法错了很显眼，除法错了只在某些输入上差 1）。先用
// 参考值把它们钉死，再接进运行期和发射器。

#include "../runtime/numeric_ops.h"

#include <cstdio>
#include <string>

namespace {
int failures = 0;
void check(bool condition, const std::string &what) {
  if (!condition) { std::printf("FAIL %s\n", what.c_str()); ++failures; }
}

using thesis_runtime::numeric::BigIntValue;
using thesis_runtime::numeric::DecimalValue;

DecimalValue dec(const char *text) {
  DecimalValue value;
  const std::string s(text);
  if (!thesis_runtime::numeric::decimalParse(s.data(), s.data() + s.size(), value))
    std::printf("FAIL cannot parse %s\n", text), ++failures;
  return value;
}

std::string show(const DecimalValue &value) { return thesis_runtime::numeric::decimalFormat(value); }

BigIntValue big(const char *text) {
  BigIntValue value;
  const std::string s(text);
  if (!thesis_runtime::numeric::bigintParse(s.data(), s.data() + s.size(), value))
    std::printf("FAIL cannot parse bigint %s\n", text), ++failures;
  return value;
}

std::string showBig(const BigIntValue &value) { return thesis_runtime::numeric::bigintFormat(value); }

void decimals() {
  using namespace thesis_runtime::numeric;
  // 解析与打印：固定的 4 位小数，没有负零。
  check(show(dec("1.25")) == "1.2500", "1.25 formats as 1.2500");
  check(show(dec("-0.5")) == "-0.5000", "-0.5 formats as -0.5000");
  check(show(dec("0")) == "0.0000", "0 formats as 0.0000");
  check(show(dec("-0.00")) == "0.0000", "no negative zero");
  check(show(dec("123456.7891")) == "123456.7891", "six integer digits");
  check(show(dec("+2.5")) == "2.5000", "leading plus accepted");
  // 小数点两边至少一边有数字：`1.` 和 `.5` 都接受（和 `text_to_float` 一致）。
  check(show(dec("1.")) == "1.0000", "trailing dot");
  check(show(dec(".5")) == "0.5000", "leading dot");
  // 过度的小数位不静默截断。
  DecimalValue rejected;
  for (const char *bad : {"", ".", "1.25000", "1e3", " 1.5", "1.5 ", "0x10", "--1", "+", "abc", "1..2", "1.2.3"}) {
    const std::string s(bad);
    check(!decimalParse(s.data(), s.data() + s.size(), rejected),
          std::string("decimal rejects '") + bad + "'");
  }
  // 0.1 + 0.2 == 0.3：这正是 Float 做不到的那件事。
  DecimalValue sum;
  check(decimalAdd(dec("0.1"), dec("0.2"), sum) && show(sum) == "0.3000", "0.1 + 0.2 == 0.3 exactly");
  // 19.99 * 3 == 59.97
  DecimalValue product;
  check(decimalMul(dec("19.99"), dec("3"), product) && show(product) == "59.9700", "19.99 * 3 == 59.97");
  // 除法：向零截断，不是四舍五入。
  DecimalValue quotient;
  check(decimalDiv(dec("1"), dec("3"), quotient) && show(quotient) == "0.3333", "1/3 truncates to 0.3333");
  check(decimalDiv(dec("-1"), dec("3"), quotient) && show(quotient) == "-0.3333", "-1/3 truncates to -0.3333");
  check(decimalDiv(dec("2"), dec("3"), quotient) && show(quotient) == "0.6666",
        "2/3 truncates to 0.6666 (not 0.6667)");
  check(decimalDiv(dec("-2"), dec("3"), quotient) && show(quotient) == "-0.6666", "-2/3 truncates");
  check(!decimalDiv(dec("1"), dec("0"), quotient), "division by zero is rejected");
  // 舍入是显式的，远离零。
  check(show(decimalRound(dec("2"), 2)) == "2.0000", "round keeps scale");
  check(show(decimalRound(dec("0.6666"), 2)) == "0.6700", "0.6666 rounds to 0.67");
  check(show(decimalRound(dec("0.6650"), 2)) == "0.6700", "half away from zero (positive)");
  check(show(decimalRound(dec("-0.6650"), 2)) == "-0.6700", "half away from zero (negative)");
  check(show(decimalRound(dec("0.6649"), 2)) == "0.6600", "below half truncates");
  // Int 往返与范围。
  DecimalValue fromInt;
  check(decimalFromInt(9223372036854775807LL, fromInt) == false, "i64 max does not fit");
  check(decimalFromInt(100000000000000LL, fromInt) && show(fromInt) == "100000000000000.0000", "1e14 boundary fits");
  check(decimalFromInt(100000000000001LL, fromInt) == false, "one past the boundary does not fit");
  int64_t whole = 0;
  check(decimalToInt(dec("-3.9999"), whole) && whole == -3, "to Int truncates toward zero");
  check(decimalCompare(dec("1.5"), dec("1.5000")) == 0, "scale-canonical equality");
  check(decimalCompare(dec("1.5"), dec("1.5001")) < 0, "ordering");
  // 溢出边界：1e14 已经是上界，乘 2 越界（2e14 > 1e14）；乘 1 恰好不越界。
  check(decimalMul(dec("100000000000000"), dec("1"), product) &&
        show(product) == "100000000000000.0000", "mul by one keeps the boundary value");
  check(!decimalMul(dec("100000000000000"), dec("2"), product), "mul past the upper bound is rejected");
  check(decimalMul(dec("99999999999999"), dec("1.0000"), product) &&
        show(product) == "99999999999999.0000", "ten-to-the-fourteen minus one fits");
  check(!decimalAdd(dec("100000000000000"), dec("100000000000000"), sum), "addition past the upper bound is rejected");
  check(decimalAdd(dec("50000000000000"), dec("50000000000000"), sum), "exactly the bound is allowed");
}

void bigints() {
  using namespace thesis_runtime::numeric;
  BigIntValue out;
  check(showBig(big("0")) == "0", "zero");
  check(showBig(big("-0")) == "0", "minus zero normalizes");
  check(showBig(big("+42")) == "42", "leading plus");
  check(showBig(big("007")) == "7", "leading zeroes drop");
  for (const char *bad : {"", "+", "-", " 1", "1 ", "0x10", "1_000", "abc"}) {
    const std::string s(bad);
    check(!bigintParse(s.data(), s.data() + s.size(), out), std::string("bigint rejects '") + bad + "'");
  }
  check(showBig(bigintAdd(big("999"), big("1"))) == "1000", "carry across limbs");
  check(showBig(bigintSub(big("1000"), big("1"))) == "999", "borrow across limbs");
  check(showBig(bigintSub(big("1"), big("1000"))) == "-999", "negative difference");
  check(showBig(bigintAdd(big("5"), big("-5"))) == "0", "x + (-x) = 0");
  check(showBig(bigintAdd(big("-3"), big("1"))) == "-2", "mixed sign addition");
  check(showBig(bigintMul(big("-3"), big("4"))) == "-12", "sign of product");
  check(showBig(bigintMul(big("0"), big("12345"))) == "0", "zero product");
  // 2^100：已知值。
  BigIntValue power = big("1"), two = big("2");
  for (int i = 0; i < 100; ++i) power = bigintMul(power, two);
  check(showBig(power) == "1267650600228229401496703205376", "2^100");
  // 20! = 2432902008176640000（Int 装得下，但 21! 就溢出了）。
  BigIntValue factorial = big("1");
  for (int i = 1; i <= 40; ++i) factorial = bigintMul(factorial, big(std::to_string(i).c_str()));
  check(showBig(factorial) == "815915283247897734345611269596115894272000000000", "40!");
  // 除法：向零截断，和 Int 一致。
  BigIntValue quotient, remainder;
  check(bigintDivMod(big("7"), big("2"), quotient, remainder) &&
        showBig(quotient) == "3" && showBig(remainder) == "1", "7 / 2");
  check(bigintDivMod(big("-7"), big("2"), quotient, remainder) &&
        showBig(quotient) == "-3" && showBig(remainder) == "-1", "-7 / 2 truncates toward zero");
  check(!bigintDivMod(big("1"), big("0"), quotient, remainder), "bigint division by zero is rejected");
  // 大数除法：2^400 / 3，商与余数都能用参考值核对。
  BigIntValue huge = big("1");
  for (int i = 0; i < 400; ++i) huge = bigintMul(huge, two);
  check(bigintDivMod(huge, big("3"), quotient, remainder) && showBig(remainder) == "1", "2^400 mod 3 = 1");
  // 用一个已知的十进制值反推：(10^100) / 7。
  BigIntValue ten = big("10"), big100 = big("1");
  for (int i = 0; i < 100; ++i) big100 = bigintMul(big100, ten);
  check(showBig(big100) == "1" + std::string(100, '0'), "10^100");
  check(bigintDivMod(big100, big("7"), quotient, remainder) &&
        showBig(quotient) == "1428571428571428571428571428571428571428571428571428571428571428571428571428571428571428571428571428",
        "10^100 / 7");
  check(showBig(remainder) == "4", "10^100 mod 7");
  // 文本往返：100 位。
  const std::string hundred =
      "1234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890";
  check(showBig(big(hundred.c_str())) == hundred, "100-digit text round trip");
  check(bigintCompare(big("-5"), big("3")) < 0, "negative compares below positive");
  check(bigintCompare(big("100"), big("99")) > 0, "magnitude ordering");
  check(bigintCompare(big("123456789012345678901234567890"), big("123456789012345678901234567890")) == 0,
        "equality");
}

/// 独立的参考除法：**逐位**长除（shift-and-subtract）。慢，但只有两个操作：
/// 左移一位、比较后减。Knuth Algorithm D 的每一步都能被它检查。
/// 只对量值操作，符号由调用方处理。
std::vector<uint32_t> referenceDiv(std::vector<uint32_t> a, std::vector<uint32_t> b,
                                   std::vector<uint32_t> &quotient) {
  using thesis_runtime::numeric::bigintCompare;
  using thesis_runtime::numeric::BigIntValue;
  using thesis_runtime::numeric::bigintAdd;
  using thesis_runtime::numeric::bigintSub;
  using thesis_runtime::numeric::bigintNormalize;
  auto make = [](const std::vector<uint32_t> &limbs) {
    BigIntValue value;
    value.limbs = limbs;
    value.sign = limbs.empty() ? 0 : 1;
    bigintNormalize(value);
    return value;
  };
  const BigIntValue divisor = make(b);
  BigIntValue rest;
  quotient.assign(a.size() + 1, 0);
  for (int bit = static_cast<int>(a.size() * 32) - 1; bit >= 0; --bit) {
    rest = bigintAdd(rest, rest);
    if ((a[static_cast<size_t>(bit) / 32] >> (bit % 32)) & 1u) rest = bigintAdd(rest, make({1u}));
    if (bigintCompare(rest, divisor) >= 0) {
      rest = bigintSub(rest, divisor);
      quotient[static_cast<size_t>(bit) / 32] |= (1u << (bit % 32));
    }
  }
  return rest.limbs;
}

void bigint_division_matches_reference() {
  using namespace thesis_runtime::numeric;
  // 确定性伪随机（xorshift）：同样的种子在任何平台上给出同一组用例。
  uint64_t state = 0x2545f4914f6cdd1dULL;
  auto next = [&state]() {
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545f4914f6cdd1dULL;
  };
  auto randomBig = [&next](size_t limbs) {
    BigIntValue value;
    value.limbs.assign(limbs, 0);
    for (auto &limb : value.limbs) limb = static_cast<uint32_t>(next());
    value.sign = 1;
    bigintNormalize(value);
    return value;
  };
  size_t checked = 0;
  for (size_t i = 0; i < 400; ++i) {
    // 除数比被除数短或等长都测到；1 个 limb 到 5 个 limb。
    const size_t divisorLimbs = 1 + static_cast<size_t>(next() % 4);
    const size_t dividendLimbs = 1 + static_cast<size_t>(next() % 6);
    BigIntValue a = randomBig(dividendLimbs);
    BigIntValue b = randomBig(divisorLimbs);
    if (a.sign == 0) continue;
    if (b.sign == 0) {
      // 随机到的除数是 0：换成 1，保持用例数量稳定。
      std::string one = "1";
      bigintParse(one.data(), one.data() + 1, b);
    }
    BigIntValue quotient, remainder;
    const bool ok = bigintDivMod(a, b, quotient, remainder);
    std::vector<uint32_t> expectedQuotient;
    const auto expectedRemainder = referenceDiv(a.limbs, b.limbs, expectedQuotient);
    BigIntValue expected;
    expected.limbs = expectedQuotient;
    expected.sign = 1;
    bigintNormalize(expected);
    const bool same = ok && bigintFormat(quotient) == bigintFormat(expected) &&
        bigintFormat(remainder) == bigintFormat([&] {
          BigIntValue value;
          value.limbs = expectedRemainder;
          value.sign = 1;
          bigintNormalize(value);
          return value;
        }());
    check(same, "random bigint division matches the bit-by-bit reference (#" + std::to_string(i) + ")");
    // 恒等式 a == q * b + r，且 |r| < |b|。这一条与参考实现无关，是独立断言。
    const BigIntValue restored = bigintAdd(bigintMul(quotient, b), remainder);
    check(bigintFormat(restored) == bigintFormat(a), "a == q*b + r (#" + std::to_string(i) + ")");
    check(bigintCompareMagnitude(remainder.limbs, b.limbs) < 0, "|r| < |b| (#" + std::to_string(i) + ")");
    ++checked;
  }
  check(checked >= 380, "most random cases produced a nonzero dividend");
}

}  // namespace

int main() {
  decimals();
  bigints();
  bigint_division_matches_reference();
  std::printf("numeric ops: %d failures\n", failures);
  return failures ? 1 : 0;
}

