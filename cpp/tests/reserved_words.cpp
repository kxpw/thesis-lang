// 工作包 5.1 ②：保留字表与编译器词表**逐词一致**。
//
// 数据源是 specs/reserved-words.md 的三张逐词表（§2 真关键字 / §3 外来写法 /
// §4 为将来保留）与两张内建名表（§5 类型名与能力名 / §6 构造名）。
// 文档里的词由 markdown 表格解析出来，编译器一侧由 lexer.h 导出的
// keywordWords() / foreignAdviceWords() / reservedWords() 给出。
//
// 断言是**双向**的：
//   - 文档里每个词都在对应的编译器集合里；
//   - 编译器集合里每个词都在文档里。
// 只查一个方向会漏掉两种最常见的漂移：文档写了实现没有，或实现加了文档没写。
//
// 另抽查 isKeyword / isReservedWord / foreignKeywordAdvice 的行为——这三个函数是
// 词法层真正用的，集合对了不等于分派对了。
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "thesis/imports.h"
#include "thesis/lexer.h"
#include "thesis/ty.h"

namespace fs = std::filesystem;

namespace {

int failures = 0;

std::string readFile(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string trim(const std::string &s) {
  size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) ++b;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) --e;
  return s.substr(b, e - b);
}

bool isIdent(const std::string &s) {
  if (s.empty()) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    const bool start = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    const bool cont = start || (c >= '0' && c <= '9');
    if (!(i == 0 ? start : cont)) return false;
  }
  return true;
}

/// 词表里的一行：`| 1 | \`fn\` | … |`。只认**第一列是整数、第二列是反引号词**
/// 的行——文档里还有方向性表格、规则表格，它们的第一列是中文，不会被误收。
bool parseWordRow(const std::string &line, std::string &word) {
  if (line.empty() || line[0] != '|') return false;
  std::vector<std::string> cells;
  size_t pos = 1;
  while (pos <= line.size()) {
    const size_t bar = line.find('|', pos);
    if (bar == std::string::npos) break;
    cells.push_back(line.substr(pos, bar - pos));
    pos = bar + 1;
  }
  if (cells.size() < 2) return false;
  const std::string index = trim(cells[0]);
  if (index.empty()) return false;
  for (char c : index) {
    if (c < '0' || c > '9') return false;
  }
  const std::string cell = trim(cells[1]);
  if (cell.size() < 3 || cell.front() != '`' || cell.back() != '`') return false;
  const std::string bare = cell.substr(1, cell.size() - 2);
  if (!isIdent(bare)) return false;
  word = bare;
  return true;
}

/// 按 `## <n>.` 分节，收集每节里的逐词表。节号用整数，因为文档的标题是
/// `## 2. 真关键字（27 个）` 这种形状。
std::map<int, std::vector<std::string>> parseWordTables(const std::string &text) {
  std::map<int, std::vector<std::string>> out;
  int section = -1;
  size_t row = 0;
  while (row <= text.size()) {
    const size_t nl = text.find('\n', row);
    const size_t end = nl == std::string::npos ? text.size() : nl;
    std::string line = text.substr(row, end - row);
    if (!line.empty() && line.back() == '\r') line.pop_back();

    if (line.rfind("## ", 0) == 0) {
      section = -1;
      size_t i = 3;
      int number = 0;
      bool digits = false;
      while (i < line.size() && line[i] >= '0' && line[i] <= '9') {
        number = number * 10 + (line[i] - '0');
        digits = true;
        ++i;
      }
      if (digits && i < line.size() && line[i] == '.') section = number;
    } else if (section > 0) {
      std::string word;
      if (parseWordRow(line, word)) out[section].push_back(word);
    }

    if (nl == std::string::npos) break;
    row = nl + 1;
  }
  return out;
}

std::set<std::string> unique(const std::vector<std::string> &words) {
  return std::set<std::string>(words.begin(), words.end());
}

/// 双向比较：文档 ⊆ 编译器、编译器 ⊆ 文档。返回 false 并打印差异。
bool compareBidirectional(const char *label, int section,
                          const std::vector<std::string> &documented,
                          const std::vector<std::string> &implemented) {
  const std::set<std::string> doc = unique(documented);
  const std::set<std::string> impl = unique(implemented);
  bool ok = true;

  if (doc.size() != documented.size()) {
    std::printf("FAIL §%d（%s）：文档里有重复的词\n", section, label);
    ok = false;
  }
  if (impl.size() != implemented.size()) {
    std::printf("FAIL %s：编译器词表里有重复的词\n", label);
    ok = false;
  }
  for (const std::string &w : doc) {
    if (!impl.count(w)) {
      std::printf("FAIL §%d（%s）：文档有 `%s`，编译器词表没有\n", section, label,
                  w.c_str());
      ok = false;
    }
  }
  for (const std::string &w : impl) {
    if (!doc.count(w)) {
      std::printf("FAIL §%d（%s）：编译器有 `%s`，文档没写\n", section, label,
                  w.c_str());
      ok = false;
    }
  }
  if (ok) {
    std::printf("§%d %s：%zu 个词，双向一致\n", section, label, doc.size());
  }
  return ok;
}

void expect(bool condition, const std::string &message) {
  if (condition) return;
  std::printf("FAIL %s\n", message.c_str());
  ++failures;
}

}  // namespace

