// ROADMAP 1.13 标准④：文法里的每条产生式都要有用户（一个真的能解析的程序）。
//
// 两件事：
//   1. 直接读 ROADMAP-DETAIL §2 的 ```text 文法块，收集所有 `name := ...` 的定义，
//      断言每一条都在下面的表里——文法加了产生式却没人用，测试就红。
//   2. 每条产生式给一个最小程序：必须能 parse。
//
// 这里只到语法层（parse），不推断、不发射——标准④说的是「产生式被用到」。
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include "thesis/error.h"
#include "thesis/parser.h"

using namespace thesis;

namespace {

int failures = 0;
int checks = 0;

struct Row {
  const char *production;
  const char *source;
  bool parses;  // false = 这条产生式现在还是保留词，必须被拒
};

const char *kFull = R"THS(enum Box<T>
  Value(value: T)
  Empty

trait Measured
  fn measure(self: Self) -> Int

impl Measured for Int
  fn measure(self: Int) -> Int
    intent "measure"
    otherwise → self

const LIMIT: Int = 4

fn pick<T: Measured>(x: T, fallback: Int = 0) -> Int
  intent "用一个泛型参数和默认值"
  example pick::<Int>(1) => 1
  let total = 0
  total = total + 1
  while total < 2
    total = total + 1
  for i in 0..2
    total = total + i
  for k, v in map_new("a", 1)
    total = total + v
  const local = 1
  let g = |n: Int| → n
  let boxed = Box::<Int>.Value(1)
  when total > 0 -> match boxed
    Box.Value(v) -> v + fallback + LIMIT
    otherwise -> 0
  otherwise -> g(1)
)THS";

const char *kImport = "import lib/math\n\nfn f() -> Int\n  intent \"x\"\n  otherwise → 1\n";

// 6.4：`derive` 列表写在 enum 声明行末尾，块里只列变体。
const char *kDerive = R"THS(enum Box derive Eq, Show
  Value(value: Int)
)THS";

const Row kRows[] = {
    {"program", kFull, true},
    {"decl", kFull, true},
    {"fnDecl", kFull, true},
    {"body", kFull, true},
    {"intent", kFull, true},
    {"example", kFull, true},
    {"clause", kFull, true},
    {"arrow", kFull, true},
    {"params", kFull, true},
    {"stmt", kFull, true},
    {"constDecl", kFull, true},
    {"enumDecl", kFull, true},
    {"deriveClause", kDerive, true},
    {"variant", kFull, true},
    {"traitDecl", kFull, true},
    {"implDecl", kFull, true},
    {"type", kFull, true},
    {"typeParams", kFull, true},
    {"typeParam", kFull, true},
    {"path", kFull, true},
    {"expr", kFull, true},
    {"primary", kFull, true},
    {"arm", kFull, true},
    {"pattern", kFull, true},
    {"typeArgs", kFull, true},
    {"import", kImport, true},
    // `spawn` 在 6.1 落地成表达式：`spawn 调用` 只允许做 `let` 初值。
    {"spawn", "fn f() -> Unit\n  intent \"x\"\n  let t = spawn g()\n  let x = join(t)\n  otherwise → ()\n\nfn g() -> Int\n  intent \"y\"\n  otherwise → 1\n", true},
    // `externDecl` 在 4.1 落地：现在能解析（子句可选，`Foreign` 首参是类型层的规则）。
    {"externDecl", "extern fn c_fn(ffi: Foreign, x: Int) -> Int\n", true},
};

std::string readFile(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

/// 从 ROADMAP-DETAIL 的 ```text 文法块里取所有 `name :=` 定义。
std::set<std::string> grammarProductions(const std::string &markdown) {
  std::set<std::string> out;
  std::vector<std::string> lines;
  size_t row = 0;
  while (row <= markdown.size()) {
    const size_t nl = markdown.find('\n', row);
    const size_t end = nl == std::string::npos ? markdown.size() : nl;
    lines.push_back(markdown.substr(row, end - row));
    if (nl == std::string::npos) break;
    row = nl + 1;
  }
  bool inBlock = false;
  for (const std::string &line : lines) {
    if (!inBlock) {
      if (line.rfind("```text", 0) == 0) inBlock = true;
      continue;
    }
    if (line.rfind("```", 0) == 0) break;
    const size_t def = line.find(":=");
    if (def == std::string::npos) continue;
    size_t begin = 0;
    while (begin < def && (line[begin] == ' ' || line[begin] == '\t')) ++begin;
    size_t end = begin;
    while (end < def && (std::isalnum(static_cast<unsigned char>(line[end])) || line[end] == '_')) ++end;
    if (end > begin) out.insert(line.substr(begin, end - begin));
  }
  return out;
}

}  // namespace

int main(int argc, char **argv) {
  (void)argv;
  if (argc != 1) {
    std::printf("用法: grammar_tests\n");
    return 2;
  }

  for (const Row &row : kRows) {
    ++checks;
    bool threw = false;
    DiagCode code = DiagCode::None;
    try {
      parse(row.source, "grammar.ths");
    } catch (const ThesisError &e) {
      threw = true;
      code = e.code;
    }
    if (row.parses && threw) {
      ++failures;
      std::printf("FAIL 产生式 %s: 最小程序没有解析通过（%s）\n", row.production,
                  code == DiagCode::None ? "无码" : codeId(code));
    } else if (!row.parses && !threw) {
      ++failures;
      std::printf("FAIL 产生式 %s: 本应被保留词拦下，却解析通过了\n", row.production);
    }
  }

  const std::string detail = readFile("../ROADMAP-DETAIL.md");
  const std::set<std::string> productions = grammarProductions(detail);
  std::set<std::string> table;
  for (const Row &row : kRows) table.insert(row.production);
  for (const std::string &production : productions) {
    ++checks;
    if (!table.count(production)) {
      ++failures;
      std::printf("FAIL 文法里的产生式 %s 没有对应的最小程序\n", production.c_str());
    }
  }
  if (productions.size() < 20) {
    ++failures;
    std::printf("FAIL 只从 ROADMAP-DETAIL 里读到 %zu 条产生式，文法块可能没找到\n",
                productions.size());
  }

  if (failures) {
    std::printf("%d 个失败 / %d 项检查\n", failures, checks);
    return 1;
  }
  std::printf("文法覆盖：%zu 条产生式都有能解析的最小程序\n", productions.size());
  return 0;
}