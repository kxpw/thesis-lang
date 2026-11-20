// File-local namespace and visibility regressions through the real native CLI.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

namespace fs = std::filesystem;
int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const fs::path dir = fs::temp_directory_path() /
      ("thesis-modules-" + std::to_string(std::random_device{}()));
  if (!fs::create_directory(dir)) return 2;
  int failures = 0, cases = 0;
  const auto put = [&](const std::string &file, const std::string &text) {
    const fs::path path = dir / file;
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
    if (!out.good()) { std::printf("cannot write %s\n", file.c_str()); ++failures; }
  };
  const auto fn = [](const std::string &name, const std::string &body) {
    return "fn " + name + "() -> Int\n  intent \"module fixture\"\n  otherwise → " + body + "\n";
  };
  const auto check = [&](const char *label, const std::string &source,
                         const std::string &reason = "", const std::string &command = "check",
                         const std::string &expected = "") {
    ++cases;
    put("main.ths", source);
    const auto r = thesis::captureProcess(argv[1], {command, (dir / "main.ths").string()});
    if ((reason.empty() ? r.code != 0 : r.code == 0 || r.stderrText.find(reason) == std::string::npos) ||
        (!expected.empty() && r.stdoutText.find(expected) == std::string::npos)) {
      ++failures;
      std::printf("FAIL %s (%d)\n%s%s\n", label, r.code, r.stdoutText.c_str(), r.stderrText.c_str());
    }
  };
  const std::string traitSource = R"THS(pub trait Measure
  fn measure(self: Self) -> Int
pub enum Number
  Value(value: Int)
impl Measure for Number
  fn measure(self: Number) -> Int
    intent "measure a nominal enum"
    example measure(Number.Value(7)) => 7
    otherwise → match self
      Number.Value(value) → value
