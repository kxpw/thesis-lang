// Cross-feature behavior through this clone's native compiler.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>
#include "thesis/run.h"
#include "thesis/types.h"
#include "thesis/source_format.h"
#include "thesis/toolchain.h"

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const auto dir = std::filesystem::temp_directory_path() /
      ("thesis-phase3-" + std::to_string(std::random_device{}()));
  if (!std::filesystem::create_directory(dir)) return 2;
  int failures = 0, cases = 0;
  const auto put = [&](const char *name, const std::string &source) {
    std::ofstream out(dir / name, std::ios::binary);
    out << source;
    if (!out.good()) throw std::runtime_error("cannot write native fixture");
  };
  const auto test = [&](const char *name, const std::string &source,
                        const std::string &expected, bool good = true) {
    ++cases;
    put("main.ths", source);
    const auto r = thesis::captureProcess(argv[1], {good ? "test" : "check", (dir / "main.ths").string()});
    if ((good ? r.code != 0 : r.code == 0) ||
        (r.stdoutText + r.stderrText).find(expected) == std::string::npos) {
      ++failures;
      std::printf("FAIL %s (%d)\n%s%s\n", name, r.code, r.stdoutText.c_str(), r.stderrText.c_str());
    }
  };
  const std::string trait = R"THS(trait Measure
  fn measure(self: Self) -> Int
impl Measure for Int
  fn measure(self: Int) -> Int
    intent "Measure an integer"
    otherwise → self + 1
fn measured<T: Measure>(x: T) -> Int
  intent "Dispatch the constrained implementation"
  otherwise → Measure.measure(x)
)THS";
  test("constrained generic callback pipeline", trait + R"THS(fn value() -> Int
  intent "Invoke constrained generics inside typed callbacks"
  example value() => 42
  let f = |x: Int| → measured(x)
  let total = 0
  for x in [20, 20]
    let m = f(x)
    let keep = when measured::<Int>(m) == 22 → m otherwise → 0
    total = total + keep
  otherwise → total
)THS", "value() => 42");
  test("user next is an ordinary generic function", trait + R"THS(fn next<T: Measure>(x: T) -> Option<Int>
  intent "Keep a user function named next"
  otherwise → Some(measured(x))
fn value() -> Option<Int>
  intent "Call the user next directly"
  example value() => Some(42)
  otherwise → next(41)
)THS", "Some(42)");
  for (const std::string name : {"next", "collect", "map", "filter", "fold"}) {
    test(("user generic named " + name).c_str(),
        "fn " + name + R"THS(<T>(x: T) -> T
  intent "Keep the user declaration"
  otherwise → x
fn value() -> Int
  intent "Invoke the user generic"
  example value() => 42
  otherwise → )THS" + name + "(42)\n", "value() => 42");
  }
  test("loop inside impl", R"THS(trait Total
  fn total(self: Self) -> Int
impl Total for Int
  fn total(self: Int) -> Int
    intent "Accumulate inside an implementation body"
    example total(20) => 42
    let total = 0
    for x in [self, self]
      total = total + x + 1
    otherwise → total
fn value() -> Int
  intent "Call a static implementation containing a loop"
  example value() => 42
  otherwise → Total.total(20)
)THS", "value() => 42");
  put("builtin_scope.ths", R"THS(pub fn count() -> Int
  intent "Accumulate in a module function"
  let total = 0
  for n in [20, 20]
    total = total + n + 1
  otherwise → total + 1 - 1
pub fn first() -> Option<Int>
  intent "Read the first element in a module"
  otherwise → list_get([42], 0)
)THS");
  for (const std::string name : {"next", "collect", "map", "filter", "fold"}) {
    test(("module functions against root " + name).c_str(),
        "import builtin_scope as h\nfn " + name + R"THS(<T>(x: T) -> T
  intent "Keep root user function"
  otherwise → x
fn value() -> Int
  intent "Isolate module calls from the root name"
  example value() => 42
  otherwise → h.count()
fn first() -> Option<Int>
  intent "Isolate the module first"
  example first() => Some(42)
  otherwise → h.first()
)THS", "value() => 42");
  }
  test("root collect does not shadow module functions", R"THS(import builtin_scope as h
fn collect<T>(xs: List<T>) -> List<T>
  intent "Keep root custom collect"
  otherwise → xs
fn value() -> Int
  intent "Keep the imported module operation"
  example value() => 42
  otherwise → h.count()
)THS", "value() => 42");
  const std::string obligation = R"THS(trait M
  fn measure(self: Self) -> Int
