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
  let xs = map(iter([20, 20]), |x: Int| → measured(x))
  otherwise → fold(filter(xs, |x: Int| → measured::<Int>(x) == 22), 0, |a: Int, x: Int| → a + x)
)THS", "value() => 42");
  test("user next and iterator library coexist", trait + R"THS(fn next<T: Measure>(x: T) -> Option<Int>
  intent "Keep an existing user function named next"
  otherwise → Some(measured(x))
fn value() -> Option<Int>
  intent "Use a user next alongside map and collect"
  example value() => Some(42)
  let xs = collect(map(iter([40]), |x: Int| → measured(x)))
  otherwise → next(list_get(xs, 0, 0))
)THS", "Some(42)");
  for (const std::string name : {"next", "collect", "map", "filter", "fold"}) {
    test(("user generic collision " + name).c_str(),
        "fn " + name + R"THS(<T>(x: T) -> T
  intent "Keep the user declaration and isolate library dependencies"
  otherwise → x
fn value() -> Int
  intent "Invoke the user generic while using iterator helpers"
  example value() => 42
)THS" + (name == "collect" ?
        "  let it = map(iter([41]), |x: Int| → x + 1)\n  otherwise → " + name + "(42)\n" :
        "  let xs = collect(iter([41]))\n  otherwise → " + name + "(list_get(xs, 0, 0) + 1)\n"), "value() => 42");
  }
  test("iterator use only inside impl", R"THS(trait Total
  fn total(self: Self) -> Int
impl Total for Int
  fn total(self: Int) -> Int
    intent "Load combinators from an implementation body"
    example total(20) => 42
    otherwise → fold(map(iter([self, self]), |x: Int| → x + 1), 0, |a: Int, x: Int| → a + x)
fn value() -> Int
  intent "Call a static implementation containing iterators"
  example value() => 42
  otherwise → Total.total(20)
)THS", "value() => 42");
  put("builtin_scope.ths", R"THS(pub fn count() -> Int
  intent "Keep module iterator library bindings"
  otherwise → fold(filter(map(iter([20, 20]), |n: Int| → n + 1), |n: Int| → n > 0), 0, |a: Int, n: Int| → a + n) + len(collect(iter([1]))) - 1
pub fn first() -> Option<Int>
  intent "Keep module next binding"
  otherwise → next(iter([42]))
)THS");
  for (const std::string name : {"next", "collect", "map", "filter", "fold"}) {
    test(("module library binding against root " + name).c_str(),
        "import builtin_scope as h\nfn " + name + R"THS(<T>(x: T) -> T
  intent "Keep root user function"
  otherwise → x
fn value() -> Int
  intent "Isolate module library calls"
  example value() => 42
  otherwise → h.count()
fn first() -> Option<Int>
  intent "Isolate module next"
  example first() => Some(42)
  otherwise → h.first()
)THS", "value() => 42");
  }
  test("root collect cannot silently replace module collect", R"THS(import builtin_scope as h
fn collect<T>(it: Iterator<T>) -> List<T>
  intent "Keep root custom collect"
  otherwise → []
fn value() -> Int
  intent "Keep the imported standard operation"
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
      "otherwise → fold(map(iter([x]), |item: T| → M.measure(item)), 0, |a: Int, n: Int| → a + n)",
      "otherwise → M.measure(id(x))",
      "otherwise → M.measure(when false → 0 otherwise → x)",
      "otherwise → M.measure(when true → x otherwise → 0)",
      "otherwise → bounded(when false → 0 otherwise → x)",
      "otherwise → M.measure(list_get([0, x], 1, x))",
      "otherwise → M.measure(list_get(when false → [0] otherwise → [x], 0, x))",
      "otherwise → M.measure(list_get(list_append([x], x), 0, x))",
      "otherwise → M.measure(list_get(list_append([], x), 0, x))",
      "otherwise → M.measure(list_get([], 0, x))",
      "otherwise → M.measure(list_get(list_append([0], x), 1, 0))",
      "otherwise → M.measure(list_get([0], 1, x))",
      "otherwise → M.measure(stack_pop(stack_empty(0), x))",
      "otherwise → M.measure(map_get(map_empty(\"key\", 0), \"key\", x))",
      "let total = 0\n  for items in [[], [x]]\n    for item in items\n      total = total + M.measure(item)\n  otherwise → total",
      "otherwise → M.measure(list_get(list_append(list_append([], x), x), 0, x))",
      "otherwise → bounded(list_get(list_append([x], x), 0, x))",
      "otherwise → M.measure(stack_pop(stack_new(x), x))",
      "otherwise → M.measure(queue_dequeue(queue_new(x), x))",
      "otherwise → M.measure(deque_pop_front(deque_new(x), x))",
      "otherwise → M.measure(linked_list_get(linked_list_new(x), 0, x))",
      "otherwise → M.measure(tree_get(tree_new(x), 0, x))",
      "otherwise → M.measure(map_get(map_new(\"key\", x), \"key\", x))",
      "otherwise → bounded(stack_pop(stack_empty(x), x))",
      "otherwise → match next(iter(set_new(x)))\n    Option.Some(item) → M.measure(item)\n    Option.None → 0",
      "let measure = |item: T| → M.measure(list_get(list_append([item], item), 0, item))\n  otherwise → measure(x)",
      "let total = 0\n  for item in list_append([], x)\n    total = total + M.measure(item)\n  otherwise → total",
      "otherwise → match Some(list_get(list_append([x], x), 0, x))\n    Option.Some(item) → M.measure(item)\n    Option.None → 0",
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
  test("unused append still requires a bound", obligation + R"THS(fn missing<T>(x: T) -> Int
  intent "Validate an unused generic declaration"
  otherwise → M.measure(list_get(list_append([x], x), 0, x))
)THS", "requires trait bound", false);
  for (const std::string expression : {
      "M.measure(list_get(list_append([x], x), 0, x))",
      "(|item: T| → M.measure(list_get(list_append([item], item), 0, item)))(x)"}) {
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
  let measure = |item: Int| → M.measure(list_get(list_append([], item), 0, item))
  otherwise → measure(42)
fn value() -> Int
  intent "Keep outer type parameter unrelated"
  example value() => 42
  otherwise → scoped(true)
)THS", "value() => 42");
  test("enum constructor callback", R"THS(enum Box<T>
  Value(item: T)
fn value() -> Int
  intent "Retain a constructor result in map"
  example value() => 42
  let xs = collect(map(iter([42]), |n: Int| → Box::<Int>.Value(n)))
  otherwise → match list_get(xs, 0, Box::<Int>.Value(0))
    Box.Value(n) → n
)THS", "value() => 42");
  test("plain enum constructor callback", R"THS(enum Box
  Value(item: Int)
fn value() -> Int
  intent "Keep a nominal constructor return"
  example value() => 42
  let xs = collect(map(iter([42]), |n: Int| → Box.Value(n)))
  otherwise → match list_get(xs, 0, Box.Value(0))
    Box.Value(n) → n
)THS", "value() => 42");
  test("callback keeps distinct enum identity", R"THS(enum Box<T>
  Value(item: T)
enum Other<T>
  Value(item: T)
fn value() -> Int
  intent "Reject different nominal callback output"
  let xs = map::<Int, Box<Int>>(iter([42]), |n: Int| → Other::<Int>.Value(n))
  otherwise → 0
)THS", "Fn<Int>", false);
  test("callback keeps nested signature boundary", R"THS(fn accept(f: Fn<Int> -> Fn<Int> -> Int) -> Int
  intent "Keep nested closure signatures exact"
  otherwise → 0
fn value() -> Int
  intent "Reject a different nested callback input"
  otherwise → accept(|n: Int| → |word: Text| → n)
)THS", "Fn<Text>", false);
  test("Iterator Self signature", R"THS(trait Drain
  fn drain(self: Self, it: Iterator<Self>) -> Int
impl Drain for Int
  fn drain(self: Int, it: Iterator<Int>) -> Int
    intent "Fold Iterator Self"
    otherwise → fold(it, self, |a: Int, n: Int| → a + n)
fn value() -> Int
  intent "Substitute Self inside Iterator"
  example value() => 42
  otherwise → Drain.drain(40, iter([2]))
)THS", "value() => 42");
  for (const bool nested : {false, true}) {
    const std::string type = nested ? "Option<Iterator<Int>>" : "Iterator<Int>";
    const std::string value = nested ? "Some(iter([self]))" : "iter([self])";
    test("impl iterator example output boundary",
        "trait Snapshot\n  fn snapshot(self: Self) -> " + type +
        "\nimpl Snapshot for Int\n  fn snapshot(self: Int) -> " + type +
        "\n    intent \"Reject unsupported output\"\n    example snapshot(1) => " +
        (nested ? "Some(iter([1]))" : "iter([1])") +
        "\n    otherwise → " + value + "\n", "Iterator output is unsupported", false);
  }
  test("forward closure enum iterator boundary", R"THS(enum Holder
  Hold(xs: Iterator<Wrap>)
enum Wrap
  Value(callback: Fn<Int> -> Int)
)THS", "Iterator cannot retain Unit or closure values", false);
  test("trait-only closure enum iterator boundary", R"THS(enum Wrap
  Value(callback: Fn<Int> -> Int)
trait Read
  fn read(self: Self, xs: Iterator<Wrap>) -> Int
)THS", "Iterator cannot retain Unit or closure values", false);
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
  otherwise → match list_get(xs, 0, None)
    Option.Some(value) → value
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
  test("trait nested generic enum iterator payload", packet + R"THS(fn value() -> Text
  intent "Preserve nested storage through every combinator"
  example value() => "safe"
  let packets = iter([Packet::<List<Option<Text>>>.Data([Some("safe")])])
  let kept = filter(packets, |p: Packet<List<Option<Text>>>| → read(p) == "safe")
  let words = collect(map(kept, |p: Packet<List<Option<Text>>>| → Some([read(p)])))
  otherwise → match list_get(words, 0, None)
    Option.Some(xs) → list_get(xs, 0, "bad")
    Option.None → "bad"
)THS", "value() => \"safe\"");
  put("packets.ths", packet);
  test("alias generic enum trait iterator nominal identity", R"THS(import packets as a
import packets as b
fn local<T: b.Read>(x: T) -> Text
  intent "Share trait identity across aliases"
  otherwise → b.Read.read(x)
fn value() -> Text
  intent "Import generic enum payloads and trait callbacks together"
  example value() => "safe"
  let xs = iter([a.Packet::<List<Option<Text>>>.Data([Some("safe")])])
  let words = map(xs, |x: a.Packet<List<Option<Text>>>| → local(x))
  otherwise → b.read(a.Packet::<List<Option<Text>>>.Data([Some(list_get(collect(words), 0, "bad"))]))
)THS", "value() => \"safe\"");
  test("forward trait implementation iterator callback", R"THS(impl Later for Int
  fn measure(self: Int) -> Int
    intent "Resolve the trait declared after its implementation"
    otherwise → fold(iter([self]), 1, |a: Int, x: Int| → a + x)
fn measured<T: Later>(x: T) -> Int
  intent "Resolve the forward bound in an eager callback"
  otherwise → Later.measure(x)
trait Later
  fn measure(self: Self) -> Int
fn value() -> Int
  intent "Keep trait declaration order independent"
  example value() => 42
  otherwise → list_get(collect(map(iter([41]), |x: Int| → measured(x))), 0, 0)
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
fn value() -> Text
  intent "Keep distinct storage layouts within one emitted module"
  example value() => "safe"
  let ints = map(iter([Box::<Option<Int>>.Value(Some(42))]), |x: Box<Option<Int>>| → readInt(x))
  let texts = map(iter([Box::<Option<Text>>.Value(Some("safe"))]), |x: Box<Option<Text>>| → readText(x))
  otherwise → when list_get(collect(ints), 0, 0) == 42 → list_get(collect(texts), 0, "bad") otherwise → "bad"
)THS", "value() => \"safe\"");
  test("returned snapshot captures constrained input safely", trait + R"THS(fn pipeline<T: Measure>(x: T) -> Iterator<Text>
  intent "Finish captures before returning the snapshot"
  let suffix = "!"
  otherwise → map(iter([x]), |item: T| → when measured(item) == 42 → "safe" + suffix otherwise → "bad")
fn value() -> Text
  intent "Consume the result after the producer frame is gone"
  example value() => "safe!"
  otherwise → list_get(collect(pipeline(41)), 0, "bad")
)THS", "value() => \"safe!\"");
  test("trait Option propagation in iterator callback", R"THS(trait Successor
  fn successor(self: Self) -> Option<Int>
impl Successor for Int
  fn successor(self: Int) -> Option<Int>
    intent "Return an optional successor"
    otherwise → Some(self + 1)
fn optional<T: Successor>(x: T) -> Option<Int>
  intent "Preserve Option propagation in a constrained generic"
  otherwise → Some(Successor.successor(x)?)
fn value() -> Option<Int>
  intent "Read nested Option from next after a callback"
  example value() => Some(42)
  let it = map(iter([41]), |x: Int| → optional(x))
  otherwise → match next(it)
    Option.Some(item) → item
    Option.None → None
)THS", "Some(42)");
  test("missing bound rejected inside callback", trait + R"THS(fn value() -> Int
  intent "Never bypass trait bounds through a closure"
  let xs = map(iter([true]), |x: Bool| → measured(x))
  otherwise → len(collect(xs))
)THS", "unsatisfied trait constraint", false);
  test("trait cannot store callback environment in iterator", R"THS(trait Capture
  fn capture(self: Self) -> Fn<Int> -> Int
impl Capture for Int
  fn capture(self: Int) -> Fn<Int> -> Int
    intent "Create a captured callback"
    otherwise → |x: Int| → x + self
fn value() -> Int
  intent "Reject a callback as a snapshot payload"
  let xs = map(iter([1]), |x: Int| → Capture.capture(x))
  otherwise → len(collect(xs))
)THS", "cannot retain", false);
  test("Result aggregate ABI inside trait callback rejected", R"THS(trait Wrap
  fn wrap(self: Self) -> Result<List<Int>, Bool>
impl Wrap for Int
  fn wrap(self: Int) -> Result<List<Int>, Bool>
    intent "Reject aggregate Result storage"
    otherwise → Ok([self])
fn value() -> Int
  intent "Reject the invalid ABI before lowering"
  let xs = map(iter([1]), |x: Int| → Wrap.wrap(x))
  otherwise → len(collect(xs))
)THS", "Result ABI", false);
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
pub fn snapshot<T: Measure>(xs: List<T>) -> Iterator<Int>
  intent "Export eager results without escaping a closure environment"
  otherwise → map(iter(xs), |x: T| → hidden(x))
