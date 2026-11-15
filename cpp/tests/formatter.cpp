#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

#include "thesis/parser.h"
#include "thesis/source_format.h"
#include "thesis/toolchain.h"

namespace fs = std::filesystem;
namespace {
int checks = 0;
void require(bool condition, const std::string &message) {
  ++checks;
  if (!condition) throw std::runtime_error(message);
}
std::string read(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) throw std::runtime_error("cannot read " + p.string());
  return std::string(std::istreambuf_iterator<char>(in), {});
}
void put(const fs::path &p, const std::string &s) {
  std::ofstream out(p, std::ios::binary);
  out.write(s.data(), static_cast<std::streamsize>(s.size()));
  if (!out) throw std::runtime_error("cannot write fixture");
}
void sameTokens(const std::string &a, const std::string &b) {
  const auto before = thesis::tokenize(a, thesis::Source("before.ths", thesis::splitLines(a)));
  const auto after = thesis::tokenize(b, thesis::Source("after.ths", thesis::splitLines(b)));
  require(before.size() == after.size(), "token count changed");
  for (size_t i = 0; i < before.size(); ++i) {
    const auto &x = before[i];
    const auto &y = after[i];
    const bool arrowEquiv = (x.strValue == "->" && y.strValue == "\xE2\x86\x92") ||
                            (x.strValue == "\xE2\x86\x92" && y.strValue == "->");
    require(x.kind == y.kind && x.vk == y.vk && (x.strValue == y.strValue || arrowEquiv),
            "token text changed");
    if (x.kind == thesis::TokenKind::Number) require(x.intValue == y.intValue, "number changed");
  }
}
void exact(const std::string &s, const std::string &want) {
  const auto got = thesis::formatSource(s, "format-test.ths");
  require(got == want, "unexpected formatting");
  require(thesis::formatSource(got, "format-test.ths") == got, "not idempotent");
  thesis::parse(got, "format-test.ths");
  sameTokens(s, got);
}
void unit() {
  exact("", "\n");
  exact("   \n\n", "\n\n");
  exact("# a \"\"\"  \t", "# a \"\"\"  \t\n");
  exact("fn f() -> Int  \n    intent \"keep  # text\"  \n    otherwise → 1 \t",
        "fn f() -> Int\n  intent \"keep  # text\"\n  otherwise → 1\n");
  exact("fn f() -> Int\r\n    intent \"raw\"\r\n    otherwise → 1  \r\n",
        "fn f() -> Int\r\n  intent \"raw\"\r\n  otherwise → 1\r\n");
  const std::string raw =
      "\"\"\"\n          raw # not a comment  \n"
      "            \" quote \\{ untouched }\n      \n          \"\"\"";
  exact("fn f() -> Text\n    # before intent  \t\n    intent " + raw +
        "  \n    otherwise → " + raw + " # last comment  \t",
        "fn f() -> Text\n  # before intent  \t\n  intent " + raw +
        "\n  otherwise → " + raw + " # last comment  \t\n");
  exact("fn f() -> Int\n    intent \"nested\"\n    let x = 0\n    while x < 2\n          x = x + 1  \n    otherwise → x",
        "fn f() -> Int\n  intent \"nested\"\n  let x = 0\n  while x < 2\n    x = x + 1\n  otherwise → x\n");
  exact("const x = [\n           1, # keep  \n       2\n    ] \n",
        "const x = [\n  1, # keep  \n  2\n  ]\n");
  exact(R"THS(const x = "a{"# \""}b\{c\}\n"   )THS",
        R"THS(const x = "a{"# \""}b\{c\}\n")THS" "\n");
  const std::string quotes = R"THS(const x = "\"#\\"  # keep """)THS" "  \t";
  exact(quotes, quotes + "\n");
  exact("fn f() -> Int\n intent \"one-space nesting\"\n let x = 0\n while x < 2\n  while x < 1\n   x = x + 1\n  x = x + 1\n otherwise → x",
        "fn f() -> Int\n  intent \"one-space nesting\"\n  let x = 0\n  while x < 2\n    while x < 1\n      x = x + 1\n    x = x + 1\n  otherwise → x\n");
  // 分支箭头：`->` 也接受，格式化器统一成 `→`；签名里的 `->` 保持不变（1.10）。
  exact("fn f() -> Int\n  intent \"arrow\"\n  when true -> 1\n  otherwise -> 2\n",
        "fn f() -> Int\n  intent \"arrow\"\n  when true → 1\n  otherwise → 2\n");
  exact("fn f(x: Option<Int>) -> Int\n  intent \"match arrow\"\n  otherwise -> match x\n    Option.Some(v) -> v\n    Option.None -> 0\n",
        "fn f(x: Option<Int>) -> Int\n  intent \"match arrow\"\n  otherwise → match x\n    Option.Some(v) → v\n    Option.None → 0\n");
  bool rejected = false;
  try { thesis::formatSource("fn bad(", "bad.ths"); }
  catch (const thesis::ThesisError &) { rejected = true; }
  require(rejected, "invalid input accepted");
  int corpus = 0;
  for (const auto &e : fs::recursive_directory_iterator("../examples")) {
    if (!e.is_regular_file() || e.path().extension() != ".ths") continue;
    const auto s = read(e.path());
    const auto got = thesis::formatSource(s, e.path().string());
    require(thesis::formatSource(got, e.path().string()) == got, "corpus idempotence: " + e.path().string());
    sameTokens(s, got);
    ++corpus;
  }
  std::cout << "formatter corpus: " << corpus << " files parsed and idempotent\n";
}
void cli(const std::string &exe, const fs::path &dir) {
  const auto file = dir / "source with spaces.ths";
  const auto formattedFile = dir / "formatted.ths";
  const std::string source = "fn f() -> Int\r\n    intent \"\"\"\r\n        keep  \t\r\n        \"\"\"  \r\n    otherwise → 1 \t";
  const auto want = thesis::formatSource(source, file.string());
  put(file, source);
  auto run = [&](const std::vector<std::string> &args) { return thesis::captureProcess(exe, args); };
  auto r = run({"format", file.string()});
  require(r.code == 0 && r.stderrText.empty(), "format failed: " + r.stderrText);
  require(r.stdoutText == want, "CLI changed bytes, including CRLF literals");
  require(read(file) == source, "format wrote source file");
  r = run({"format", "--check", file.string()});
  require(r.code != 0 && r.stdoutText.empty() && r.stderrText.empty(), "dirty check contract");
  require(read(file) == source, "check wrote source file");
  put(formattedFile, want);
  r = run({"format", "--check", formattedFile.string()});
  require(r.code == 0 && r.stdoutText.empty() && r.stderrText.empty(), "clean check contract");
  r = run({"format", formattedFile.string()});
  require(r.code == 0 && r.stdoutText == want, "CLI not idempotent");
  put(formattedFile, "import missing_module\nconst x = 1\n");
  r = run({"format", "--check", formattedFile.string()});
  require(r.code == 0, "formatter resolved imports or ran checker");
  put(formattedFile, "fn bad(");
  r = run({"format", "--error-format=json", formattedFile.string()});
  require(r.code != 0 && r.stdoutText.empty() && r.stderrText.find("code") != std::string::npos, "invalid-source diagnostic");
  require(read(formattedFile) == "fn bad(", "error modified source");
  for (const auto &args : std::vector<std::vector<std::string>>{
       {"format"}, {"format", "--check"}, {"format", file.string(), file.string()},
       {"format", "--check", file.string(), file.string()}, {"format", dir.string()},
       {"format", (dir / "missing.ths").string()}, {"check", "--check", file.string()},
       {"format", "--write", file.string()}}) {
    r = run(args);
    require(r.code != 0 && r.stdoutText.empty(), "invalid CLI accepted");
  }
  r = run({"--help"});
  require(r.code == 0 && r.stdoutText.find("format") != std::string::npos, "format absent from help");
}
}  // namespace
/// ROADMAP 3.4 标准③：仓库里 `examples/` 下的每个 `.ths` 都已经是格式化后的样子。
/// 这就是 CI 的 `format --check` 把关点 —— 有了它，「箭头对齐」不会在某次提交里
/// 被悄悄改回去。
void everyExampleIsFormatted() {
  size_t files = 0;
  for (const auto &entry : fs::recursive_directory_iterator(fs::path("..") / "examples")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".ths") continue;
    const std::string source = read(entry.path());
    const std::string formatted = thesis::formatSource(source, entry.path().string());
    require(formatted == source,
            "example is not formatted: " + entry.path().string());
    ++files;
  }
  require(files >= 30, "expected at least 30 example files, saw " + std::to_string(files));
}

int main(int argc, char **argv) {
  everyExampleIsFormatted();
  if (argc != 2) return 2;
  const auto dir = fs::temp_directory_path() /
      ("thesis-formatter-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(dir);
    unit();
    cli(argv[1], dir);
    fs::remove_all(dir);
    std::cout << "formatter: " << checks << " checks passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::cerr << "formatter: " << e.what() << '\n';
    return 1;
  }
}