pub fn measured<T: Measure>(x: T) -> Int
  intent "dispatch inside the defining module"
  otherwise → Measure.measure(x)
)THS";
  put("traits.ths", traitSource);
  put("othertraits.ths", traitSource);
  const std::string traitValue = "fn value() -> Int\n  intent \"module trait dispatch\"\n  example value() => 42\n  otherwise → a.measured(a.Number.Value(42))\n";
  check("trait exported generic and enum", "import traits as a\n" + traitValue, "", "test", "value() => 42");
  check("trait selected import retains implementation", "import traits (measured, Number) as a\n" + traitValue, "", "test", "value() => 42");
  check("trait repeated aliases share impl identity", "import traits as a\nimport traits as b\n" + traitValue, "", "test", "value() => 42");
  check("trait qualified direct dispatch", "import traits as a\n" + fn("value", "a.Measure.measure(a.Number.Value(42))"));
  check("trait alias constraint and method", "import traits as a\nfn local<T: a.Measure>(x: T) -> Int\n  intent \"alias constraint\"\n  otherwise → a.Measure.measure(x)\nfn value() -> Int\n  intent \"alias dispatch\"\n  example value() => 42\n  otherwise → local(a.Number.Value(42))\n", "", "test", "value() => 42");
  check("trait nominal receiver distinct", "import traits as a\nimport othertraits as b\n" + fn("value", "a.measured(b.Number.Value(1))"), "没有实现");
  check("duplicate impl through aliases", "import traits as a\nimport traits as b\nimpl b.Measure for a.Number\n  fn measure(self: a.Number) -> Int\n    intent \"duplicate\"\n    otherwise → 0\n", "同一个 trait 对同一个类型实现了两次");
  put("private_trait.ths", "trait Hidden\n  fn value(self: Self) -> Int\npub " + fn("visible", "1"));
  check("private trait alias inaccessible", "import private_trait as a\nfn local<T: a.Hidden>(x: T) -> Int\n  intent \"private\"\n  otherwise → 0\n", "没有导出的名字");
  check("independent same-name trait impls coexist", "import traits as a\nimport othertraits as b\nfn value() -> Int\n  intent \"distinct nominal traits\"\n  example value() => 42\n  otherwise → a.measured(a.Number.Value(20)) + b.measured(b.Number.Value(22))\n", "", "test", "value() => 42");
  check("external impl uses exported nominal trait", "import traits (Measure) as a\nenum Local\n  Value(value: Int)\nimpl a.Measure for Local\n  fn measure(self: Local) -> Int\n    intent \"external nominal implementation\"\n    otherwise → match self\n      Local.Value(value) → value\nfn value() -> Int\n  intent \"external implementation dispatch\"\n  example value() => 42\n  otherwise → a.Measure.measure(Local.Value(42))\n", "", "test", "value() => 42");
  check("trait ast preserves declarations", "import traits as a\n" + traitValue, "", "ast", "\"methods\"");
  put("a.ths", "const SECRET = 10\n" + fn("helper", "SECRET") +
      "pub const VALUE = 2\npub enum Kind\n  One\n  Two\npub enum Box\n  Item(value: Int)\n" +
      "pub " + fn("value", "helper() + VALUE") +
      "pub fn choose(x: Kind) -> Kind\n  intent \"identity\"\n  otherwise → x\n" +
      "pub fn box() -> Box\n  intent \"payload\"\n  otherwise → Box.Item(9)\n" +
      "pub fn defaulted(n: Int = SECRET) -> Int\n  intent \"default\"\n  otherwise → n\n");
  put("b.ths", "const SECRET = 20\n" + fn("helper", "SECRET") +
      "pub const VALUE = 3\npub enum Kind\n  One\n  Two\n" + "pub " + fn("value", "helper() + VALUE"));
  put("legacy.ths", "const BASE = 4\n" + fn("helper", "BASE") + fn("value", "helper()"));
  const std::string example =
      "fn result() -> Int\n  intent \"namespace execution\"\n  example result() => 47\n"
      "  otherwise → a.value() + b.value() + a.VALUE + a.defaulted(10)\n";
  check("aliases/private helpers native", "import a as a\nimport b as b\n" + example, "", "test", "result() => 47");
  check("selected export retains private helper",
        "import a (value)\nfn main(out: Console) -> Unit\n  intent \"module fixture\"\n"
        "  otherwise → println(out, text_from_int(value()))\n",
        "", "run");
  check("legacy exports", "import legacy\n" + fn("result", "helper() + BASE + value()"));
  check("legacy alias", "import legacy as m\n" + fn("result", "m.helper() + m.BASE"));
  check("private function alias", "import a as m\n" + fn("result", "m.helper()"), "没有导出的名字");
  check("private constant alias", "import a as m\n" + fn("result", "m.SECRET"), "没有导出的名字");
  check("private function unqualified", "import a\n" + fn("result", "helper()"), "没有定义的函数 helper");
  check("private constant unqualified", "import a\n" + fn("result", "SECRET"), "没有定义的名字 SECRET");
  check("private selective", "import a (helper)\n", "导入的名字不存在");
  check("alias excludes unqualified names", "import a as m\n" + fn("result", "value()"), "没有定义的函数 value");
  check("selection restricts alias", "import a (value) as m\n" + fn("result", "m.VALUE"), "没有导出的名字");
  check("different selections forward", "import a (value)\nimport a (VALUE)\n" + fn("result", "value() + VALUE"));
  check("different selections reverse", "import a (VALUE)\nimport a (value)\n" + fn("result", "value() + VALUE"));
  check("repeat identical import", "import a (value)\nimport a (value)\n" + fn("result", "value()"));
  check("cached import validates selection", "import a (value)\nimport a (missing)\n", "导入的名字不存在");
  check("two aliases one module", "import a as x\nimport a as y\n" + fn("result", "x.value() + y.value()"));
  check("unqualified conflict", "import a\nimport b\n", "导入的名字");
  check("alias conflict", "import a as m\nimport b as m\n", "导入的别名");
  check("alias own declaration conflict", "import a as result\n" + fn("result", "1"), "导入的别名");
  check("parameter shadow", "import a as m\nfn result(m: Int) -> Int\n  intent \"shadow\"\n  example result(7) => 7\n  otherwise → m\n", "", "test", "result(7) => 7");
  check("local const shadows imported name", "import a (VALUE)\nfn result() -> Int\n  intent \"shadow\"\n  example result() => 5\n  const VALUE = 5\n  otherwise → VALUE\n", "", "test", "result() => 5");
  check("closure shadows imported function", "import a (value)\nfn result() -> Int\n  intent \"shadow\"\n  example result() => 8\n  let value = |x: Int| → x + 1\n  otherwise → value(7)\n", "", "test", "result() => 8");
  check("qualified enum constructor signature match", "import a as m\nfn result(x: m.Kind) -> Int\n  intent \"match\"\n  example result(m.Kind.One) => 4\n  otherwise → match m.choose(x)\n    m.Kind.One → 4\n    m.Kind.Two → 5\n", "", "test", "result(m.Kind.One) => 4");
  check("qualified enum payload pattern", "import a as m\nfn result() -> Int\n  intent \"payload match\"\n  example result() => 9\n  otherwise → match m.box()\n    m.Box.Item(value) → value\n", "", "test", "result() => 9");
  check("local alias shadow keeps field projection", "import a as m\nfn result() -> Int\n  intent \"projection\"\n  example result() => 9\n  let m = m.Box.Item(9)\n  otherwise → m.value\n", "", "test", "result() => 9");
  check("qualified generic type", "import a as m\nfn result(xs: List<m.Kind>) -> m.Kind\n  intent \"generic\"\n  otherwise → m.Kind.One\n");
  check("nominal enums stay distinct", "import a as a\nimport b as b\nfn result() -> a.Kind\n  intent \"distinct\"\n  otherwise → b.Kind.One\n", "声明返回");
  put("private_type.ths", "enum Hidden\n  Value\npub " + fn("visible", "1"));
  check("private type", "import private_type as m\nfn result(x: m.Hidden) -> Int\n  intent \"private\"\n  otherwise → 1\n", "没有导出的名字");
  put("left.ths", "import legacy (value)\n" + fn("left", "value()"));
  put("right.ths", "import legacy (helper)\n" + fn("right", "helper()"));
  check("diamond selections", "import left\nimport right\n" + fn("result", "left() + right() + value() + helper()"));
  put("encapsulated.ths", "import a (VALUE)\npub " + fn("public_value", "VALUE"));
  check("transitive private import", "import encapsulated\n" + fn("result", "VALUE"), "没有定义的名字 VALUE");
  check("transitive dependency callable", "import encapsulated\n" + fn("result", "public_value()"), "", "emit", "define internal");
  check("pub import rejected", "pub import a\n", "pub 后面只能");
  check("two-module imports reversed", "import b as b\nimport a as a\n" + example, "", "test", "result() => 47");
  check("qualified constant before root const", "import a as m\nconst ROOT = m.VALUE\n" + fn("result", "ROOT"));
  check("closure parameter shadows alias", "import a as m\nfn result() -> Int\n  intent \"closure scope\"\n  example result() => 6\n  let f = |m: Int| → m + 1\n  otherwise → f(5)\n", "", "test", "result() => 6");
  check("loop binding and scope restoration", "import a as m\nfn result() -> Int\n  intent \"loop scope\"\n  example result() => 5\n  let total = 0\n  for m in 0..2\n    let VALUE = m + 1\n    total = total + VALUE\n  otherwise → total + m.VALUE\n", "", "test", "result() => 5");
  check("match binder shadows alias", "import a as m\nfn result() -> Int\n  intent \"pattern scope\"\n  example result() => 9\n  otherwise → match m.Box.Item(9)\n    m.Box.Item(m) → m\n", "", "test", "result() => 9");
  check("selected exported type", "import a (Kind, choose)\nfn result(x: Kind) -> Kind\n  intent \"selected type\"\n  otherwise → choose(x)\n");
  check("pub AST flag", "pub " + fn("result", "1"), "", "ast", "\"public\": true");
  put("peer.ths", fn("hidden_caller", "SECRET"));
  check("sibling private name cannot leak", "import a as m\nimport peer\n" + fn("result", "m.value()"), "没有定义的名字 SECRET");
  check("diamond emits only one helper", "import left\nimport right\nfn result() -> Int\n  intent \"diamond execution\"\n  example result() => 16\n  otherwise → left() + right() + value() + helper()\n", "", "test", "result() => 16");
  put("pkg/thesis.toml", "[package]\nname = \"app\"\n[dependencies]\nlib = \"../libpkg\"\n");
  put("libpkg/thesis.toml", "[package]\nname = \"lib\"\n");
  put("libpkg/src/main.ths", fn("helper", "20") + "pub " + fn("from_lib", "helper()"));
  // 入口只能是 `Unit` / `Result`（ROADMAP 2.2），所以「私有 helper 与依赖同名
  // 遮蔽」这条规格改由一个普通函数 `result` 来断言，入口只负责把它打印出来。
  put("pkg/src/main.ths", fn("helper", "10") +
      "pub fn main(out: Console) -> Unit\n  intent \"package execution\"\n"
      "  otherwise → println(out, text_from_int(result()))\n"
      "fn result() -> Int\n  intent \"private helper plus dependency\"\n"
      "  example result() => 30\n  otherwise → helper() + from_lib()\n");
  const auto package = [&](bool succeeds, const std::string &reason) {
    ++cases;
    const auto r = thesis::captureProcess(argv[1], {succeeds ? "test" : "check", (dir / "pkg").string()});
    if (succeeds ? r.code != 0 || r.stdoutText.find("result() => 30") == std::string::npos :
        r.code == 0 || r.stderrText.find(reason) == std::string::npos) {
      ++failures; std::printf("FAIL package: %s%s\n", r.stdoutText.c_str(), r.stderrText.c_str());
    }
  };
  package(true, "");
  put("pkg/src/main.ths", "pub " + fn("from_lib", "10"));
  package(false, "重复定义");
  // 入口写成 `-> Unit` 才能越过 T0463，让下面那条断言真的测到「调用了没定义的
  // helper」——否则报的是入口签名，测不到想测的那件事。
  put("pkg/src/main.ths",
      "pub fn main(out: Console) -> Unit\n  intent \"module fixture\"\n"
      "  otherwise → println(out, text_from_int(helper()))\n");
  package(false, "没有定义的函数 helper");
  put("integrated_builtins.ths", R"ths(pub fn byte_count(fs: Fs) -> Int
  intent "Use the imported module's private FileStat and IoError."
  otherwise → match fs_stat(fs, "sample.txt")
    Result.Ok(info) → info.size
    Result.Err(_) → 0
pub fn matches() -> Bool
  intent "Use the imported module's private regex result types."
  otherwise → match regex_find("[a-z]+", "abc")
    Result.Ok(hit) → match hit
      Option.Some(item) → item.end == 3
      Option.None → false
    Result.Err(_) → false
)ths");
  check("stream and regex builtins inside imported module", R"ths(import integrated_builtins as m
fn result(fs: Fs) -> Int
  intent "Check module-private builtin result types lower correctly."
  example result(fake_fs_file(fake_fs(), "sample.txt", "four")) => 4
  when m.matches() → m.byte_count(fs)
  otherwise → 0
)ths", "", "test", "=> 4");
  put("optional.ths", R"(pub fn keep(value: Int) -> Option<Int>
  intent "Export an optional result."
  when value > 0 → Option.Some(value)
  otherwise → None
)");
  const std::string propagated = R"(fn adjusted(value: Int) -> Option<Int>
  intent "Open an imported optional result."
  example adjusted(4) => Some(5)
  example adjusted(0) => None
  otherwise → match m.keep(value)
    Option.Some(found) → Some(found + 1)
    Option.None → None
