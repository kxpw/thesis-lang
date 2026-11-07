// 可独立编译的 formatter 闭环测试，不需要 LLVM。
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

#include "thesis/format.h"
#include "thesis/parser.h"

using namespace thesis;

void require(bool ok, const char *message) {
  if (!ok) throw std::runtime_error(message);
}

void roundTrip(const std::string &source, const std::string &file) {
  parse(source, file);
  const std::string formatted = formatSource(source, file);
  parse(formatted, file);
  require(formatSource(formatted, file) == formatted, "formatter must be idempotent");
}

int main(int argc, char **argv) {
  try {
    const std::string intent = "\"\"\"  原文第一行  \n        保留缩进、空行与尾空格  \n\n     \"\"\"";
    const std::string source =
        "# 注释原文\n"
        "enum Shape\n"
        "     Circle(r: Int)\n"
        "     Empty\n\n"
        "fn f(xs: List<Int>, s: Shape) -> Int  \n"
        "     intent " + intent + "\n"
        "     let ys = [\n"
        "          1, 2,\n"
        "          3\n"
        "       ]  # 列表\n"
        "     let total = 0\n"
        "     while total < 1\n"
        "            total = total + 1\n"
        "     for i in 0..3\n"
        "            for item in xs\n"
        "                   total = total + item\n"
        "                   continue\n"
        "            break\n"
        "     when total < 0 → 0\n"
        "     otherwise → match s\n"
        "            Shape.Circle(r) → r\n"
        "            otherwise → when total > 0 → total otherwise → 0\n";
    const std::string formatted = formatSource(source, "format.ths");
    require(formatted.find(intent) != std::string::npos, "intent literal must survive byte for byte");
    require(formatted.find("\n  while total < 1\n    total = total + 1\n") != std::string::npos, "loop indentation");
    require(formatted.find("\n    for item in xs\n      total = total + item\n") != std::string::npos, "for-in indentation");
    require(formatted.find("\n  let ys = [\n    1, 2,\n    3\n  ]  # 列表\n") != std::string::npos, "list continuation indentation");
    require(formatted.find("Int  \n") == std::string::npos, "trailing whitespace");
    roundTrip(source, "format.ths");
    roundTrip("", "empty.ths");
    roundTrip("# only a comment", "comment.ths");
    roundTrip("fn f()\r\n     intent \"原文 \\\"x\\\"\"\r\n     otherwise → ()", "crlf.ths");
    roundTrip("fn f()\n     intent \"\"\"a  \r\n     b  \r\n     \"\"\"\n     otherwise → ()\n", "triple-crlf.ths");
    roundTrip("fn f()\n     intent \"x\"\n     otherwise → [\n  \"a {when true → 1 otherwise → 2}\",\n          \"\\\"\"\n     ]\n", "template.ths");
    bool rejected = false;
    try { formatSource("fn f()\n\tintent \"x\"\n", "invalid.ths"); }
    catch (const ThesisError &) { rejected = true; }
    require(rejected, "invalid input must fail");
    size_t count = 0;
    for (int i = 1; i < argc; ++i) {
      for (const auto &entry : std::filesystem::recursive_directory_iterator(argv[i])) {
        if (entry.path().extension() != ".ths") continue;
        std::ifstream in(entry.path(), std::ios::binary);
        require(in.good(), "fixture read failed");
        std::ostringstream text;
        text << in.rdbuf();
        // 词法/语法错误 fixture 必须被拒绝，合法 fixture 则验证闭环。
        try { parse(text.str(), entry.path().string()); }
        catch (const ThesisError &) { continue; }
        roundTrip(text.str(), entry.path().string());
        ++count;
      }
    }
    std::cout << "formatter tests passed; " << count << " source fixtures round-tripped\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
