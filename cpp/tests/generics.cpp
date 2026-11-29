// Generic language behavior through the current worktree's native CLI.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include "thesis/toolchain.h"
#include "thesis/run.h"
#include "thesis/types.h"
#include "thesis/parser.h"
#include "thesis/format.h"
#include "thesis/source_format.h"

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const auto dir = std::filesystem::temp_directory_path() /
      ("thesis-generics-" + std::to_string(std::random_device{}()));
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
      ++failures; std::printf("FAIL %s (%d)\n%s%s\n", name, r.code, r.stdoutText.c_str(), r.stderrText.c_str());
    }
  };
  test("user trait Int static dispatch", R"THS(trait Measure
  fn measure(self: Self) -> Int
impl Measure for Int
  fn measure(self: Int) -> Int
    intent "measure an integer"
    otherwise → self + 1
fn measured<T: Measure>(x: T) -> Int
  intent "dispatch a constrained method"
  otherwise → Measure.measure(x)
fn value() -> Int
  intent "instantiate a user trait"
  example value() => 42
  otherwise → measured(41)
)THS", "value() => 42");
  const std::string trait = "trait Measure\n  fn measure(self: Self) -> Int\n";
  const std::string intImpl = "impl Measure for Int\n  fn measure(self: Int) -> Int\n    intent \"measure\"\n    otherwise → self + 1\n";
  const std::string constrained = "fn measured<T: Measure>(x: T) -> Int\n  intent \"measure generically\"\n  otherwise → Measure.measure(x)\n";
  test("enum payload user trait", trait +
      "enum Number\n  Value(value: Int)\nimpl Measure for Number\n  fn measure(self: Number) -> Int\n    intent \"measure enum\"\n    otherwise → match self\n      Number.Value(value) → value\n" + constrained +
      "fn value() -> Int\n  intent \"enum dispatch\"\n  example value() => 42\n  otherwise → measured(Number.Value(42))\n", "value() => 42");
  test("missing trait method", trait + "impl Measure for Int\n  fn other(self: Int) -> Int\n    intent \"extra\"\n    otherwise → self\n", "trait 里没有这个方法", false);
  test("missing one of several methods", trait + "  fn second(self: Self) -> Int\n" + intImpl, "实现里缺了 trait 方法", false);
  test("wrong impl receiver", trait + "impl Measure for Int\n  fn measure(self: Bool) -> Int\n    intent \"wrong\"\n    otherwise → 1\n", "方法的参数类型和 trait 对不上", false);
  test("wrong impl argument count", trait + "impl Measure for Int\n  fn measure(self: Int, extra: Int) -> Int\n    intent \"wrong\"\n    otherwise → self\n", "方法签名和 trait 对不上", false);
  test("wrong impl return", trait + "impl Measure for Int\n  fn measure(self: Int) -> Bool\n    intent \"wrong\"\n    otherwise → true\n", "方法的返回类型和 trait 对不上", false);
  test("duplicate impl", trait + intImpl + intImpl, "同一个 trait 对同一个类型实现了两次", false);
  test("unsatisfied generic constraint", trait + intImpl + constrained + "fn value() -> Int\n  intent \"unsatisfied\"\n  otherwise → measured(true)\n", "没有实现 Measure", false);
  test("unknown unused constraint", "fn unused<T: Missing>(x: T) -> T\n  intent \"unused\"\n  otherwise → x\n", "Missing", false);
  test("trait value rejected", trait + "fn value(x: Measure) -> Int\n  intent \"dynamic forbidden\"\n  otherwise → 1\n", "不支持动态 trait 对象", false);
  test("associated type rejected", "trait Measure\n  type Item\n", "trait 不支持关联类型", false);
  test("generic trait rejected", "trait Measure<T>\n  fn measure(self: Self) -> Int\n", "trait 不支持类型参数", false);
  test("impl method intent checked", trait + "impl Measure for Int\n  fn measure(self: Int) -> Int\n    otherwise → self\n", "intent", false);
  test("impl method final clause checked", trait + "impl Measure for Int\n  fn measure(self: Int) -> Int\n    intent \"incomplete\"\n    when true → self\n", "otherwise", false);
  test("trait signature unknown type", "trait Measure\n  fn measure(self: Self, x: Unknown) -> Int\n", "Unknown", false);
  test("trait signature unnamed Result error rejected", "enum Payload\n  Value(value: Int)\ntrait Measure\n  fn measure(self: Self) -> Result<Payload, Int>\n", "错误类型必须是 enum", false);
  test("multiple trait constraints", trait + intImpl +
      "trait Copy\n  fn copy(self: Self) -> Self\nimpl Copy for Int\n  fn copy(self: Int) -> Int\n    intent \"copy\"\n    otherwise → self\nfn value<T: Measure + Copy>(x: T) -> Int\n  intent \"combine constraints\"\n  example value(41) => 42\n  otherwise → Measure.measure(Copy.copy(x))\n", "value(41) => 42");
  test("constrained enum declaration", trait + intImpl +
      "enum Box<T: Measure>\n  Value(value: T)\nfn value() -> Int\n  intent \"enum constraint\"\n  example value() => 42\n  otherwise → match Box::<Int>.Value(41)\n    Box.Value(x) → Measure.measure(x)\n", "value() => 42");
  test("constrained enum rejects missing impl", trait +
      "enum Box<T: Measure>\n  Value(value: T)\nfn value(x: Box<Int>) -> Int\n  intent \"enum constraint\"\n  otherwise → 1\n", "没有实现 Measure", false);
  test("concrete generic enum impl", trait +
      "enum Box<T>\n  Value(value: T)\nimpl Measure for Box<Int>\n  fn measure(self: Box<Int>) -> Int\n    intent \"measure concrete box\"\n    otherwise → match self\n      Box.Value(value) → value\n" + constrained +
      "fn value() -> Int\n  intent \"concrete generic enum\"\n  example value() => 42\n  otherwise → measured(Box::<Int>.Value(42))\n", "value() => 42");
  test("impl order independent constrained target", trait +
      "enum Box<T: Measure>\n  Value(value: T)\ntrait Read\n  fn read(self: Self) -> Int\nimpl Read for Box<Int>\n  fn read(self: Box<Int>) -> Int\n    intent \"read constrained box\"\n    otherwise → match self\n      Box.Value(value) → value\n" + intImpl +
      "fn value() -> Int\n  intent \"impl ordering\"\n  example value() => 42\n  otherwise → Read.read(Box::<Int>.Value(42))\n", "value() => 42");
  test("substituted unnamed Result error rejected", "trait Make\n  fn make(self: Self) -> Result<Self, Int>\nenum Payload\n  Value(value: Int)\nimpl Make for Payload\n  fn make(self: Payload) -> Result<Payload, Int>\n    intent \"unnamed error\"\n    otherwise → Ok(self)\n", "错误类型必须是 enum", false);
  test("impl Option through a bound", "trait Next\n  fn next(self: Self) -> Option<Int>\nimpl Next for Int\n  fn next(self: Int) -> Option<Int>\n    intent \"optional successor\"\n    otherwise → Some(self + 1)\nfn next<T: Next>(x: T) -> Option<Int>\n  intent \"hand the trait result back\"\n  otherwise → Next.next(x)\nfn value() -> Option<Int>\n  intent \"generic optional method\"\n  example value() => Some(42)\n  otherwise → next(41)\n", "Some(42)");
  test("impl Result through a bound", "enum Fault\n  Bad\ntrait Next\n  fn next(self: Self) -> Result<Int, Fault>\nimpl Next for Int\n  fn next(self: Int) -> Result<Int, Fault>\n    intent \"result successor\"\n    otherwise → Ok(self + 1)\nfn value<T: Next>(x: T) -> Result<Int, Fault>\n  intent \"hand the trait Result back\"\n  example value(41) => Ok(42)\n  otherwise → Next.next(x)\n", "Ok(42)");
  test("trait duplicate methods", trait + "  fn measure(self: Self) -> Int\n", "trait 里有两个同名方法", false);
  // 1.0 之后：泛型 impl 支持；**兜底**写法（目标是类型参数本身）仍然拒绝。
  test("blanket impl rejected", trait + "impl<T> Measure for T\n  fn measure(self: T) -> Int\n    intent \"blanket\"\n    otherwise → 0\n", "impl 不支持兜底写法", false);
  test("generic impl over a type constructor accepted", trait +
      "impl<T> Measure for List<T>\n  fn measure(self: List<T>) -> Int\n    intent \"count\"\n    otherwise → len(self)\n" +
      "fn value(xs: List<Int>) -> Int\n  intent \"use generic impl\"\n  example value([1, 2]) => 2\n  otherwise → Measure.measure(xs)\n",
      "value([1, 2]) => 2");
  test("unused generic impl parameter rejected", trait +
      "impl<T> Measure for List<Int>\n  fn measure(self: List<Int>) -> Int\n    intent \"unused\"\n    otherwise → 0\n",
      "没有出现在目标类型里", false);
  test("overlapping generic impls rejected", trait +
      "impl<T> Measure for List<T>\n  fn measure(self: List<T>) -> Int\n    intent \"a\"\n    otherwise → 0\n" +
      "impl<U> Measure for List<U>\n  fn measure(self: List<U>) -> Int\n    intent \"b\"\n    otherwise → 0\n" +
      "fn value(xs: List<Int>) -> Int\n  intent \"overlap\"\n  otherwise → Measure.measure(xs)\n",
      "泛型 impl 重叠", false);
  test("generic impl example rejected", trait +
      "impl<T> Measure for List<T>\n  fn measure(self: List<T>) -> Int\n    intent \"ex\"\n    example measure([1]) => 1\n    otherwise → 0\n",
      "泛型 impl 的方法不能写 example", false);
  test("concrete impl still wins over generic", trait +
      "impl<T> Measure for List<T>\n  fn measure(self: List<T>) -> Int\n    intent \"generic\"\n    otherwise → len(self)\n" +
      "impl Measure for List<Int>\n  fn measure(self: List<Int>) -> Int\n    intent \"concrete\"\n    otherwise → 100\n" +
      "fn ints(xs: List<Int>) -> Int\n  intent \"concrete wins\"\n  example ints([1, 2]) => 100\n  otherwise → Measure.measure(xs)\n" +
      "fn texts(xs: List<Text>) -> Int\n  intent \"generic fallback\"\n  example texts([\"a\"]) => 1\n  otherwise → Measure.measure(xs)\n",
      "ints([1, 2]) => 100");
  test("dynamic trait explicit rejected", trait + "fn value(x: dyn Measure) -> Int\n  intent \"dynamic\"\n  otherwise → 0\n", "不支持动态 trait 对象", false);
  test("recursive trait static dispatch", "trait Count\n  fn count(self: Self) -> Int\nimpl Count for Int\n  fn count(self: Int) -> Int\n    intent \"recurse through the same static implementation\"\n    when self <= 0 → 0\n    otherwise → 1 + Count.count(self - 1)\nfn value<T: Count>(x: T) -> Int\n  intent \"constrained recursive dispatch\"\n  example value(5) => 5\n  otherwise → Count.count(x)\n", "value(5) => 5");
  test("same specialization constrained recursion", trait + intImpl + "fn recurse<T: Measure>(x: T, n: Int) -> Int\n  intent \"reuse a constrained specialization\"\n  when n <= 0 → Measure.measure(x)\n  otherwise → recurse(x, n - 1)\nfn value() -> Int\n  intent \"recursive generic traits\"\n  example value() => 42\n  otherwise → recurse(41, 5)\n", "value() => 42");
  test("duplicate impl methods", trait + "impl Measure for Int\n  fn measure(self: Int) -> Int\n    intent \"first\"\n    otherwise → self\n  fn measure(self: Int) -> Int\n    intent \"second\"\n    otherwise → self\n", "重复定义", false);
  test("non-generic trait arguments rejected", trait + "fn value<T: Measure<Int>>(x: T) -> Int\n  intent \"invalid constraint\"\n  otherwise → 0\n", "约束必须是本文件声明的非泛型 trait", false);
  test("trait first parameter required", "trait Measure\n  fn measure(x: Int) -> Int\n", "self: Self", false);
  test("trait signature nested arity", "trait Measure\n  fn measure(self: Self) -> Option<Int, Self>\n", "一个类型参数", false);
  test("impl default forbidden", trait + "impl Measure for Int\n  fn measure(self: Int = 0) -> Int\n    intent \"default receiver\"\n    otherwise → self\n", "方法的参数类型和 trait 对不上", false);
  test("dependent method requires a bound", trait + intImpl +
      "fn unbounded<T>(x: T) -> Int\n  intent \"must declare a bound\"\n  otherwise → Measure.measure(x)\nfn value() -> Int\n  intent \"reject unbounded dispatch\"\n  otherwise → unbounded(1)\n", "依赖类型的方法要先声明 trait 约束", false);
  test("unused trait method name checked", trait +
      "fn unused<T: Measure>(x: T) -> Int\n  intent \"unknown method in template\"\n  otherwise → Measure.absent(x)\n", "trait 里没有这个方法", false);
  test("unused trait method arity checked", trait +
      "fn unused<T: Measure>(x: T) -> Int\n  intent \"wrong arity in template\"\n  otherwise → Measure.measure(x, x)\n", "trait 方法 measure 的参数个数不对", false);
  test("impl method examples", trait + "impl Measure for Int\n  fn measure(self: Int) -> Int\n    intent \"method with example\"\n    example measure(41) => 42\n    otherwise → self + 1\n", "measure(41) => 42");
  const std::string identity = "fn identity<T>(x: T) -> T\n  intent \"return the input\"\n  otherwise → x\n";
  test("identity inference", identity +
       "fn value() -> Int\n  intent \"infer a type\"\n  example value() => 42\n  otherwise → identity(42)\n", "value() => 42");
  test("identity explicit Text", identity +
       "fn value() -> Text\n  intent \"select a type\"\n  example value() => \"hello\"\n  otherwise → identity::<Text>(\"hello\")\n", "hello");
  test("generic enum Text match",
       "enum Box<T>\n  Value(value: T)\n  Empty\n"
       "fn unwrap(x: Box<Text>) -> Text\n  intent \"read a box\"\n  otherwise → match x\n    Box.Value(value) → value\n    Box.Empty → \"empty\"\n"
       "fn value() -> Text\n  intent \"construct a box\"\n  example value() => \"hello\"\n  otherwise → unwrap(Box::<Text>.Value(\"hello\"))\n", "hello");
  test("two parameters and Fn substitution", R"THS(fn apply<T, U>(x: T, f: Fn<T> -> U) -> U
  intent "apply a typed closure"
  otherwise → f(x)
fn value() -> Text
  intent "infer both parameters"
  example value() => "yes"
  otherwise → apply(1, |n: Int| → "yes")
)THS", "yes");
  test("nested List Option", identity + R"THS(fn value() -> Int
  intent "keep nested types"
  example value() => 7
  let xs = identity([Some([7])])
  otherwise → match list_get(xs, 0)
    Option.Some(items) → match items
      Option.Some(values) → match list_get(values, 0)
        Option.Some(value) → value
        Option.None → 0
      Option.None → 0
    Option.None → 0
)THS", "value() => 7");
  test("recursive specialization", R"THS(fn repeat<T>(x: T, n: Int) -> T
  intent "recurse at the same type"
  when n > 0 → repeat(x, n - 1)
  otherwise → x
fn value() -> Text
  intent "run recursive generic"
  example value() => "done"
  otherwise → repeat("done", 3)
)THS", "done");
  test("inconsistent inferred types", R"THS(fn first<T>(a: T, b: T) -> T
  intent "same type only"
  otherwise → a
fn value() -> Int
  intent "reject mixed types"
  otherwise → first(1, "bad")
)THS", "同一个类型参数被推成了两种类型", false);
  test("explicit mismatch", identity + R"THS(fn value() -> Int
  intent "reject a wrong explicit type"
  otherwise → identity::<Text>(1)
)THS", "参数", false);
  test("unbound type", R"THS(fn make<T>() -> T
  intent "no argument can bind T"
  otherwise → make::<T>()
fn value() -> Int
  intent "reject an unbound variable"
  otherwise → make()
)THS", "推不出类型参数 T 的具体类型", false);
  test("infinite specialization", R"THS(fn grow<T>(x: T) -> Int
  intent "must stop type growth"
  otherwise → grow([x])
fn value() -> Int
  intent "start growth"
  otherwise → grow(1)
)THS", "泛型类型的嵌套超过 32 层", false);
  test("unused invalid name", R"THS(fn unused<T>(x: T) -> T
  intent "must validate free names"
  otherwise → absent
)THS", "absent", false);
  test("unused invalid operation", R"THS(fn unused<T>(x: T) -> Int
  intent "must validate independent expressions"
  otherwise → 1 + "bad"
)THS", "不能用", false);
  test("nested generic enums and heterogeneous variants", R"THS(enum Box<T>
  Value(value: T)
  Empty
enum Mixed<T>
  Number(n: Int)
  Value(value: T)
fn unwrap<T>(b: Box<T>, fallback: T) -> T
  intent "unwrap a generic payload"
  otherwise → match b
    Box.Value(x) → x
    Box.Empty → fallback
fn value() -> Text
  intent "keep nested aggregates and Text distinct from Int"
  example value() => "safe"
  let inner = unwrap(Box::<Box<Text>>.Value(Box::<Text>.Value("safe")), Box::<Text>.Empty)
  let value = unwrap(inner, "bad")
  otherwise → match Mixed::<Text>.Value(value)
    Mixed.Number(n) → "bad"
    Mixed.Value(s) → s
)THS", "safe");
  test("nested Result substitution", R"THS(enum Fault
  Bad
fn forward<T, U>(x: Result<T, U>) -> Result<T, U>
  intent "pass a Result through unchanged"
  otherwise → x
fn value() -> Result<Int, Fault>
  intent "pass a Result through a concrete specialization"
  example value() => Ok(8)
  otherwise → forward::<Int, Fault>(Ok(8))
)THS", "Ok(8)");
  const auto module = dir / "helpers.ths";
  { std::ofstream out(module); out << R"THS(pub enum Box<T>
  Value(value: T)
  Empty
fn helper<T>(x: T) -> T
  intent "private generic helper"
  otherwise → x
pub fn identity<T>(x: T) -> T
  intent "call a private helper"
  otherwise → helper(x)
)THS"; }
  test("import generic and private helper", R"THS(import helpers as h
fn value() -> Text
  intent "resolve a generic module"
  example value() => "module"
  otherwise → match h.Box::<Text>.Value(h.identity::<Text>("module"))
    h.Box.Value(x) → x
    h.Box.Empty → "bad"
)THS", "module");
  { std::ofstream out(dir / "other.ths"); out << "pub enum Box<T>\n  Value(value: T)\n  Empty\n"; }
  test("distinct module nominal identity", R"THS(import helpers as a
import other as b
fn accept(x: a.Box<Int>) -> Int
  intent "require the exact module identity"
  otherwise → 1
fn value() -> Int
  intent "reject the other module's enum"
  otherwise → accept(b.Box::<Int>.Value(1))
)THS", "参数", false);
  test("wrong enum type argument", R"THS(enum Box<T>
  Value(value: T)
  Empty
fn value() -> Box<Int>
  intent "reject the wrong specialization"
  otherwise → Box::<Text>.Value("bad")
)THS", "返回", false);
  test("duplicate type parameters", R"THS(fn bad<T, T>(x: T) -> T
  intent "reject duplicate type variables"
  otherwise → x
)THS", "类型参数 T 声明了两次", false);
  test("unknown template type", R"THS(fn bad<T>(x: U) -> T
  intent "reject unknown signature variables"
  otherwise → x
)THS", "U", false);
  test("generic own examples", R"THS(fn identity<T>(x: T) -> T
  intent "examples select their own types"
  example identity(1) => 1
  example identity::<Text>("yes") => "yes"
  otherwise → x
)THS", "identity::<Text>");
  test("unused invalid subtree", R"THS(fn unused<T>(x: T) -> T
  intent "validate independent subexpressions"
  let bad = [x, 1 + "bad"]
  otherwise → x
)THS", "不能用", false);
  test("enum arity", R"THS(enum Box<T>
  Value(value: T)
fn bad(x: Box<Int, Text>) -> Int
  intent "reject extra type arguments"
  otherwise → 1
)THS", "泛型实参个数不对", false);
  test("empty explicit constructor", R"THS(enum Box<T>
  Value(value: T)
  Empty
fn empty() -> Box<Text>
  intent "return an empty generic enum"
  otherwise → Box::<Text>.Empty
fn value() -> Text
  intent "match an empty enum"
  example value() => "empty"
  otherwise → match empty()
    Box.Value(x) → x
    Box.Empty → "empty"
)THS", "empty");
  test("unused type constructor arity", R"THS(fn unused<T>(x: List<T, T>) -> T
  intent "reject invalid unused signatures"
  otherwise → list_get(x, 0)
)THS", "类型参数", false);
  { std::ofstream out(dir / "kinds.ths"); out << "pub enum Kind\n  First\n  Second\n"; }
  test("explicit imported type arguments", R"THS(import helpers as h
import kinds as k
fn value() -> Int
  intent "resolve explicit arguments on enum paths"
  example value() => 9
  otherwise → match h.Box::<k.Kind>.Value(h.identity::<k.Kind>(k.Kind.First))
    h.Box.Value(x) → 9
    h.Box.Empty → 0
)THS", "value() => 9");
  ++cases;
  try {
    auto compiled = thesis::compileFrontend(identity + R"THS(fn value() -> Int
  intent "cache identical instances"
  otherwise → identity(1) + identity::<Int>(2)
)THS", "cache.ths");
    compiled.program.decls[0].fn.typeParams[0].constraints.push_back(thesis::TypeRef{"Marker"});
    int checks = 0;
    thesis::inferTypes(compiled.program, false, [&](const thesis::TypeParameter &p, const thesis::TypeRef &a) {
      if (p.name != "T" || a.name != "Int" || p.constraints.size() != 1) throw std::runtime_error("constraint contract");
      ++checks;
    });
    size_t instances = 0; std::string symbol;
    for (const auto &d : compiled.program.decls) if (d.kind == thesis::Decl::Fn && !d.fn.genericOrigin.empty()) { ++instances; symbol = d.fn.name; }
    if (checks != 1 || instances != 1) throw std::runtime_error("specialization cache");
    auto again = thesis::compileFrontend(identity + R"THS(fn value() -> Int
  intent "cache identical instances"
  otherwise → identity(1) + identity::<Int>(2)
)THS", "cache.ths");
    thesis::inferTypes(again.program);
    if (again.program.decls.back().fn.name != symbol) throw std::runtime_error("unstable symbol");
    auto traitProgram = thesis::compileFrontend(trait + intImpl + constrained +
        "fn value() -> Int\n  intent \"native trait contract\"\n  otherwise → measured(41)\n", "traits.ths");
    bool rejectedByNativeConstraint = false;
    auto missingImpl = thesis::compileFrontend(trait +
        "fn measured<T: Measure>(x: T) -> Int\n  intent \"require the bound without a method call\"\n  otherwise → 0\n" +
        "fn value() -> Int\n  intent \"check hook cannot bypass user trait\"\n  otherwise → measured(41)\n", "traits.ths");
    try { thesis::inferTypes(missingImpl.program, false, [](const thesis::TypeParameter &, const thesis::TypeRef &) {}); }
    catch (const thesis::ThesisError &) { rejectedByNativeConstraint = true; }
    if (!rejectedByNativeConstraint) throw std::runtime_error("constraint hook bypassed declared user trait");
    thesis::inferTypes(traitProgram.program);
    const auto declarationCount = traitProgram.program.decls.size();
    thesis::inferTypes(traitProgram.program);
    if (traitProgram.program.decls.size() != declarationCount) throw std::runtime_error("trait inference duplicated declarations");
    const auto traitSource = trait + intImpl + constrained;
    const auto traitFormatted = thesis::formatSource(traitSource, "traits.ths");
    if (thesis::formatSource(traitFormatted, "traits.ths") != traitFormatted) throw std::runtime_error("trait format round trip");
    auto traitParsed = thesis::compileFrontend(traitFormatted, "traits.ths");
    if (traitParsed.program.decls[2].fn.typeParams[0].constraints[0].name != "Measure") throw std::runtime_error("formatter lost trait constraint");
    const std::string source = identity + R"THS(fn value() -> Int
  intent "format explicit syntax"
  example value() => 2
  otherwise → identity::<Int>(2)
)THS";
    const auto formatted = thesis::formatSource(source, "format.ths");
    if (thesis::formatSource(formatted, "format.ths") != formatted) throw std::runtime_error("format round trip");
    auto parsed = thesis::compileFrontend(formatted, "format.ths");
    if (thesis::formatExpr(parsed.program.decls[1].fn.clauses[0].body) != "identity::<Int>(2)")
      throw std::runtime_error("explicit formatting");
  } catch (const std::exception &e) { ++failures; std::printf("FAIL native contracts: %s\n", e.what()); }
  std::printf("%d generic cases, %d failures\n", cases, failures);
  if (!failures) std::filesystem::remove_all(dir);
  return failures ? 1 : 0;
}