fn read(value: Option<Int>) -> Int
  intent "Match an optional value after name resolution."
  example read(m.keep(4)) => 4
  example read(None) => 0
  otherwise → match value
    Option.Some(found) → found
    Option.None → 0
)";
  check("module Option match", "import optional as m\n" + propagated, "", "test", "adjusted(4) => Some(5)");
  check("formatter with pub and Option", "import optional as m\n" + propagated, "", "format", "match m.keep(value)");
  check("no ? operator", R"(fn loop(value: Option<Bool>) -> Option<Int>
  intent "The language has no ? operator."
  while value?
    break
  otherwise → Some(1)
)", "thesis 没有 ? 运算符");
  check("while short circuit CFG", R"(fn loop(value: Bool) -> Int
  intent "Evaluate a compound loop condition."
  example loop(false) => 2
  example loop(true) => 2
  while value and true
    break
  otherwise → 2
)", "", "test", "2 个例子通过");
  check("Option constructor names may be local values", R"(fn identity(none: Option<Int>) -> Option<Int>
  intent "Return the supplied local value."
  example identity(Some(8)) => Some(8)
  example identity(None) => None
  let Some = |n: Int| → none
  otherwise → Some(1)
fn identity_upper(None: Option<Text>) -> Option<Text>
  intent "Keep an uppercase local identifier."
  example identity_upper(Some("kept")) => Some("kept")
  otherwise → None
)", "", "test", "3 个例子通过");
  check("user Option enum stays nominal", R"(enum Option
  Some(value: Int)
  None
fn read() -> Int
  intent "Construct and match a user enum named Option."
  example read() => 3
  otherwise → match Option.Some(3)
    Option.Some(n) → n
    Option.None → 0
)", "", "test", "read() => 3");
  check("Option read and append inference", R"(fn read() -> Option<Int>
  intent "Unwrap the nested Option from a list read."
  example read() => Some(2)
  let xs = list_append([Some(2)], None)
  otherwise → match list_get(xs, 0)
    Option.Some(value) → value
    Option.None → None
fn absent() -> Option<Int>
  intent "An out-of-range read is None."
  example absent() => None
  otherwise → match list_get([Some(2)], 9)
    Option.Some(value) → value
    Option.None → None
)", "", "test", "2 个例子通过");
  check("list context does not hide mismatched values",
      fn("bad", "list_append([1], true)"), "列表元素类型不匹配");
  check("private executable entry", R"(pub const VALUE = 3
fn main(out: Console) -> Unit
  intent "Run a private entry despite other public declarations."
  otherwise → println(out, "PRIVATE_ENTRY_RAN")
)", "", "run", "PRIVATE_ENTRY_RAN");
  check("global aggregate field projection", R"(enum Box
  Item(value: Int)
const BOX = Box.Item(9)
fn read() -> Int
  intent "Read a concrete global aggregate field."
  example read() => 9
  otherwise → BOX.value
)", "", "test", "read() => 9");
  check("aliased default argument sees declaration globals",
      "import a as m\nfn read() -> Int\n  intent \"Use the exported declaration default.\"\n  example read() => 10\n  otherwise → m.defaulted()\n",
      "", "test", "read() => 10");
  check("dependent defaults use earlier arguments once", R"(fn add(first: Int, second: Int = first + 1) -> Int
  intent "Bind defaults in declaration parameter order."
  otherwise → first + second
fn read() -> Int
  intent "Supply a default from the earlier argument."
  example read() => 9
  otherwise → add(4)
)", "", "test", "read() => 9");
  check("missing required argument is a frontend error", R"(fn needs(value: Int) -> Int
  intent "Require an explicit argument."
  otherwise → value
fn read() -> Int
  intent "Reject an omitted required value."
  otherwise → needs()
)", "缺少必填参数");
  put("cycle.ths", "import main\n");
  check("module cycle", "import cycle\n", "模块循环导入");
  std::error_code ec;
  fs::remove_all(dir, ec);
  if (ec) { ++failures; std::printf("cleanup: %s\n", ec.message().c_str()); }
  std::printf("%d module regressions, %d failures\n", cases, failures);
  return failures ? 1 : 0;
}
