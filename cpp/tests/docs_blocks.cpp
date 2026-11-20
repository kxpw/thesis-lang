// ROADMAP 1.13 标准①：把仓库文档里的每一个 ```thesis 代码块抽出来跑 `thesis check`。
//
// 两条硬约束（都是实测出来的坑）：
//   - 必须用 `git ls-files '*.md'`（或等价的白名单），不能扫整个文件系统：
//     被 gitignore 的 specs/archive/evidence-* 里有 8 个旧代码块，CI 上根本不存在。
//   - `thesis check` 对非 `.ths` 文件和空目录都返回 0。所以这里逐块抽出真实 `.ths`，
//     逐块断言退出码 0，并断言抽出的块数（防止路径/扩展名写错让测试变成空转）。
//
// 退出码只看 check；警告不算失败（examples/ 里本来就有若干「没有 example」的提示）。
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "thesis/toolchain.h"
#include "thesis/utf8.h"

namespace fs = std::filesystem;
using thesis::ProcResult;
using thesis::captureProcess;

namespace {

int failures = 0;
int blocks = 0;

struct Block {
  std::string file;
  size_t line = 0;
  std::string text;
};

std::string readFile(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void collectBlocks(const fs::path &file, std::vector<Block> &out) {
  const std::string text = readFile(file);
  std::vector<std::string> lines;
  size_t row = 0;
  while (row <= text.size()) {
    const size_t nl = text.find('\n', row);
    const size_t end = nl == std::string::npos ? text.size() : nl;
    std::string line = text.substr(row, end - row);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(line);
    if (nl == std::string::npos) break;
    row = nl + 1;
  }
  bool inThesis = false;
  std::string body;
  size_t start = 0;
  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string &line = lines[i];
    if (!inThesis) {
      // 只认顶格围栏；info string 必须正好是 thesis（thesis-sketch 不检查）。
      if (line.rfind("```thesis", 0) == 0) {
        const std::string info = line.substr(9);
        if (info.find_first_not_of(" \t") == std::string::npos) {
          inThesis = true;
          body.clear();
          start = i + 2;  // 1-based line of the first body line
        }
      }
    } else if (line.rfind("```", 0) == 0 && line.find_first_not_of("` \t") == std::string::npos) {
      inThesis = false;
      out.push_back(Block{file.string(), start, body});
    } else {
      body += line;
      body += '\n';
    }
  }
  if (inThesis) {
    ++failures;
    std::printf("FAIL 未闭合的 ```thesis 代码块: %s:%zu\n", file.string().c_str(), start);
  }
}

// 工作包 3.2 的测试标准①：docs/AGENT-ONE-PAGER.md 不超过 4000 个词元。
//
// 这里没有现成的分词器，所以把近似定义写死：
//   - 连续的 ASCII 字母 / 数字 / 下划线算一个词元；
//   - 每个宽字符（CJK 统一表意及其扩展、兼容表意、假名、谚文）单独算一个词元；
//   - 空白、ASCII 标点和其余非 ASCII 字符只是分隔符，不计数。
// 近似只在边界上出错：中文标点被当成分隔符只会让计数偏少，所以阈值 4000 仍然成立，
// 而代码里的标识符按「一段连写」计，比按字符切更接近真实的词元数。
bool isWideToken(uint32_t cp) {
  return (cp >= 0x3400 && cp <= 0x4DBF) ||   // CJK 扩展 A
         (cp >= 0x4E00 && cp <= 0x9FFF) ||   // CJK 统一表意
         (cp >= 0xF900 && cp <= 0xFAFF) ||   // CJK 兼容表意
         (cp >= 0x3040 && cp <= 0x30FF) ||   // 平假名 / 片假名
         (cp >= 0xAC00 && cp <= 0xD7A3) ||   // 谚文
         (cp >= 0x20000 && cp <= 0x2FA1F);   // CJK 扩展 B 起
}

size_t approximateTokens(const std::string &text) {
  size_t tokens = 0;
  bool inWord = false;
  for (uint32_t cp : thesis::decode(text)) {
    if (cp < 0x80) {
      const bool word = (cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') ||
                        (cp >= 'A' && cp <= 'Z') || cp == '_';
      if (word && !inWord) ++tokens;
      inWord = word;
    } else {
      inWord = false;
      if (isWideToken(cp)) ++tokens;
    }
  }
  return tokens;
}

// 找不到文件也判失败：否则这个上限会被一次改名悄悄绕过。
bool checkOnePagerTokens(const fs::path &repo, size_t limit) {
  const fs::path file = repo / "docs" / "AGENT-ONE-PAGER.md";
  if (!fs::exists(file)) {
    std::printf("FAIL 找不到 docs/AGENT-ONE-PAGER.md（工作包 3.2 的一页说明）\n");
    return false;
  }
  const size_t tokens = approximateTokens(readFile(file));
  if (tokens > limit) {
    std::printf("FAIL docs/AGENT-ONE-PAGER.md 约 %zu 个词元，超过上限 %zu\n", tokens, limit);
    return false;
  }
  std::printf("一页说明：约 %zu 个词元（上限 %zu）\n", tokens, limit);
  return true;
}

bool trackedDocs(const fs::path &repo, std::vector<fs::path> &out) {
  const ProcResult result = captureProcess(
      "git", {"-C", repo.string(), "ls-files", "-z", "--", "*.md"});
  if (result.code != 0) {
    std::printf("FAIL cannot enumerate tracked documentation\n%s\n",
                result.stderrText.c_str());
    return false;
  }
  size_t start = 0;
  while (start < result.stdoutText.size()) {
    const size_t end = result.stdoutText.find('\0', start);
    if (end == std::string::npos) return false;
    const fs::path path = repo / fs::u8path(result.stdoutText.substr(start, end - start));
    if (fs::is_regular_file(path)) out.push_back(path);
    start = end + 1;
  }
  return true;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::printf("用法: docs_block_tests <thesis 可执行文件>\n");
    return 2;
  }
  const std::string exe = argv[1];
  const fs::path repo = fs::current_path().parent_path();  // ctest 的 cwd 是 cpp/

  std::vector<fs::path> docs;
  if (!trackedDocs(repo, docs)) return 1;
  // 被 gitignore 的历史证据不参与：它们不在 CI 检出里，也不该被当作现行文档。
  std::vector<Block> collected;
  for (const fs::path &doc : docs) {
    if (doc.string().find("specs/archive") != std::string::npos) continue;
    if (doc.string().find("node_modules") != std::string::npos) continue;
    collectBlocks(doc, collected);
  }

  const fs::path scratch = fs::temp_directory_path() /
      ("thesis-docs-blocks-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  if (!fs::create_directory(scratch, ec)) {
    std::printf("FAIL cannot create isolated documentation scratch directory: %s\n",
                ec.message().c_str());
    return 1;
  }
  // LANGUAGE.md / README.md 的 import 块要能找到同目录的 lib/math.ths。
  const fs::path lib = scratch / "lib";
  fs::create_directories(lib, ec);
  const fs::path math = repo / "examples" / "lib" / "math.ths";
  if (fs::exists(math)) fs::copy_file(math, lib / "math.ths", fs::copy_options::overwrite_existing, ec);

  for (size_t i = 0; i < collected.size(); ++i) {
    const Block &b = collected[i];
    const fs::path file = scratch / ("block" + std::to_string(i) + ".ths");
    {
      std::ofstream out(file, std::ios::binary);
      out << b.text;
    }
    ++blocks;
    const ProcResult r = captureProcess(exe, {"check", file.string()});
    if (r.code != 0) {
      ++failures;
      const fs::path rel = fs::relative(b.file, repo, ec);
      std::printf("FAIL %s:%zu （第 %zu 个块）\n%s\n", rel.string().c_str(), b.line, i, r.stderrText.c_str());
    }
  }

  fs::remove_all(scratch, ec);

  // 一页说明的词元上限独立成一条：失败信息不会被上面的块计数混淆。
  // 它的代码块由 trackedDocs 扫到，这里只负责数词元。
  const bool onePagerOk = checkOnePagerTokens(repo, 4000);

  if (failures) {
    std::printf("%d/%d 个 ```thesis 块未通过 check\n", failures, blocks);
    return 1;
  }
  if (!onePagerOk) return 1;
  // 防止「一个都没扫到」被当成通过。
  if (blocks < 30) {
    std::printf("只抽出 %d 个 ```thesis 块，扫描器可能失效了\n", blocks);
    return 1;
  }
  std::printf("文档代码块：%d 个 ```thesis 块全部通过 check\n", blocks);
  return 0;
}