pub fn defaulted(xs: List<Int> = collect(map(iter([40]), |x: Int| → hidden(x)))) -> Int
  intent "Use private constrained helpers inside a default callback"
  otherwise → list_get(xs, 0, 0)
)THS");
  test("alias generic trait iterator private default", R"THS(import helpers as a
import helpers as b
fn local<T: a.Measure>(x: T) -> Int
  intent "Use the alias bound from a callback"
  otherwise → b.Measure.measure(x)
fn value() -> Int
  intent "Share nominal identity across aliases and defaults"
  example value() => 124
  let xs = a.snapshot([40])
  otherwise → fold(xs, 0, |sum: Int, x: Int| → sum + local(x)) + b.defaulted() + a.measured::<Int>(40)
)THS", "value() => 124");
  test("selective generic retains hidden trait and helpers", R"THS(import helpers (snapshot, defaulted) as h
fn value() -> Int
  intent "Keep hidden dependencies reachable in selected exports"
  example value() => 82
  otherwise → fold(h.snapshot([40]), 0, |a: Int, x: Int| → a + x) + h.defaulted()
)THS", "value() => 82");
  test("private helper remains inaccessible", R"THS(import helpers as h
fn value() -> Int
  intent "Do not export dependencies of a generic"
  otherwise → h.hidden(1)
)THS", "没有导出的名字", false);
  test("constrained callback growing specialization bounded", trait + R"THS(fn grow<T: Measure, U>(x: T, it: Iterator<U>) -> Int
  intent "Keep a valid trait bound while growing iterator types"
  let measuredValues = map(iter([x]), |item: T| → measured(item))
  otherwise → grow(x, iter([collect(it)]))
fn value() -> Int
  intent "Reject recursive type growth with the shared guard"
  otherwise → grow(1, iter([1]))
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
  intent "Reuse constrained specializations in iterator callbacks"
  let a = map(iter([20]), |x: Int| → measured(x))
  let b = map::<Int, Int>(iter([21]), |x: Int| → measured::<Int>(x))
  otherwise → len(collect(a)) + len(collect(b))
)THS";
    auto compiled = thesis::compileFrontend(source, "phase3-cache.ths");
    int checks = 0;
    thesis::inferTypes(compiled.program, false, [&](const thesis::TypeParameter &p, const thesis::TypeRef &) {
      if (p.name == "T" && !p.constraints.empty()) ++checks;
    });
    size_t measured = 0, maps = 0;
    for (const auto &d : compiled.program.decls) if (d.kind == thesis::Decl::Fn) {
      if (d.fn.genericOrigin == "measured") ++measured;
      if (d.fn.genericOrigin == "map") ++maps;
    }
    if (measured != 1 || maps != 1 || checks != 1) throw std::runtime_error("shared specialization cache or constraint hook");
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
