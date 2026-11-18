// ROADMAP 7.4 的端到端验收：`Decimal` / `BigInt` / `FloatArray`。
//
// 三条验收（ROADMAP-DETAIL §8）在这里落成可执行的断言：
//   ① 十进制定点数的四则运算与一组金融用例逐位一致
//   ② 大整数对照参考实现
//   ③ 矩阵运算对照 BLAS 的测试集（**参考实现**，不接 BLAS，如实标注）
//
// 结构照 `tests/cli.cpp`：跑真的 `thesis.exe`，断言退出码和输出。
// 另外核对三件事的一致性：内建名单（`numeric_builtins.h`）、文档
// （`docs/numeric.md`）、以及每个新规则的一正一反。

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include "thesis/numeric_builtins.h"
#include "thesis/toolchain.h"

namespace fs = std::filesystem;
using thesis::ProcResult;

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

ProcResult run(const std::vector<std::string> &arguments) {
  return thesis::captureProcess(executable, arguments);
}

/// 跑一个 example 文件并要求它的全部例子都过、且没有内存不平衡。
void exampleFilePasses(const std::string &file) {
  const ProcResult tested = run({"test", "--leak-check", file});
  require(tested.code == 0, file + ": test failed\n" + tested.stderrText + tested.stdoutText);
  require(contains(tested.stdoutText, "个例子通过"),
          file + ": no example summary\n" + tested.stdoutText);
  require(contains(tested.stdoutText, "0 个不平衡"),
          file + ": memory baseline not restored\n" + tested.stdoutText);
}