impl M for Int
  fn measure(self: Int) -> Int
    intent "Read integer"
    otherwise → self
fn id<U>(x: U) -> U
  intent "Preserve symbolic return type"
  otherwise → x
fn bounded<U: M>(x: U) -> Int
  intent "Require the caller to declare M"
  otherwise → M.measure(x)
)THS";
  for (const std::string body : {
      "let measure = |item: T| → M.measure(item)\n  otherwise → measure(x)",
      "otherwise → M.measure(id(x))",
      "otherwise → M.measure(when false → 0 otherwise → x)",
      "otherwise → M.measure(when true → x otherwise → 0)",
      "otherwise → bounded(when false → 0 otherwise → x)",
      "let picked = match list_get([x], 1)\n    Option.Some(value) → value\n    Option.None → x\n  otherwise → M.measure(picked)",
      "let picked = match list_get(when false → [x] otherwise → [x], 0)\n    Option.Some(value) → value\n    Option.None → x\n  otherwise → M.measure(picked)",
      "let picked = match list_get([x], 0)\n    Option.Some(value) → value\n    Option.None → x\n  otherwise → M.measure(picked)",
      "let picked = match list_get([x], 0)\n    Option.Some(value) → value\n    Option.None → x\n  otherwise → M.measure(picked)",
      "let xs: List<T> = []\n  let picked = match list_get(xs, 0)\n    Option.Some(value) → value\n    Option.None → x\n  otherwise → M.measure(picked)",
      "otherwise → match list_get([42], 0)\n    Option.Some(item) → M.measure(x)\n    Option.None → 0",
      "otherwise → match list_get([x], 1)\n    Option.Some(item) → M.measure(item)\n    Option.None → M.measure(x)",
      "let total = 0\n  for items in [[], [x]]\n    for item in items\n      total = total + M.measure(item)\n  otherwise → total",
      "let picked = match list_get([x, x], 0)\n    Option.Some(value) → value\n    Option.None → x\n  otherwise → M.measure(picked)",
      "let picked = match list_get([x], 0)\n    Option.Some(value) → value\n    Option.None → x\n  otherwise → bounded(picked)",
      "let m: Map<Text, T> = map_new()\n  let picked = match map_get(m, \"key\")\n    Option.Some(value) → value\n    Option.None → x\n  otherwise → M.measure(picked)",
      "let picked = match map_get(map_new(\"key\", x), \"key\")\n    Option.Some(value) → value\n    Option.None → x\n  otherwise → M.measure(picked)",
      "otherwise → match list_get([x], 0)\n    Option.Some(item) → M.measure(item)\n    Option.None → 0",
      "let picked = match list_get([x], 0)\n    Option.Some(value) → value\n    Option.None → x\n  let measure = |item: T| → M.measure(item)\n  otherwise → measure(picked)",
      "let total = 0\n  for item in [x]\n    total = total + M.measure(item)\n  otherwise → total",
      "otherwise → match Some(x)\n    Option.Some(item) → match list_get([item], 0)\n      Option.Some(value) → M.measure(value)\n      Option.None → M.measure(item)\n    Option.None → 0",
      "otherwise → M.measure((|item: T| → item)(x))",
      "otherwise → bounded(x)",
      "let total = 0\n  for item in [x]\n    total = total + M.measure(item)\n  otherwise → total",
      "otherwise → match Some(x)\n    Option.Some(item) → M.measure(item)\n    Option.None → 0",
      "otherwise → match Option.Some(x)\n    Option.Some(item) → M.measure(item)\n    Option.None → 0",
      "let box = Wrap::<T>.Value(x)\n  otherwise → M.measure(box.item)",
      "otherwise → match Wrap::<T>.Value(x)\n    Wrap.Value(item) → M.measure(item)"}) {
    for (const bool bounded : {false, true}) {
      test("scoped dependent trait obligations", obligation +
          "enum Wrap<U>\n  Value(item: U)\nfn scoped<T" + (bounded ? ": M" : "") +
          ">(x: T) -> Int\n  intent \"Validate declared obligations in every scope\"\n  " + body +
          "\nfn value() -> Int\n  intent \"Call a valid concrete implementation\"\n  example value() => 42\n  otherwise → scoped(42)\n",
          bounded ? "value() => 42" : "requires trait bound", bounded);
    }
  }
  test("unused conditional requires declared bound", obligation + R"THS(fn missing<T>(x: T) -> Int
  intent "Check both conditional alternatives without a caller"
  otherwise → M.measure(when false → 0 otherwise → x)
)THS", "requires trait bound", false);
  test("concrete conditional does not invent a bound", obligation + R"THS(fn scoped<T>(x: T) -> Int
  intent "Keep concrete alternatives independent of T"
  otherwise → M.measure(when true → 42 otherwise → 0)
fn value() -> Int
  intent "Execute with an unrelated type argument"
  example value() => 42
  otherwise → scoped(true)
)THS", "value() => 42");
  const std::string constrainedBox = obligation + "enum Box<U: M>\n  Value(item: U)\n  Empty\n";
  for (const std::string body : {
      "let box = Box::<T>.Value(x)\n  otherwise → 42",
      "let box = Box::<T>.Empty\n  otherwise → 42",
      "let keep = |item: Box<T>| → 42\n  otherwise → keep(Box::<T>.Value(x))"}) {
    for (const bool bounded : {false, true}) {
      test("generic enum construction requires declared bound", constrainedBox +
          "fn scoped<T" + (bounded ? ": M" : "") + ">(x: T) -> Int\n  intent \"Check enum obligations\"\n  " + body + "\n" +
          (bounded ? "fn value() -> Int\n  intent \"Execute bounded enum construction\"\n  example value() => 42\n  otherwise → scoped(42)\n" : ""),
          bounded ? "value() => 42" : "requires trait bound", bounded);
    }
  }
  for (const std::string signature : {
      "(box: Box<T>) -> Int", "(box: Option<Box<T>>) -> Int", "(box: Fn<Box<T>> -> Int) -> Int"}) {
    test("generic enum annotation requires declared bound", constrainedBox +
        "fn missing<T>" + signature + "\n  intent \"Check nested enum annotation\"\n  otherwise → 42\n",
        "requires trait bound", false);
  }
  test("generic enum return annotation requires declared bound", constrainedBox + R"THS(fn missing<T>(box: T) -> Option<Box<T>>
  intent "Check a dependent return annotation"
  otherwise → None
)THS", "requires trait bound", false);
  for (const std::string parameters : {"T: M, U", "T, U: M", "T: M, U: M"}) {
    const bool bounded = parameters == "T: M, U: M";
    test("all conditional alternatives require declared bounds", obligation +
        "fn choose<" + parameters + ">(a: T, b: U) -> Int\n  intent \"Preserve both dependent alternatives\"\n  otherwise → M.measure(when false → a otherwise → b)\n" +
        (bounded ? "fn value() -> Int\n  intent \"Execute both bounded alternatives\"\n  example value() => 42\n  otherwise → choose(0, 42)\n" : ""),
        bounded ? "value() => 42" : "requires trait bound", bounded);
  }
  test("default dependent trait obligation", obligation + R"THS(fn missing<T>(x: T, y: Int = M.measure(x)) -> Int
  intent "Validate default obligations"
  otherwise → y
)THS", "requires trait bound", false);
  test("unused read still requires a bound", obligation + R"THS(fn missing<T>(x: T) -> Int
  intent "Validate an unused generic declaration"
  let picked = match list_get([x], 0)
    Option.Some(value) → value
    Option.None → x
  otherwise → M.measure(picked)
)THS", "requires trait bound", false);
  for (const std::string expression : {
      "M.measure(x)",
      "(|item: T| → M.measure(item))(x)"}) {
    for (const bool bounded : {false, true}) {
      test("append default preserves trait obligations", obligation +
          "fn scoped<T" + (bounded ? ": M" : "") +
          ">(x: T, y: Int = " + expression + ") -> Int\n  intent \"Validate default obligations through append\"\n  otherwise → y\n" +
          (bounded ? "fn value() -> Int\n  intent \"Execute the bounded default\"\n  example value() => 42\n  otherwise → scoped(42)\n" : ""),
          bounded ? "value() => 42" : "requires trait bound", bounded);
    }
  }
  test("concrete closure does not invent a bound", obligation + R"THS(fn scoped<T>(x: T) -> Int
  intent "Use the concrete closure parameter type"
  let measure = |item: Int| → M.measure(item)
  let picked = match list_get([42], 0)
    Option.Some(value) → value
    Option.None → 0
  otherwise → measure(picked)
fn value() -> Int
  intent "Keep outer type parameter unrelated"
  example value() => 42
  otherwise → scoped(true)
)THS", "value() => 42");
  test("enum constructor callback", R"THS(enum Box<T>
  Value(item: T)
fn value() -> Int
  intent "Retain a constructor result from a callback"
  example value() => 42
  let make = |n: Int| → Box::<Int>.Value(n)
  otherwise → match make(42)
    Box.Value(n) → n
)THS", "value() => 42");
  test("plain enum constructor callback", R"THS(enum Box
  Value(item: Int)
fn value() -> Int
  intent "Keep a nominal constructor return"
  example value() => 42
  let make = |n: Int| → Box.Value(n)
  otherwise → match make(42)
    Box.Value(n) → n
)THS", "value() => 42");
  test("callback keeps distinct enum identity", R"THS(enum Box<T>
  Value(item: T)
enum Other<T>
  Value(item: T)
fn accept(f: Fn<Int> -> Box<Int>) -> Int
  intent "Keep the callback output nominal"
  otherwise → 0
fn value() -> Int
  intent "Reject different nominal callback output"
  otherwise → accept(|n: Int| → Other::<Int>.Value(n))
)THS", "Fn<Int>", false);
  test("callback keeps nested signature boundary", R"THS(fn accept(f: Fn<Int> -> Fn<Int> -> Int) -> Int
  intent "Keep nested closure signatures exact"
  otherwise → 0
fn value() -> Int
  intent "Reject a different nested callback input"
  otherwise → accept(|n: Int| → |word: Text| → n)
)THS", "Fn<Text>", false);
  test("List Self signature", R"THS(trait Drain
  fn drain(self: Self, xs: List<Self>) -> Int
impl Drain for Int
  fn drain(self: Int, xs: List<Int>) -> Int
    intent "Fold a list of Self"
    let total = self
    for n in xs
      total = total + n
    otherwise → total
fn value() -> Int
  intent "Substitute Self inside List"
  example value() => 42
  otherwise → Drain.drain(40, [2])
)THS", "value() => 42");
  ++cases;
  try {
    auto compiled = thesis::compileFrontend(R"THS(enum Box<T>
  Value(item: T)
trait Read
  fn read(self: Self) -> Int
impl Read for Box<Int>
  fn read(self: Box<Int>) -> Int
    intent "Read concrete enum"
    otherwise → match self
      Box.Value(n) → n
fn read(x: Box<Int>) -> Int
  intent "Keep generic enum in signature"
  otherwise → Read.read(x)
)THS", "phase3-reinfer.ths");
    thesis::inferTypes(compiled.program);
    const auto count = compiled.program.decls.size();
    for (int i = 0; i < 2; ++i) {
      thesis::inferTypes(compiled.program);
      if (compiled.program.decls.size() != count)
        throw std::runtime_error("reinference duplicated signature/impl enum specialization");
    }
    auto constrained = thesis::compileFrontend(R"THS(enum Box<T>
  Value(item: T)
fn read(x: Box<Int>) -> Int
  intent "Restore and check signature constraints"
  otherwise → 42
)THS", "phase3-reinfer-constraint.ths");
    constrained.program.decls[0].en.typeParams[0].constraints.push_back(thesis::TypeRef{"Marker"});
    thesis::inferTypes(constrained.program, false, [](const thesis::TypeParameter &, const thesis::TypeRef &) {});
    bool rejected = false;
    try {
      thesis::inferTypes(constrained.program, false, [](const thesis::TypeParameter &, const thesis::TypeRef &) {
        throw std::runtime_error("restored constraint checked");
      });
    } catch (const std::exception &e) { rejected = std::string(e.what()) == "restored constraint checked"; }
    if (!rejected) throw std::runtime_error("restored enum constraint bypass");
  } catch (const std::exception &e) { ++failures; std::printf("FAIL enum reinference: %s\n", e.what()); }
  const std::string packet = R"THS(pub enum Packet<T>
  Data(value: T)
  Empty
