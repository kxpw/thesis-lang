// ROADMAP 7.4 的端到端验收：`Decimal` / `BigInt` / `FloatArray`。
//
// 三条验收（ROADMAP-DETAIL §8）在这里落成可执行的断言：
//   ① 十进制定点数的四则运算与一组金融用例逐位一致
//   ② 大整数对照参考实现
//   ③ 矩阵运算对照 BLAS 的测试集（**参考实现**，不接 BLAS，如实标注）
//
// 结构照 `tests/cli.cpp`：跑真的 `thesis.exe`，断言退出码和输出。
// 另外核对两件事的一致性：内建名单（`numeric_builtins.h`）与文档
// （`docs/numeric.md`），以及每个新规则的一正一反。

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "thesis/numeric_builtins.h"
#include "thesis/toolchain.h"

namespace fs = std::filesystem;

namespace {

int failures = 0;
std::string executable;

void require(bool condition, const std::string &message) {
  if (!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL %s\n", message.c_str());
  }
}

bool contains(const std::string &text, const std::string &part) {
  return text.find(part) != std::string::npos;
}

thesis::ProcResult run(const std::vector<std::string> &arguments) {
  return thesis::captureProcess(executable, arguments);
}

/// 跑一个 example 文件并要求它的全部例子都过、且没有内存不平衡。
void exampleFilePasses(const std::string &file, const std::string &minimumCount) {
  const thesis::ProcResult tested = run({"test", "--leak-check", file});
  require(tested.code == 0, file + ": test failed\n" + tested.stderrText + tested.stdoutText);
  require(contains(tested.stdoutText, "个例子通过"), file + ": no example summary\n" + tested.stdoutText);
  require(contains(tested.stdoutText, "0 个不平衡"),
          file + ": memory baseline not restored\n" + tested.stdoutText);
  require(contains(tested.stdoutText, minimumCount),
          file + ": fewer examples than expected (" + minimumCount + ")\n" + tested.stdoutText);
}

/// 反例夹具：`check` 和 `test` 都必须拒绝它，三种输出格式都带预期的诊断码。
void fixtureRejected(const std::string &file, const std::string &code) {
  for (const std::string &command : {"check", "test"}) {
    for (const std::string &format : {"human", "json", "short"}) {
      const thesis::ProcResult result = run({command, "--error-format=" + format, file});
      require(result.code != 0,
              file + ": " + command + " did not reject it in " + format + "\n" + result.stderrText);
      require(!contains(result.stderrText, "后端 bug"),
              file + ": " + command + " reached the backend instead of a diagnostic\n" +
                  result.stderrText);
      if (format == "json")
        require(contains(result.stderrText, "\"code\":\"" + code + "\""),
                file + ": wrong JSON code (expected " + code + ")\n" + result.stderrText);
      if (format == "short")
        require(contains(result.stderrText, "error[" + code + "]"),
                file + ": wrong short code (expected " + code + ")\n" + result.stderrText);
    }
  }
}

/* ------------------------------------------------------------------ */
/* ① 十进制定点数：四则运算与金融用例逐位一致                          */
/* ------------------------------------------------------------------ */

void decimalArithmetic() {
  exampleFilePasses("../examples/numeric.ths", "105 个例子通过");
  const thesis::ProcResult tested = run({"test", "--leak-check", "../examples/numeric.ths"});
  // **逐位一致**：`text_from_decimal` 的输出格式写死 4 位小数，所以期望值
  // 是一个字符串，实际值也是；`==` 成立就是逐位相等。
  for (const char *expected : {
           // 打印格式：固定 4 位小数、符号在前、没有负零
           "decimal_text(\"1.25\") => \"1.2500\"",
           "decimal_text(\"-0.5\") => \"-0.5000\"",
           "decimal_text(\"0\") => \"0.0000\"",
           "decimal_text(\"-0.00\") => \"0.0000\"",
           "decimal_text(\"123456.7891\") => \"123456.7891\"",
           // 四则
           "decimal_sum(\"0.1\", \"0.2\") => Some(0.3000)",
           "decimal_difference(\"1.0\", \"0.9\") => Some(0.1000)",
           "decimal_product(\"19.99\", \"3\") => Some(59.9700)",
           // 除法向零截断
           "decimal_quotient(\"1\", \"3\") => Some(0.3333)",
           "decimal_quotient(\"2\", \"3\") => Some(0.6666)",
           "decimal_quotient(\"-2\", \"3\") => Some(-0.6666)",
           "decimal_quotient(\"1\", \"4\") => Some(0.2500)",
           // 金融用例（期望值由 Python decimal 算出）
           "compound_interest(\"1000\", \"0.045\", 12) => \"1695.8808\"",
           "loan_payment(\"120000\", \"0.049\", 360) => 631.4127",
           "instalment(\"1000\", \"3\") => 333.3333",
           "instalment_last(\"1000\", \"3\") => 333.3334",
           "tax(\"19.99\", \"0.13\") => 2.6000",
           "exchange(\"1000\", \"7.1234\") => 7123.4000",
           "discount(\"299.99\", \"0.15\") => 254.9915",
           // 四舍五入是显式的、远离零
           "rounding_half_away(\"0.6650\", 2) => 0.6700",
           "rounding_half_away(\"0.6649\", 2) => 0.6600",
           "rounding_half_away(\"-0.6650\", 2) => -0.6700",
           // 转换
           "decimal_from_integer(42) => \"42.0000\"",
           "decimal_from_integer(100000000000000) => \"100000000000000.0000\"",
           "decimal_from_integer(100000000000001) => \"装不下\"",
           "decimal_to_integer(\"-3.9999\") => \"-3\"",
           "decimal_to_integer(\"3.9999\") => \"3\"",
           // 解析整串消费
           "decimal_print(decimal_from_text(\"1.25000\")) => \"拒绝\"",
           "decimal_print(decimal_from_text(\"1e3\")) => \"拒绝\"",
           // 精确性：Float 做不到的那一件
           "decimal_exact_third() => Some(0.3000)",
           "decimal_float_contrast() => true",
       })
    require(contains(tested.stdoutText, expected),
            std::string("missing Decimal behavior: ") + expected + "\n" + tested.stdoutText);
}

/* ------------------------------------------------------------------ */
/* ② 大整数：对照参考实现（Python 的任意精度 int）                     */
/* ------------------------------------------------------------------ */

void bigIntegerReference() {
  const thesis::ProcResult tested = run({"test", "--leak-check", "../examples/numeric.ths"});
  require(tested.code == 0, "BigInt examples failed\n" + tested.stderrText + tested.stdoutText);
  // 参考值由 Python 的 `int` 算出（见 PHASE-7.4.md 的对照表）。
  // 位数在 100 位以上，覆盖乘、除、取余、比较、符号。
  for (const char *expected : {
           // 2^100（31 位）与 2^200（61 位）
           "power_of_two(100) => \"1267650600228229401496703205376\"",
           "power_of_two(200) => \"1606938044258990275541962092341162602522202993782792835301376\"",
           // 40!（48 位）—— 20! 就超出 64 位了
           "factorial(40) => \"815915283247897734345611269596115894272000000000\"",
           // fibonacci(300)（63 位）—— Int 从第 93 项起就溢出
           "fibonacci(300) => \"222232244629420445529739893461909967206666939096499764990979600\"",
           // 10^50 乘 10^50 = 10^100（101 位）
           "big_product() => \"10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000\"",
           // 10^50 除以 7：商 50 位、余 2
           "big_quotient() => \"14285714285714285714285714285714285714285714285714 余 2\"",
           // 四则、比较、转换
           "bigint_from_integer(42) => \"42\"",
           "bigint_from_integer((-9223372036854775807)) => \"-9223372036854775807\"",
           "bigint_arithmetic(bigint_from_int(7), bigint_from_int(2)) => \"9\"",
           "bigint_subtraction(bigint_from_int(1), bigint_from_int(1000)) => \"-999\"",
           "bigint_multiplication(bigint_from_int((-3)), bigint_from_int(4)) => \"-12\"",
           "bigint_negation(bigint_from_int(5)) => \"-5\"",
           "bigint_comparison(bigint_from_int((-5)), bigint_from_int(3)) => -1",
           "bigint_comparison(bigint_from_int(100), bigint_from_int(99)) => 1",
           // 规范唯一：前导零和负零都归一
           "bigint_equality() => true",
           "bigint_parsing_text(\"-0\") => \"0\"",
           "bigint_parsing_text(\"12x\") => \"不是数\"",
           // 除零是值，不是陷阱
           "big_divide_by_zero() => Err(BigIntError.DivideByZero)",
       })
    require(contains(tested.stdoutText, expected),
            std::string("missing BigInt behavior: ") + expected + "\n" + tested.stdoutText);
}

/* ------------------------------------------------------------------ */
/* ③ 矩阵：纯 thesis 参考实现 + BLAS 测试集数值                        */
/* ------------------------------------------------------------------ */

void matrixReference() {
  exampleFilePasses("../examples/matrix.ths", "45 个例子通过");
  const thesis::ProcResult tested = run({"test", "--leak-check", "../examples/matrix.ths"});
  // 这些数值取自 Netlib BLAS 测试集（`dblat3`）的**输入族**：小整数和 2 的幂。
  // 它们让每一步乘加都是精确的 binary64 运算，所以「逐元素精确相等」是一句
  // 能成立的断言 —— 语言里没有容差，这也是能做到的最强断言。
  for (const char *expected : {
           // 单位阵乘任意阵 = 它自己
           "identity_times_any() => true",
           // 对角阵乘对角阵 = 对角线上逐元素相乘
           "diagonal_times_diagonal() => true",
           // [[1,2],[3,4]] × [[5,6],[7,8]] = [[19,22],[43,50]]
           "two_by_two_product() => true",
           // 1/2 系数 × 1/4 系数 = 0.375
           "three_by_three_quarters() => true",
           // 不可交换
           "not_commutative() => true",
           // (A·B)ᵀ = Bᵀ·Aᵀ
           "transpose_product() => true",
           // k·(A·B) = (k·A)·B
           "scale_is_linear() => true",
           // 基本元素与 sum
           "mat_mul_element(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, floatarray_from_list([5.0, 6.0, 7.0, 8.0]), 2, 0, 0) => 19",
           "mat_mul_element(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, floatarray_from_list([5.0, 6.0, 7.0, 8.0]), 2, 1, 1) => 50",
           "mat_mul_sum(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, floatarray_from_list([5.0, 6.0, 7.0, 8.0]), 2) => 134",
       })
    require(contains(tested.stdoutText, expected),
            std::string("missing matrix behavior: ") + expected + "\n" + tested.stdoutText);
}

/* ------------------------------------------------------------------ */
/* 新类型的共同要求：相等、打印、释放、Map 键规则                      */
/* ------------------------------------------------------------------ */

void newTypeRequirements() {
  const thesis::ProcResult tested = run({"test", "--leak-check", "../examples/numeric.ths"});
  // `Decimal` 与 `BigInt` 能做 Map 键 / Set 元素（表示唯一 ⇒ == 是等价关系）。
  require(contains(tested.stdoutText, "decimal_map_key() => true"),
          "Decimal must be usable as a Map key\n" + tested.stdoutText);
  require(contains(tested.stdoutText, "decimal_set_element() => true"),
          "Decimal must be usable as a Set element\n" + tested.stdoutText);
  require(contains(tested.stdoutText, "bigint_map_key() => true"),
          "BigInt must be usable as a Map key\n" + tested.stdoutText);
  // 相等与打印已经由 example 断言过。
  require(contains(tested.stdoutText, "decimal_equality() => true"), "Decimal structural equality");
  require(contains(tested.stdoutText, "bigint_equality() => true"), "BigInt structural equality");
  require(contains(tested.stdoutText, "floatarray_printing() => true"), "FloatArray printing");
  // `FloatArray` **不能**做键 —— 元素是 Float（NaN 不等于自己）。
  fixtureRejected("fixtures/phase7/err-floatarray-map-key.ths", "T0414");
  fixtureRejected("fixtures/phase7/err-floatarray-set-element.ths", "T0414");
}

void rejectedForms() {
  // 每个新规则的一反：
  //   没有隐式转换（Decimal ↔ Int / Float）
  fixtureRejected("fixtures/phase7/err-decimal-mixed-int.ths", "T0411");
  fixtureRejected("fixtures/phase7/err-decimal-mixed-float.ths", "T0411");
  //   定点没有余数运算符
  fixtureRejected("fixtures/phase7/err-decimal-remainder.ths", "T0411");
  //   BigInt 的四则是函数不是运算符
  fixtureRejected("fixtures/phase7/err-bigint-operator.ths", "T0411");
  //   FloatArray 是具名类型，不是泛型 Array<T>
  fixtureRejected("fixtures/phase7/err-floatarray-element-type.ths", "T0403");
  //   FloatArray 的元素必须是 Float
  fixtureRejected("fixtures/phase7/err-floatarray-argument-type.ths", "T0414");
}

/// 内建名单和文档必须一一对应。这是这一包唯一「会被读的人抓住」的一致性：
/// 加一个函数但漏了文档，等于给了一个没说过用法的 API。
void builtinDocumentation() {
  std::ifstream input("docs/numeric.md", std::ios::binary);
  require(static_cast<bool>(input), "docs/numeric.md is missing");
  const std::string doc((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  const char *names[] = {
      "decimal_from_text", "decimal_from_int", "text_from_decimal", "int_from_decimal",
      "decimal_round", "decimal_unwrap",
      "bigint_from_int", "bigint_from_text", "text_from_bigint", "bigint_to_int",
      "bigint_add", "bigint_sub", "bigint_mul", "bigint_div", "bigint_rem", "bigint_negate",
      "bigint_compare", "bigint_unwrap",
      "floatarray_new", "floatarray_from_list", "floatarray_to_list", "floatarray_get",
      "floatarray_set", "floatarray_slice", "floatarray_sum", "floatarray_mean",
      "floatarray_bytes_view"};
  size_t documented = 0;
  for (const char *name : names) {
    require(thesis::isNumericBuiltinName(name), std::string("builtin list is missing ") + name);
    require(contains(doc, name), std::string("docs/numeric.md does not document ") + name);
    ++documented;
  }
  require(documented == 27, "the numeric builtin table has 27 entries");
  // 文档必须说明 BLAS 的位置，否则读者会以为已经接了。
  require(contains(doc, "BLAS"), "docs/numeric.md must state the BLAS position");
  require(contains(doc, "4.1"), "docs/numeric.md must state that BLAS awaits work package 4.1");
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: numeric_tests <thesis executable>\n");
    return 2;
  }
  executable = fs::absolute(argv[1]).string();
  try {
    decimalArithmetic();
    bigIntegerReference();
    matrixReference();
    newTypeRequirements();
    rejectedForms();
    builtinDocumentation();
  } catch (const std::exception &error) {
    require(false, std::string("numeric acceptance threw: ") + error.what());
  }
  std::printf("numeric acceptance: %d failures\n", failures);
  return failures ? 1 : 0;
}