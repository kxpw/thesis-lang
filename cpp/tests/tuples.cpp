// 元组（1.0 之后新增的语法）：构造、解构、相等、以及不该通过的形状。
//
// 跑法和其他端到端用例一样：把源码写到临时文件，再让真的 `thesis` 跑。
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include "thesis/toolchain.h"

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const auto dir = std::filesystem::temp_directory_path() /
      ("thesis-tuples-" + std::to_string(std::random_device{}()));
  if (!std::filesystem::create_directory(dir)) return 2;
  int failures = 0, cases = 0;
  const auto test = [&](const char *name, const std::string &source,
                        const std::string &expected, bool good = true) {
    ++cases;
    const auto file = dir / "main.ths";
    { std::ofstream out(file, std::ios::binary); out << source; if (!out.good()) { ++failures; return; } }
    const auto r = thesis::captureProcess(argv[1], {good ? "test" : "check", file.string()});
    if ((good ? r.code != 0 : r.code == 0) ||
        (r.stdoutText + r.stderrText).find(expected) == std::string::npos) {
      ++failures;
      std::printf("FAIL %s (%d)\n%s%s\n", name, r.code, r.stdoutText.c_str(), r.stderrText.c_str());
    }
  };

  test("tuple literal and return", R"THS(fn pair(a: Int, b: Text) -> (Int, Text)
  intent "pair two values"
  example pair(1, "x") => (1, "x")
  otherwise → (a, b)
)THS", "pair(1, \"x\") => (1, \"x\")");

  test("destructuring binds each field", R"THS(fn fst(t: (Int, Text)) -> Int
  intent "take the first field"
  let (a, b) = t
  otherwise → a
fn value() -> Int
  intent "end to end"
  example value() => 2
  otherwise → fst((2, "y"))
)THS", "value() => 2");

  test("underscore skips a field", R"THS(fn second(t: (Int, Text)) -> Text
  intent "take the second field"
  let (_, b) = t
  otherwise → b
fn value() -> Text
  intent "end to end"
  example value() => "z"
  otherwise → second((1, "z"))
)THS", "value() => \"z\"");

  test("nested tuples destructure twice", R"THS(fn nested() -> ((Int, Int), Text)
  intent "nested tuple"
  example nested() => ((1, 2), "p")
  otherwise → ((1, 2), "p")
fn sum() -> Int
  intent "two levels"
  let (inner, _) = nested()
  let (a, b) = inner
  otherwise → a + b
fn value() -> Int
  intent "end to end"
  example value() => 3
  otherwise → sum()
)THS", "value() => 3");

  test("tuple equality compares every field", R"THS(fn same(a: (Int, Text), b: (Int, Text)) -> Bool
  intent "structural equality"
  example same((1, "x"), (1, "x")) => true
  example same((1, "x"), (2, "x")) => false
  otherwise → a == b
)THS", "same((1, \"x\"), (1, \"x\")) => true");

  test("parenthesised value is not a tuple", R"THS(fn value() -> Int
  intent "parens do not make a tuple"
  example value() => 7
  otherwise → (7)
)THS", "value() => 7");

  // Float 本身是可比的（1.7 的精确比较），所以 (Float, Int) 也可比。
  // 真正不可比的是闭包字段 —— 用它钉住「逐字段判断」这条规则。
  test("tuple with a closure field is not comparable", R"THS(fn same(a: (Fn<Int> -> Int, Int), b: (Fn<Int> -> Int, Int)) -> Bool
  intent "closure fields make the tuple incomparable"
  otherwise → a == b
)THS", "不能作结构比较", false);

  test("tuple cannot be a Map key", R"THS(fn main(out: Console) -> Unit
  intent "tuple keys are rejected"
  let m: Map<(Int, Int), Text> = map_new()
  otherwise → println(out, "x")
)THS", "元组暂不能作为 Map 的键", false);

  test("destructuring arity must match", R"THS(fn f(t: (Int, Int, Int)) -> Int
  intent "too few names"
  let (a, b) = t
  otherwise → a + b
)THS", "解构的字段数和右边对不上", false);

  std::filesystem::remove_all(dir);
  std::printf("元组：%d 个用例，%d 个失败\n", cases, failures);
  return failures == 0 ? 0 : 1;
}
