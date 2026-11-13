// ROADMAP 1.13 标准①：把仓库文档里的每一个 ```thesis 代码块抽出来跑 `thesis check`。
//
// 两条硬约束（都是实测出来的坑）：
//   - 必须用 `git ls-files '*.md'`（或等价的白名单），不能扫整个文件系统：
//     被 gitignore 的 specs/archive/evidence-* 里有 8 个旧代码块，CI 上根本不存在。
//   - `thesis check` 对非 `.ths` 文件和空目录都返回 0。所以这里逐块抽出真实 `.ths`，
//     逐块断言退出码 0，并断言抽出的块数（防止路径/扩展名写错让测试变成空转）。
//
// 退出码只看 check；警告不算失败（examples/ 里本来就有若干「没有 example」的提示）。
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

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

void walkDocs(const fs::path &dir, std::vector<fs::path> &out) {
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(dir, ec);
       it != fs::recursive_directory_iterator(); ++it) {
    if (ec) break;
    const fs::path p = it->path();
    const std::string name = p.filename().string();
    if (it->is_directory()) {
      if (name == ".git" || name == "node_modules" || name == ".llvm" || name == "build" ||
          name == "archive")
        it.disable_recursion_pending();
      continue;
    }
    if (p.extension() == ".md") out.push_back(p);
  }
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
  walkDocs(repo, docs);
  // 被 gitignore 的历史证据不参与：它们不在 CI 检出里，也不该被当作现行文档。
  std::vector<Block> collected;
  for (const fs::path &doc : docs) {
    if (doc.string().find("specs/archive") != std::string::npos) continue;
    if (doc.string().find("node_modules") != std::string::npos) continue;
    collectBlocks(doc, collected);
  }

  const fs::path scratch = fs::temp_directory_path() / "thesis-docs-blocks";
  std::error_code ec;
  fs::remove_all(scratch, ec);
  fs::create_directories(scratch, ec);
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

  if (failures) {
    std::printf("%d/%d 个 ```thesis 块未通过 check\n", failures, blocks);
    return 1;
  }
  // 防止「一个都没扫到」被当成通过。
  if (blocks < 30) {
    std::printf("只抽出 %d 个 ```thesis 块，扫描器可能失效了\n", blocks);
    return 1;
  }
  std::printf("文档代码块：%d 个 ```thesis 块全部通过 check\n", blocks);
  return 0;
}