int main() {
  const fs::path repo = fs::current_path().parent_path();  // ctest 的 cwd 是 cpp/
  const fs::path docFile = repo / "specs" / "reserved-words.md";
  if (!fs::exists(docFile)) {
    std::printf("FAIL 找不到 specs/reserved-words.md\n");
    return 1;
  }

  const auto tables = parseWordTables(readFile(docFile));
  for (int section : {2, 3, 4, 5, 6}) {
    if (!tables.count(section) || tables.at(section).empty()) {
      std::printf("FAIL 文档 §%d 里一个逐词行都没解析到（表格形状变了？）\n", section);
      ++failures;
    }
  }
  if (failures) return 1;

  const std::vector<std::string> &keywords = thesis::keywordWords();
  const std::vector<std::string> &foreign = thesis::foreignAdviceWords();
  const std::vector<std::string> &reserved = thesis::reservedWords();

  if (!compareBidirectional("真关键字", 2, tables.at(2), keywords)) ++failures;
  if (!compareBidirectional("外来写法", 3, tables.at(3), foreign)) ++failures;
  if (!compareBidirectional("为将来保留", 4, tables.at(4), reserved)) ++failures;

  // §5 是内建类型名 + 能力名。它们**不是**关键字：文档把它们列出来正是为了说明
  // 「这些名字不占词法层」。这一节做双向断言，编译器一侧是
  // `builtinTypeNames()`（imports.cpp）与 `Ty::capabilityNames()`（ty.cpp）的并集。
  std::vector<std::string> compilerTypeNames = thesis::builtinTypeNames();
  for (const std::string &name : thesis::Ty::capabilityNames()) {
    if (std::find(compilerTypeNames.begin(), compilerTypeNames.end(), name) ==
        compilerTypeNames.end())
      compilerTypeNames.push_back(name);
  }
  if (!compareBidirectional("内建类型名与能力名", 5, tables.at(5), compilerTypeNames))
    ++failures;

  // §6 构造名（Some / None / Ok / Err）没有可导出的集合：它们和普通内建函数混在
  // `builtin()` 里。这里只断言「不是关键字」与措辞上的一致性，见下面的抽查。
  for (const std::string &w : tables.at(6)) {
    expect(thesis::wordClassOf(w) == thesis::WordClass::None,
           "§6 的 `" + w + "` 被当成了关键字（构造名应是普通标识符）");
  }
  std::printf("§5 内建类型名与能力名：%zu 个，双向一致；§6 构造名：%zu 个，都不是关键字\n",
              unique(tables.at(5)).size(), unique(tables.at(6)).size());

  // 抽查分派：集合对了不等于 isKeyword / isReservedWord / advice 分派对了。
  expect(thesis::isKeyword("fn"), "isKeyword(\"fn\") 应为 true");
  expect(thesis::wordClassOf("fn") == thesis::WordClass::Keyword,
         "wordClassOf(\"fn\") 应为 Keyword");
  expect(!thesis::isReservedWord("fn"), "isReservedWord(\"fn\") 应为 false");

  expect(thesis::isKeyword("extern"), "isKeyword(\"extern\") 应为 true（4.1 真关键字）");
  expect(thesis::wordClassOf("extern") == thesis::WordClass::Keyword,
         "wordClassOf(\"extern\") 应为 Keyword");
  expect(thesis::isKeyword("library"), "isKeyword(\"library\") 应为 true（4.1 真关键字）");
  expect(thesis::isKeyword("symbol"), "isKeyword(\"symbol\") 应为 true（4.1 真关键字）");
  expect(thesis::isKeyword("derive"), "isKeyword(\"derive\") 应为 true（6.4 真关键字）");
  expect(!thesis::isReservedWord("derive"),
         "isReservedWord(\"derive\") 应为 false（6.4 从保留词升格）");

  expect(thesis::isKeyword("if"), "isKeyword(\"if\") 应为 true");
  expect(thesis::wordClassOf("if") == thesis::WordClass::ForeignAdvice,
         "wordClassOf(\"if\") 应为 ForeignAdvice");
  expect(!thesis::isReservedWord("if"), "isReservedWord(\"if\") 应为 false");
  thesis::KeywordAdvice advice;
  expect(thesis::foreignKeywordAdvice("if", advice), "foreignKeywordAdvice(\"if\") 应为 true");
  expect(advice.message != nullptr && advice.hint != nullptr,
         "`if` 的 advice 必须同时有 message 与 hint");

  // 6.1：`spawn` 已从保留词升格为真关键字（`spawn 调用` 是表达式）。
  expect(thesis::isKeyword("spawn"), "isKeyword(\"spawn\") 应为 true");
  expect(!thesis::isReservedWord("spawn"), "isReservedWord(\"spawn\") 应为 false（6.1 升格为真关键字）");
  expect(thesis::wordClassOf("spawn") == thesis::WordClass::Keyword,
         "wordClassOf(\"spawn\") 应为 Keyword");
  expect(!thesis::foreignKeywordAdvice("spawn", advice),
         "foreignKeywordAdvice(\"spawn\") 应为 false（它是真关键字，不是外来写法）");

  expect(!thesis::isKeyword("Some"), "Some 不是关键字");
  expect(!thesis::isKeyword("None"), "None 不是关键字");
  expect(!thesis::isKeyword("Ok"), "Ok 不是关键字");
  expect(!thesis::isKeyword("Err"), "Err 不是关键字");
  expect(!thesis::isKeyword("Int"), "Int 不是关键字（内建类型名只是普通标识符）");
  expect(!thesis::isKeyword("Console"), "Console 不是关键字（能力名只是普通标识符）");
  expect(thesis::wordClassOf("not_a_word") == thesis::WordClass::None,
         "wordClassOf(未知名) 应为 None");

  if (failures) {
    std::printf("%d 处不一致：保留字表与 lexer.cpp 已经漂移\n", failures);
    return 1;
  }
  std::printf("保留字表：%zu 真关键字 + %zu 外来写法 + %zu 为将来保留，与文档逐词一致\n",
              keywords.size(), foreign.size(), reserved.size());
  return 0;
}