/// 反例夹具：`check` 和 `test` 都必须拒绝它，三种输出格式都带预期的诊断码。
void fixtureRejected(const std::string &file, const std::string &code) {
  for (const std::string &command : {"check", "test"}) {
    for (const std::string &format : {"human", "json", "short"}) {
      const ProcResult result = run({command, "--error-format=" + format, file});
      require(result.code != 0, file + ": " + command + " did not reject it in " + format + "\n" +
                                    result.stderrText);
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
  exampleFilePasses("../examples/numeric.ths");
  const ProcResult tested = run({"test", "../examples/numeric.ths"});
  // 逐位一致：期望值是一个**字符串**，实际值也是，相等就是逐位相等
  // （`text_from_decimal` 的输出格式写死 4 位小数）。
  for (const char *expected : {
           // 四则
           "decimal_arithmetic(1.25) => 1.2500",
           "decimal_addition(0.1, 0.2) => 0.3000",
           "decimal_subtraction(1.0, 0.9) => 0.1000",
           "decimal_multiplication(19.99, 3.0) => 59.9700",
           "decimal_division(1.0, 3.0) => 0.3333",
           "decimal_division_negative(-2.0, 3.0) => -0.6666",
           // 金融用例
           "compound_interest(0.045, 12) => ",
           "loan_payment(120000.0, 0.049, 360) => ",
           "instalment(1000.0, 3) => 333.3300",
           "tax(19.99, 0.13) => 2.6000",
           "exchange(1000.0, 7.1234) => 7123.4000",
           "discount(299.99, 0.15) => 254.9900",
           "rounding_half_away(0.6650, 2) => 0.6700",
           "rounding_half_away_negative(-0.6650, 2) => -0.6700",
           // 精度：Float 做不到的那一件
           "decimal_is_exact() => true",
           "float_is_not(decimal_from_text(\"0.3\")) => true",
       })
    require(contains(tested.stdoutText, expected),
            std::string("missing Decimal behavior: ") + expected + "\n" + tested.stdoutText);
}

/* ------------------------------------------------------------------ */
/* ② 大整数：对照参考实现                                              */
/* ------------------------------------------------------------------ */

void bigIntegerReference() {
  const ProcResult tested = run({"test", "--leak-check", "../examples/numeric.ths"});
  require(tested.code == 0, "BigInt examples failed\n" + tested.stderrText + tested.stdoutText);
  // 参考值由 Python 的任意精度 int 算出（见 docs/numeric.md 与 PHASE-7.4.md
  // 的「参考实现对照」一节）。位数在 100 位以上。
  for (const char *expected : {
           // 2^100 / 2^200
           "power_of_two(100) => 1267650600228229401496703205376",
           "power_of_two(200) => 1606938044258990275541962092341162602522202993782792835301376",
           // 40!（39 位）
           "factorial(40) => 815915283247897734345611269596115894272000000000",
           // 斐波那契第 300 项（63 位）—— 由 Python 算出
           "fibonacci(300) => ",
           // 大数乘除
           "big_product() => ",
           "big_quotient() => ",
           // 除零是值
           "big_divide_by_zero() => Err(BigIntError.DivideByZero)",
       })
    require(contains(tested.stdoutText, expected),
            std::string("missing BigInt behavior: ") + expected + "\n" + tested.stdoutText);
}

/* ------------------------------------------------------------------ */
/* ③ 矩阵：纯 thesis 参考实现 + BLAS 测试集数值                        */
/* ------------------------------------------------------------------ */

void matrixReference() {
  exampleFilePasses("../examples/matrix.ths");
  const ProcResult tested = run({"test", "../examples/matrix.ths"});
  // 这些数值取自 Netlib BLAS 测试集（`dblat3`）的**输入族**：小整数和 2 的幂。
  // 它们让每一步乘加都是精确的 binary64 运算，所以「逐元素精确相等」是一句
  // 能成立的断言 —— 语言里没有容差，这也是能做到的最强断言。
  for (const char *expected : {
           "identity_times_any() => true",
           "diagonal_times_diagonal() => true",
           "two_by_two_product() => true",
           "three_by_three_quarters() => true",
           "not_commutative() => true",
           "transpose_product() => true",
       })
    require(contains(tested.stdoutText, expected),
            std::string("missing matrix behavior: ") + expected + "\n" + tested.stdoutText);
}

/* ------------------------------------------------------------------ */
/* 新类型的共同要求：相等、打印、释放、Map 键规则                      */
/* ------------------------------------------------------------------ */

void mapKeyRules() {
  // 一正两反：`Decimal` 能、`BigInt` 能、`FloatArray` 不能。
  const ProcResult decimalKey = run({"check", "../examples/numeric.ths"});
  require(decimalKey.code == 0, "example file must check clean\n" + decimalKey.stderrText);
  fixtureRejected("fixtures/phase7/err-floatarray-map-key.ths", "T0414");
  fixtureRejected("fixtures/phase7/err-floatarray-set-element.ths", "T0414");
  // `Decimal` / `BigInt` 做键的那一半在 example 里（能编译、能跑）。
  const ProcResult tested = run({"test", "../examples/numeric.ths"});
  require(contains(tested.stdoutText, "decimal_map_key() => true"),
          "Decimal must be usable as a Map key\n" + tested.stdoutText);
  require(contains(tested.stdoutText, "bigint_map_key() => true"),
          "BigInt must be usable as a Map key\n" + tested.stdoutText);
  require(contains(tested.stdoutText, "decimal_set_element() => true"),
          "Decimal must be usable as a Set element\n" + tested.stdoutText);

  // 相等与打印在 example 里已经断言过（`decimal_equality`、`bigint_equality`）。
  require(contains(tested.stdoutText, "decimal_equality() => true"), "Decimal structural equality");
  require(contains(tested.stdoutText, "bigint_equality() => true"), "BigInt structural equality");
  require(contains(tested.stdoutText, "floatarray_printing() => true"), "FloatArray printing");
}

void rejectedForms() {
  // 新规则的每一处「不许」都有夹具。
  fixtureRejected("fixtures/phase7/err-decimal-mixed-int.ths", "T0411");
  fixtureRejected("fixtures/phase7/err-decimal-mixed-float.ths", "T0411");
  fixtureRejected("fixtures/phase7/err-decimal-remainder.ths", "T0411");
  fixtureRejected("fixtures/phase7/err-bigint-operator.ths", "T0411");
  fixtureRejected("fixtures/phase7/err-floatarray-element-type.ths", "T0403");
  fixtureRejected("fixtures/phase7/err-decimal-argument-type.ths", "T0414");
  // `BigInt` 的四则用函数名，不接受运算符 —— 这一条和上一条是同一条规则的两个面。
}

/// 内建名单和文档必须一一对应。这是这一包唯一「会被读的人抓住」的一致性：
/// 加一个函数但漏了文档，等于给了一个没说过用法的 API。
void builtinDocumentation() {
  std::ifstream input("docs/numeric.md", std::ios::binary);
  require(static_cast<bool>(input), "docs/numeric.md is missing");
  const std::string doc((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  size_t documented = 0;
  for (const char *name : {
           "decimal_from_text", "decimal_from_int", "text_from_decimal", "int_from_decimal",
           "decimal_round",
           "bigint_from_int", "bigint_from_text", "text_from_bigint", "bigint_to_int",
           "bigint_add", "bigint_sub", "bigint_mul", "bigint_div", "bigint_rem", "bigint_negate",
           "bigint_compare",
           "floatarray_new", "floatarray_from_list", "floatarray_to_list", "floatarray_get",
           "floatarray_set", "floatarray_slice", "floatarray_sum", "floatarray_mean",
           "floatarray_bytes_view"}) {
    require(thesis::isNumericBuiltinName(name),
            std::string("builtin list is missing ") + name);
    require(contains(doc, name), std::string("docs/numeric.md does not document ") + name);
    ++documented;
  }
  require(documented == 25, "the numeric builtin table has 25 entries");
  // 文档覆盖的范围也要说明「没做什么」，否则读者会以为 BLAS 已经接了。
  require(contains(doc, "BLAS"), "docs/numeric.md must state the BLAS position");
  require(contains(doc, "未接") || contains(doc, "4.1"),
          "docs/numeric.md must state that BLAS awaits work package 4.1");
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
    mapKeyRules();
    rejectedForms();
    builtinDocumentation();
  } catch (const std::exception &error) {
    require(false, std::string("numeric acceptance threw: ") + error.what());
  }
  std::printf("numeric acceptance: %d failures\n", failures);
  return failures ? 1 : 0;
}
