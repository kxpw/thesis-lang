#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include "thesis/toolchain.h"
#include "thesis/run.h"
#include "thesis/types.h"
#include "thesis/source_format.h"
#include <stdexcept>

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const auto dir = std::filesystem::temp_directory_path() /
      ("thesis-iterators-" + std::to_string(std::random_device{}()));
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
  test("List snapshot and safe next", R"THS(fn value() -> Int
  intent "Read a typed snapshot"
  example value() => 7
  let it = iter([7])
  otherwise → match next(it)
    Option.Some(x) → x
    Option.None → 0
)THS", "value() => 7");
  test("typed map filter fold", R"THS(fn value() -> Text
  intent "Map Int to Text and fold in order"
  example value() => "ab"
  let selected = filter(iter([1, 2, 3]), |x: Int| → x < 3)
  let words = map(selected, |x: Int| → when x == 1 → "a" otherwise → "b")
  otherwise → fold(words, "", |a: Text, x: Text| → a + x)
)THS", "value() => \"ab\"");
  test("empty and repeated collect", R"THS(fn value() -> Int
  intent "Empty iterators remain safe"
  example value() => 0
  let xs: List<Bool> = []
  let it = map(iter(xs), |x: Bool| → not x)
  let first = next(it)
  let second = next(it)
  otherwise → len(collect(it)) + len(collect(it)) + fold(it, 0, |a: Int, x: Bool| → a + 1)
)THS", "value() => 0");
  test("shared cursor exhausted repeatedly", R"THS(fn score(x: Option<Bool>) -> Int
  intent "Observe presence"
  otherwise → match x
    Option.Some(value) → when value → 10 otherwise → 1
    Option.None → 0
fn value() -> Int
  intent "Iterator aliases share the cursor"
  example value() => 1121
  let it = iter([true, false])
  let alias = it
  let a = score(next(it))
  let b = len(collect(alias)) + len(collect(alias))
  let c = score(next(alias))
  let d = score(next(it)) + score(next(it))
  otherwise → a * 100 + b * 10 + c + d + 100
)THS", "value() => 1121");
  test("nested Option List enum payload", R"THS(enum Box<T>
  Value(value: T)
  Empty
fn readBox(box: Box<List<Text>>) -> Text
  intent "Read an enum payload"
  otherwise → match box
    Box.Value(xs) → list_get(xs, 0, "bad")
    Box.Empty → "empty"
fn read(x: Option<Box<List<Text>>>) -> Text
  intent "Read a nested typed payload"
  otherwise → match x
    Option.Some(box) → readBox(box)
    Option.None → "none"
fn value() -> Text
  intent "Preserve aggregate types through the pipeline"
  example value() => "safe"
  let it = map(iter([Some(Box::<List<Text>>.Value(["safe"]))]), |x: Option<Box<List<Text>>>| → x)
  let xs = collect(filter(it, |x: Option<Box<List<Text>>>| → true))
  otherwise → read(list_get(xs, 0, None))
)THS", "value() => \"safe\"");
  test("generic Iterator arguments and multiple instances", R"THS(fn remaining<T>(it: Iterator<T>) -> List<T>
  intent "Use the existing generic kernel"
  otherwise → collect(it)
fn value() -> Text
  intent "Keep specialization identities separate"
  example value() => "yes"
  let a = remaining(iter([false]))
  let b = remaining(iter([42]))
  let c = remaining::<Text>(iter(["yes"]))
  otherwise → when not list_get(a, 0, true) and list_get(b, 0, 0) == 42 → list_get(c, 0, "bad") otherwise → "bad"
)THS", "value() => \"yes\"");
  test("callback evaluation and eager ordering", R"THS(fn value() -> Int
  intent "Eager map calls the transform once per source element"
  example value() => 2
  let it = map(iter([1, 2]), |x: Int| → x + 10)
  let a = collect(it)
  otherwise → len(a)
)THS", "value() => 2");
  test("eager map preserves transform order", R"THS(fn value() -> Bool
  intent "Mapped values keep source order"
  example value() => true
  let it = map(iter([1, 2]), |x: Int| → x + 10)
  otherwise → collect(it) == [11, 12]
)THS", "value() => true");
  test("mutable collection snapshot", R"THS(fn value() -> Bool
  intent "Freeze membership before reassignment"
  example value() => true
  let q = set_new("before")
  let it = iter(q)
  q = set_add(q, "after")
  otherwise → collect(it) == ["before"] and set_has(q, "after")
)THS", "value() => true");
  for (const std::string type : {"set"}) {
    test((type + " unified iter").c_str(), "fn value() -> Int\n  intent \"Enumerate a collection snapshot\"\n  example value() => 12\n  let c = " + type + "_new(1)\n  c = " + type + "_add(c, 2)\n  otherwise → fold(iter(c), 0, |a: Int, x: Int| → a * 10 + x)\n", "value() => 12");
  }
  test("list unified iter", "fn value() -> Int\n  intent \"Enumerate a list snapshot\"\n  example value() => 12\n  otherwise → fold(iter([1, 2]), 0, |a: Int, x: Int| → a * 10 + x)\n", "value() => 12");
  const std::string badPrefix = "fn value() -> Int\n  intent \"Reject invalid iterator types before emission\"\n";
  test("iter rejects removed collection type", badPrefix + "  let it = iter(stack_new(1))\n  otherwise → 0\n", "没有定义", false);
  test("iter rejects Map", badPrefix + "  let it = iter(map_new(1, 2))\n  otherwise → 0\n", "Map/Graph iteration is unsupported", false);
  test("unknown empty list", badPrefix + "  let it = iter([])\n  otherwise → 0\n", "空集合的迭代元素类型", false);
  test("filter requires Bool", badPrefix + "  let it = filter(iter([1]), |x: Int| → x)\n  otherwise → 0\n", "type mismatch", false);
  test("map input type mismatch", badPrefix + "  let it = map(iter([1]), |x: Text| → x)\n  otherwise → 0\n", "inconsistent", false);
  test("fold accumulator type mismatch", badPrefix + "  otherwise → fold(iter([1]), 0, |a: Int, x: Int| → \"bad\")\n", "inconsistent", false);
  test("next requires Iterator", badPrefix + "  let x = next([1])\n  otherwise → 0\n", "type mismatch", false);
  test("Iterator arity", "fn value(x: Iterator<Int, Text>) -> Int\n  intent \"Reject extra parameters\"\n  otherwise → 0\n", "类型参数", false);
  test("Unit map result", badPrefix + "  let x = map(iter([1]), |x: Int| → println(x))\n  otherwise → 0\n", "cannot retain", false);
  test("next carries a nested aggregate", R"THS(enum Packet<T>
  Data(value: T)
  Empty
fn readOption(x: Option<Text>) -> Text
  intent "Read the innermost payload"
  otherwise → match x
    Option.Some(value) → value
    Option.None → "none"
fn unbox(packet: Packet<List<Option<Text>>>) -> Text
  intent "Read nested storage after next"
  otherwise → match packet
    Packet.Data(xs) → readOption(list_get(xs, 0, None))
    Packet.Empty → "empty"
fn value() -> Text
  intent "Return full payloads through Option"
  example value() => "payload"
  let it = iter([Packet::<List<Option<Text>>>.Data([Some("payload")])])
  otherwise → match next(it)
    Option.Some(packet) → unbox(packet)
    Option.None → "bad"
)THS", "value() => \"payload\"");
  test("nested List and Option type changing map", R"THS(fn value() -> Int
  intent "Map to nested storage and fold a distinct accumulator type"
  example value() => 42
  let it = map(iter([true]), |x: Bool| → Some([when x → 42 otherwise → 0]))
  let lists = collect(it)
  otherwise → match list_get(lists, 0, None)
    Option.Some(xs) → list_get(xs, 0, 0)
    Option.None → 0
)THS", "value() => 42");
  test("filter stability and partial cursor", R"THS(fn value() -> Int
  intent "Only inspect remaining elements and preserve order"
  example value() => 24
  let it = iter([9, 2, 1, 4, 3])
  let skipped = next(it)
  let selected = filter(it, |x: Int| → x % 2 == 0)
  otherwise → fold(selected, 0, |a: Int, x: Int| → a * 10 + x)
)THS", "value() => 24");
  test("closure capture remains live only during eager call", R"THS(fn pipeline(n: Int) -> Iterator<Text>
  intent "Finish captured callbacks before returning"
  let suffix = "!"
  otherwise → map(iter([n]), |x: Int| → when x == n → "ok" + suffix otherwise → "bad")
fn value() -> Text
  intent "Consume a returned snapshot without retaining stack environments"
  example value() => "ok!"
  otherwise → fold(pipeline(7), "", |a: Text, x: Text| → a + x)
)THS", "value() => \"ok!\"");
  test("closure argument expression evaluated once", R"THS(fn present(x: Option<Bool>) -> Bool
  intent "Observe one next call"
  otherwise → match x
    Option.Some(value) → value
    Option.None → false
fn record(x: Int) -> Int
  intent "Map a callback"
  otherwise → x
fn value() -> Int
  intent "Consume exactly one next while selecting the closure"
  example value() => 104
  let source = iter([true, false])
  let output = map(iter([1, 3]), when present(next(source)) → |x: Int| → record(x) otherwise → |x: Int| → record(9))
  otherwise → len(collect(source)) * 100 + fold(output, 0, |a: Int, x: Int| → a + x)
)THS", "value() => 104");
  test("immutable list fallback and append", R"THS(fn value() -> Int
  intent "Keep existing List value semantics"
  example value() => 179
  let xs = [1]
  let it = iter(xs)
  let ys = list_append(xs, 9)
  otherwise → len(collect(it)) * 100 + list_get(xs, -1, 7) * 10 + list_get(ys, 1, 0)
)THS", "value() => 179");
  test("Text Set and Bool List", R"THS(fn value() -> Text
  intent "Use Text and Bool element snapshots"
  example value() => "ba"
  let words = set_new("b")
  words = set_add(words, "a")
  let flags: List<Bool> = [false, true]
  let result = fold(iter(words), "", |a: Text, x: Text| → a + x)
  otherwise → when fold(iter(flags), 0, |a: Int, x: Bool| → a + when x → 1 otherwise → 0) == 1 → result otherwise → "bad"
)THS", "value() => \"ba\"");
  test("empty mutable snapshot", R"THS(fn value() -> Int
  intent "Keep an empty collection snapshot empty"
  example value() => 0
  let xs: Set<Text> = set_new()
  let it = iter(xs)
  xs = set_add(xs, "later")
  let a = next(it)
  let b = next(it)
  otherwise → len(collect(it))
)THS", "value() => 0");
  test("len rejects iterator handle", badPrefix + "  otherwise → len(iter([1]))\n", "len(collect(iterator))", false);
  test("nested closure storage rejected", badPrefix + "  let it = iter([[|x: Int| → x]])\n  otherwise → 0\n", "cannot retain", false);
  test("enum closure storage rejected", "enum Callback\n  Value(f: Fn<Int> -> Int)\n" + badPrefix + "  let it = iter([Callback.Value(|x: Int| → x)])\n  otherwise → 0\n", "cannot retain", false);
  test("collection aggregate snapshot", R"THS(fn value() -> Bool
  intent "Iterate composite Set elements through an owned snapshot"
  example value() => true
  let values = set_new([1])
  let it = iter(values)
  values = set_remove(values, [1])
  values = set_add(values, [2])
  otherwise → collect(it) == [[1]] and set_has(values, [2])
)THS", "value() => true");
  test("iterator element assignment mismatch", badPrefix + "  let it: Iterator<Text> = iter([1])\n  otherwise → 0\n", "Text", false);
  {
    std::ofstream module(dir / "helpers.ths", std::ios::binary);
    module << R"THS(pub fn snapshot<T>(xs: List<T>) -> Iterator<T>
  intent "Export a typed snapshot through a module alias"
  otherwise → iter(xs)
pub fn remaining<T>(it: Iterator<T>) -> List<T>
  intent "Use the generic library within an imported module"
  otherwise → collect(it)
)THS";
    if (!module.good()) return 2;
  }
  test("module alias Iterator and nested Option", R"THS(import helpers as h
enum Fault
  Bad
fn checked() -> Option<Int>
  intent "Read an Option from an imported snapshot"
  let xs = h.remaining(h.snapshot([Some(8)]))
  let it = iter(xs)
  otherwise → read(next(it))
fn read(x: Option<Option<Int>>) -> Option<Int>
  intent "Read a nested optional iterator value"
  otherwise → match x
    Option.Some(item) → item
    Option.None → None
fn value() -> Option<Int>
  intent "Observe an imported generic iterator"
  example value() => Some(8)
  otherwise → checked()
)THS", "Some(8)");
  test("default argument uses generic iterator library", R"THS(fn count(xs: List<Int> = collect(iter([1, 2]))) -> Int
  intent "Resolve combinators in defaults"
  otherwise → len(xs)
fn value() -> Int
  intent "Use a default snapshot argument"
  example value() => 2
  otherwise → count()
)THS", "value() => 2");
  test("empty callback expression evaluates but body does not", R"THS(fn present(x: Option<Bool>) -> Bool
  intent "Observe closure selection"
  otherwise → match x
    Option.Some(flag) → flag
    Option.None → false
fn visit(x: Int) -> Int
  intent "Map a callback"
  otherwise → x
fn value() -> Int
  intent "Evaluate the closure argument once even for an empty input"
  example value() => 10
  let flags = iter([true, false])
  let xs: List<Int> = []
  let result = map(iter(xs), when present(next(flags)) → |x: Int| → visit(x) otherwise → |x: Int| → visit(9))
  otherwise → len(collect(flags)) * 10 + len(collect(result))
)THS", "value() => 10");
  test("filter keeps only matching values in order", R"THS(fn keep(x: Int) -> Bool
  intent "Filter by parity"
  otherwise → x % 2 == 0
fn value() -> Bool
  intent "Keep matching values in source order"
  example value() => true
  let result = filter(iter([3, 1, 2, 4]), |x: Int| → keep(x))
  otherwise → collect(result) == [2, 4]
)THS", "value() => true");
  test("growing iterator specialization is bounded", R"THS(fn grow<T>(it: Iterator<T>) -> Int
  intent "Reject recursive type growth using the existing generic guard"
  otherwise → grow(iter([collect(it)]))
fn value() -> Int
  intent "Start recursive specialization"
  otherwise → grow(iter([1]))
)THS", "limit", false);
  test("Iterator printing rejected in frontend", badPrefix + "  println(iter([1]))\n  otherwise → 0\n", "Iterator output", false);
  test("nested Iterator printing rejected in frontend", badPrefix + "  println(Some(iter([1])))\n  otherwise → 0\n", "Iterator output", false);
  test("Iterator examples rejected in frontend", R"THS(fn value() -> Iterator<Int>
  intent "Reject unsupported output before emission"
  example value() => iter([1])
  otherwise → iter([1])
)THS", "不能作结构比较", false);
  ++cases;
  try {
    const std::string source = R"THS(fn value() -> Int
  intent "Share the existing generic specialization cache"
  let a = map(iter([1]), |x: Int| → x + 1)
  let b = map::<Int, Int>(iter([2]), |x: Int| → x + 1)
  otherwise → fold(a, 0, |acc: Int, x: Int| → acc + x) + len(collect(b))
)THS";
    auto compiled = thesis::compileFrontend(source, "iterator-contract.ths");
    thesis::inferTypes(compiled.program);
    size_t maps = 0;
    for (const auto &d : compiled.program.decls)
      if (d.kind == thesis::Decl::Fn && d.fn.genericOrigin == "map") ++maps;
    if (maps != 1) throw std::runtime_error("iterator bypassed generic specialization cache");
    const auto count = compiled.program.decls.size();
    thesis::inferTypes(compiled.program);
    if (compiled.program.decls.size() != count) throw std::runtime_error("iterator reinjected on repeated inference");
    const auto formatted = thesis::formatSource(source, "iterator-format.ths");
    if (thesis::formatSource(formatted, "iterator-format.ths") != formatted ||
        formatted.find("map::<Int, Int>") == std::string::npos)
      throw std::runtime_error("iterator format round trip");
  } catch (const std::exception &e) { ++failures; std::printf("FAIL native iterator contracts: %s\n", e.what()); }
  std::printf("%d iterator cases, %d failures\n", cases, failures);
  if (!failures) std::filesystem::remove_all(dir);
  return failures ? 1 : 0;
}