pub trait Read
  fn read(self: Self) -> Text
fn word(xs: List<Option<Text>>) -> Text
  intent "Read an optional word"
  otherwise → match list_get(xs, 0)
    Option.Some(value) → match value
      Option.Some(text) → text
      Option.None → "none"
    Option.None → "none"
impl Read for Packet<List<Option<Text>>>
  fn read(self: Packet<List<Option<Text>>>) -> Text
    intent "Read a concrete nested generic payload"
    otherwise → match self
      Packet.Data(xs) → word(xs)
      Packet.Empty → "empty"
pub fn read<T: Read>(x: T) -> Text
  intent "Use a concrete generic enum implementation"
  otherwise → Read.read(x)
)THS";
  test("trait nested generic enum payload", packet + R"THS(fn value() -> Text
  intent "Preserve nested storage through every read"
  example value() => "safe"
  let words = ""
  for p in [Packet::<List<Option<Text>>>.Data([Some("safe")])]
    words = when read(p) == "safe" → read(p) otherwise → "bad"
  otherwise → words
)THS", "value() => \"safe\"");
  put("packets.ths", packet);
  test("alias generic enum trait nominal identity", R"THS(import packets as a
import packets as b
fn local<T: b.Read>(x: T) -> Text
  intent "Share trait identity across aliases"
  otherwise → b.Read.read(x)
fn value() -> Text
  intent "Import generic enum payloads and trait callbacks together"
  example value() => "safe"
  let word = local(a.Packet::<List<Option<Text>>>.Data([Some("safe")]))
  otherwise → b.read(a.Packet::<List<Option<Text>>>.Data([Some(word)]))
)THS", "value() => \"safe\"");
  test("forward trait implementation callback", R"THS(impl Later for Int
  fn measure(self: Int) -> Int
    intent "Resolve the trait declared after its implementation"
    let total = 1
    for x in [self]
      total = total + x
    otherwise → total
fn measured<T: Later>(x: T) -> Int
  intent "Resolve the forward bound in an eager callback"
  otherwise → Later.measure(x)
trait Later
  fn measure(self: Self) -> Int
fn value() -> Int
  intent "Keep trait declaration order independent"
  example value() => 42
  otherwise → measured(41)
)THS", "value() => 42");
  test("mixed aggregate storage across specializations", R"THS(enum Box<T>
  Value(value: T)
  Empty
fn readText(x: Box<Option<Text>>) -> Text
  intent "Read exact optional text storage"
  otherwise → match x
    Box.Empty → "empty"
    Box.Value(value) → textValue(value)
fn textValue(x: Option<Text>) -> Text
  intent "Read optional text"
  otherwise → match x
    Option.Some(value) → value
    Option.None → "none"
fn readInt(x: Box<Option<Int>>) -> Int
  intent "Read exact optional integer storage"
  otherwise → match x
    Box.Value(value) → intValue(value)
    Box.Empty → 0
fn intValue(x: Option<Int>) -> Int
  intent "Read optional integer"
  otherwise → match x
    Option.Some(value) → value
    Option.None → 0
fn pick(xs: List<Text>) -> Text
  intent "Read the first text"
  otherwise → match list_get(xs, 0)
    Option.Some(text) → text
    Option.None → "bad"
fn value() -> Text
  intent "Keep distinct storage layouts within one emitted module"
  example value() => "safe"
  let ints = [readInt(Box::<Option<Int>>.Value(Some(42)))]
  let texts = [readText(Box::<Option<Text>>.Value(Some("safe")))]
  otherwise → when list_get(ints, 0) == Some(42) → pick(texts) otherwise → "bad"
)THS", "value() => \"safe\"");
  test("returned list captures constrained input safely", trait + R"THS(fn pipeline<T: Measure>(x: T) -> List<Text>
  intent "Finish captures before returning the list"
  let suffix = "!"
  let f = |item: T| → when measured(item) == 42 → "safe" + suffix otherwise → "bad"
  otherwise → [f(x)]
fn value() -> Text
  intent "Consume the result after the producer frame is gone"
  example value() => "safe!"
  otherwise → match list_get(pipeline(41), 0)
    Option.Some(text) → text
    Option.None → "bad"
)THS", "value() => \"safe!\"");
  test("trait Option in callback", R"THS(trait Successor
  fn successor(self: Self) -> Option<Int>
impl Successor for Int
  fn successor(self: Int) -> Option<Int>
    intent "Return an optional successor"
    otherwise → Some(self + 1)
fn optional<T: Successor>(x: T) -> Option<Int>
  intent "Hand back the Option of a constrained generic"
  otherwise → Successor.successor(x)
fn value() -> Option<Int>
  intent "Read the Option produced by a callback"
  example value() => Some(42)
  let f = |x: Int| → optional(x)
  otherwise → f(41)
)THS", "Some(42)");
  test("missing bound rejected inside callback", trait + R"THS(fn value() -> Int
  intent "Never bypass trait bounds through a closure"
  let f = |x: Bool| → measured(x)
  otherwise → f(true)
)THS", "unsatisfied trait constraint", false);
  test("unnamed Result error inside trait callback rejected", R"THS(trait Wrap
  fn wrap(self: Self) -> Result<List<Int>, Bool>
impl Wrap for Int
  fn wrap(self: Int) -> Result<List<Int>, Bool>
    intent "Reject a Result whose error is not an enum"
    otherwise → Ok([self])
fn value() -> Int
  intent "Reject the unnamed error type before lowering"
  let f = |x: Int| → Wrap.wrap(x)
  otherwise → 0
)THS", "错误类型必须是 enum", false);
  put("helpers.ths", R"THS(pub trait Measure
  fn measure(self: Self) -> Int
impl Measure for Int
  fn measure(self: Int) -> Int
    intent "Dispatch through private helpers"
    otherwise → adjust(self)
fn adjust(x: Int) -> Int
  intent "Keep a private concrete helper"
  otherwise → x + 1
fn hidden<T: Measure>(x: T) -> Int
  intent "Keep a private constrained helper"
  otherwise → Measure.measure(x)
pub fn measured<T: Measure>(x: T) -> Int
  intent "Export a constrained generic"
  otherwise → hidden(x)
pub fn snapshot<T: Measure>(xs: List<T>) -> List<Int>
  intent "Export eager results without escaping a closure environment"
  let f = |x: T| → hidden(x)
  let out: List<Int> = []
  for x in xs
    out = list_append(out, f(x))
  otherwise → out
pub fn defaulted(xs: List<Int> = [hidden(40)]) -> Int
  intent "Use private constrained helpers inside a default"
  otherwise → match list_get(xs, 0)
    Option.Some(x) → x
    Option.None → 0
)THS");
  test("alias generic trait private default", R"THS(import helpers as a
import helpers as b
fn local<T: a.Measure>(x: T) -> Int
  intent "Use the alias bound from a callback"
  otherwise → b.Measure.measure(x)
fn value() -> Int
  intent "Share nominal identity across aliases and defaults"
  example value() => 124
  let total = 0
  for x in a.snapshot([40])
    total = total + local(x)
  otherwise → total + b.defaulted() + a.measured::<Int>(40)
)THS", "value() => 124");
  test("selective generic retains hidden trait and helpers", R"THS(import helpers (snapshot, defaulted) as h
fn value() -> Int
  intent "Keep hidden dependencies reachable in selected exports"
  example value() => 82
  let total = 0
  for x in h.snapshot([40])
    total = total + x
  otherwise → total + h.defaulted()
)THS", "value() => 82");
  test("private helper remains inaccessible", R"THS(import helpers as h
fn value() -> Int
  intent "Do not export dependencies of a generic"
  otherwise → h.hidden(1)
)THS", "没有导出的名字", false);
  test("constrained generic growing specialization bounded", trait + R"THS(fn grow<T: Measure, U>(x: T, xs: List<U>) -> Int
  intent "Keep a valid trait bound while growing list types"
  let m = measured(x)
  otherwise → grow(x, [xs])
fn value() -> Int
  intent "Reject recursive type growth with the shared guard"
  otherwise → grow(1, [1])
)THS", "limit", false);
  ++cases;
  try {
    std::string source = trait + R"THS(fn keep<T: Measure, U>(x: T, unused: U) -> Int
  intent "Count distinct instances without unbounded type nesting"
  otherwise → measured(x)
)THS";
    for (int i = 0; i < 130; ++i)
      source += "enum Marker" + std::to_string(i) + "\n  Value\n";
    source += "fn value() -> Int\n  intent \"Stop too many concrete specializations\"\n";
    for (int i = 0; i < 130; ++i)
      source += "  let x" + std::to_string(i) + " = keep(1, Marker" + std::to_string(i) + ".Value)\n";
    source += "  otherwise → 0\n";
    auto compiled = thesis::compileFrontend(source, "phase3-budget.ths");
    bool rejected = false;
    try { thesis::inferTypes(compiled.program); }
    catch (const std::exception &e) {
      rejected = std::string(e.what()).find("instantiation limit") != std::string::npos;
    }
    if (!rejected) throw std::runtime_error("distinct specialization budget was not enforced");
  } catch (const std::exception &e) { ++failures; std::printf("FAIL instance budget: %s\n", e.what()); }
  ++cases;
  try {
    const auto source = trait + R"THS(fn value() -> Int
  intent "Reuse constrained specializations in callbacks"
  let f = |x: Int| → measured(x)
  let g = |x: Int| → measured::<Int>(x)
  otherwise → f(20) + g(21)
)THS";
    auto compiled = thesis::compileFrontend(source, "phase3-cache.ths");
    int checks = 0;
    thesis::inferTypes(compiled.program, false, [&](const thesis::TypeParameter &p, const thesis::TypeRef &) {
      if (p.name == "T" && !p.constraints.empty()) ++checks;
    });
    size_t measured = 0;
    for (const auto &d : compiled.program.decls) if (d.kind == thesis::Decl::Fn) {
      if (d.fn.genericOrigin == "measured") ++measured;
    }
    if (measured != 1 || checks != 1) throw std::runtime_error("shared specialization cache or constraint hook");
    const auto count = compiled.program.decls.size();
    thesis::inferTypes(compiled.program);
    if (compiled.program.decls.size() != count) throw std::runtime_error("reinference duplicated specializations");
    const auto formatted = thesis::formatSource(source, "phase3-format.ths");
    if (thesis::formatSource(formatted, "phase3-format.ths") != formatted) throw std::runtime_error("cross-feature format round trip");
  } catch (const std::exception &e) { ++failures; std::printf("FAIL cache/formatter: %s\n", e.what()); }
  std::printf("%d phase3 cases, %d failures\n", cases, failures);
  if (!failures) std::filesystem::remove_all(dir);
  return failures ? 1 : 0;
}