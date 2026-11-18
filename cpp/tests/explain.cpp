// 标准③：`thesis explain` 正文里提到的写法，抽出来确实触发那条码或者确实通过。
//
// 为什么不是子串断言：子串断言只能证明「这句话还在」，证明不了「这句话是真的」。
// 这张表把每条说明里的关键写法写成一个最小程序，双向核对：
//   - 说明里必须出现这段写法（改写说明却忘了改这里，测试就红）；
//   - 程序必须真的报出这条码，或者真的通过（说明和行为漂移，测试也红）。
#include <cstdio>
#include <string>
#include <vector>

#include "thesis/codes.h"
#include "thesis/examples.h"
#include "thesis/parser.h"
#include "thesis/run.h"

using namespace thesis;

namespace {

int failures = 0;
int checks = 0;

struct Claim {
  const char *code;    // 看哪条说明；也应当是拒绝型程序的期望码
  const char *snippet; // 这条说明里必须出现的写法
  const char *expect;  // 期望报出的码；空串表示「这段程序必须通过」（说明里的改法）
  const char *source;  // 最小程序
  const char *note;    // 为什么这条写法能证明说明正文
};

/// 说明正文里出现过的写法 → 一个真的跑得起来的最小程序。
/// 一半是「这样写会报这条码」，一半是「说明给的改法真的能过」。
const Claim kClaims[] = {
    {"T0101", "两个空格", "T0101", "fn f(n: Int) -> Int\n\tintent \"x\"\n\totherwise → n\n",
     "T0101 讲的就是把 tab 换成两个空格"},
    {"T0204", "-> Unit", "", "fn f() -> Unit\n  intent \"x\"\n  otherwise → ()\n",
     "T0204 说没有返回值就写 -> Unit，这段就是合法形态"},
    {"T0206", "derive", "T0206", "fn derive() -> Int\n  intent \"x\"\n  otherwise → 1\n",
     "T0206 说 derive 是保留词，不能当名字"},
    {"T0402", "enum", "", "enum ParseError\n  Empty\n\nfn f() -> Result<Int, ParseError>\n  intent \"x\"\n  otherwise → Ok(1)\n",
     "T0402 说错误类型必须是 enum，这段就是一个具名错误"},
    {"T0404", "Bool", "T0404", "fn f(n: Int) -> Int\n  intent \"x\"\n  when 1 → 2\n  otherwise → 1\n",
     "T0404 说 when 的条件必须是 Bool"},
    {"T0406", "when x == 1", "", "fn f(n: Int) -> Int\n  intent \"x\"\n  otherwise → when n == 1 → 1 otherwise → 0\n",
     "T0406 的改法就是写成比较，这段是合法形态"},
    {"T0413", "按签名", "T0413", "fn g(a: Int, b: Int) -> Int\n  intent \"x\"\n  otherwise → a\n\nfn f() -> Int\n  intent \"x\"\n  otherwise → g(1)\n",
     "T0413 说参数个数要按签名给全"},
    {"T0418", "Res.Ok(0)", "T0418", "enum Res\n  Ok(code: Int)\n  Bad\n\nfn f() -> Int\n  intent \"x\"\n  otherwise → match Res.Ok\n    Res.Ok(c) → c\n    Res.Bad → 0\n",
     "T0418 说带字段的变体要写成调用"},
    {"T0420", "S.A", "T0420", "enum S\n  A\n  B\n\nfn f() -> Int\n  intent \"x\"\n  otherwise → S.A(1)\n",
     "T0420 说不带字段的变体不能加括号"},
    {"T0429", "let", "T0429", "fn f() -> Int\n  intent \"x\"\n  const MAX = 1\n  MAX = 2\n  otherwise → MAX\n",
     "T0429 说 const 不能被赋值，需要可变就用 let"},
    {"T0431", "otherwise →", "T0431", "enum S\n  A\n  B\n\nfn f(s: S) -> Int\n  intent \"x\"\n  otherwise → match s\n    S.A → 1\n",
     "T0431 说 match 要么写全，要么用 otherwise 收尾"},
    {"T0438", "match", "T0438", "enum S\n  A(v: Int)\n  B\n\nfn f(s: S) -> Int\n  intent \"x\"\n  otherwise → s.v\n",
     "T0438 说多变体枚举要 match 解构，不能直接取字段"},
    {"T0444", "List<元素类型>", "T0444", "fn f(xs: List<Int, Int>) -> Int\n  intent \"x\"\n  otherwise → 1\n",
     "T0444 说 List 只收一个元素类型"},
    {"T0451", "::<", "", "fn id<T>(x: T) -> T\n  intent \"x\"\n  otherwise → x\n\nfn f() -> Int\n  intent \"x\"\n  otherwise → id::<Int>(1)\n",
     "T0451 的改法之一是显式写 ::<类型>"},
    {"T0457", "End", "T0457", "enum S\n  Next(next: S)\n\nfn f(s: S) -> Int\n  intent \"x\"\n  otherwise → 1\n",
     "T0457 说递归枚举需要有限构造基底"},
    {"T0458", "1.5", "", "fn f() -> Float\n  intent \"x\"\n  otherwise → 1.5\n",
     "T0458 说用可表示的有限字面量，1.5 就是一个"},
    {"T0459", "map_put(x, key, value)", "", "fn f(m: Map<Text, Int>) -> Map<Text, Int>\n  intent \"x\"\n  otherwise → map_put(m, \"k\", 1)\n",
     "T0459 说更新要单独写成赋值右侧"},
    {"T0460", "None", "", "fn f() -> Option<Int>\n  intent \"x\"\n  otherwise → None\n",
     "T0460 说表达式里的空值统一写成 None"},
};

/// 跑一遍 `check` 的前半段（规则 + 推断）：返回报出的码，通过返回空串。
std::string codeOf(const std::string &source) {
  try {
    Compiled c = compileFrontend(source, "claim.ths");
    const auto examples = collectExampleSpecs(c.program);
    checkBackend(c, examples);
  } catch (const ThesisError &e) {
    return e.code == DiagCode::None ? std::string("<无码>") : std::string(codeId(e.code));
  } catch (const std::exception &) {
    return "<异常>";
  }
  return std::string();
}

void verify(const Claim &c) {
  ++checks;
  const std::string explain = codeExplain(codeFromId(c.code));
  if (explain.find(c.snippet) == std::string::npos) {
    ++failures;
    std::printf("FAIL %s: 说明里不再出现 `%s`（%s）\n", c.code, c.snippet, c.note);
  }
  const std::string got = codeOf(c.source);
  if (got != c.expect) {
    ++failures;
    std::printf("FAIL %s: 期望 %s，实际 %s（%s）\n", c.code,
                c.expect[0] ? c.expect : "通过", got.empty() ? "通过" : got.c_str(), c.note);
  }
}

/// 说明正文必须每次都讲清「怎么改」。
void every_explanation_has_a_fix() {
  for (std::size_t i = 0; i < diagCodeCount(); ++i) {
    const DiagCode code = diagCodeAt(i);
    ++checks;
    if (std::string(codeExplain(code)).find("改法：") == std::string::npos) {
      ++failures;
      std::printf("FAIL %s: 说明里没有「改法：」\n", codeId(code));
    }
  }
}

}  // namespace

int main() {
  for (const Claim &c : kClaims) verify(c);
  every_explanation_has_a_fix();
  if (failures) {
    std::printf("%d 个失败 / %d 项检查\n", failures, checks);
    return 1;
  }
  std::printf("explain 自证：%d 项检查全部成立\n", checks);
  return 0;
}
