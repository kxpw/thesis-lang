// ROADMAP 1.13 标准③：文档里出现的每个诊断码都必须在码表里。
//
// 只扫**现行**文档（LANGUAGE.md、README、cpp/README、cpp/FORMATTER.md、cpp/docs/*.md）。
// 历史文档（ROADMAP 的状态列、specs/verifications/PHASE-*、设计稿）会**叙述**已删除的
// 码（例如 1.11 删掉 T0453/T0454），把它们也扫进来只会逼着记录说谎。
#include <cstdio>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include "thesis/codes.h"

namespace fs = std::filesystem;
using namespace thesis;

namespace {

int failures = 0;
int mentions = 0;
int files = 0;

std::string readFile(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void scan(const fs::path &file) {
  ++files;
  const std::string text = readFile(file);
  for (size_t i = 0; i + 5 <= text.size(); ++i) {
    if (text[i] != 'T' || text[i + 1] != '0') continue;
    if (!std::isdigit(static_cast<unsigned char>(text[i + 2])) ||
        !std::isdigit(static_cast<unsigned char>(text[i + 3])) ||
        !std::isdigit(static_cast<unsigned char>(text[i + 4])))
      continue;
    const std::string id = text.substr(i, 5);
    ++mentions;
    if (codeFromId(id) == DiagCode::None) {
      ++failures;
      std::printf("FAIL %s: 文档提到了码表里没有的 %s\n", file.string().c_str(), id.c_str());
    }
  }
}

}  // namespace

int main() {
  const fs::path repo = fs::current_path().parent_path();  // ctest cwd = cpp/
  for (const char *name : {"../LANGUAGE.md", "../README.md", "README.md", "FORMATTER.md"}) {
    const fs::path p = fs::current_path() / name;
    if (fs::exists(p)) scan(p);
  }
  std::error_code ec;
  for (const auto &entry : fs::directory_iterator("docs", ec)) {
    if (entry.is_regular_file() && entry.path().extension() == ".md") scan(entry.path());
  }
  (void)repo;

  // 防止扫描器失效：现行文档里本来就有几十处诊断码。
  if (files < 8 || mentions < 30) {
    std::printf("只扫到 %d 个文件 / %d 处诊断码，扫描器可能失效了\n", files, mentions);
    return 1;
  }
  if (failures) {
    std::printf("%d 处文档诊断码不在码表里\n", failures);
    return 1;
  }
  std::printf("文档诊断码：%d 个文件、%d 处引用，全部在码表里\n", files, mentions);
  return 0;
}