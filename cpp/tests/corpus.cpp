// 工作包 5.1 ④：回归语料必须一直能编译。
//
// compatibility.md §6 的 T4 只有一句话：**旧代码还编不编得过**。这个测试就是它。
//   1. 语料来自 specs/regression-corpus/manifest.json（路径 + sha256）；
//   2. 每个 .ths 用 `thesis check` 编译，退出码必须是 0；
//   3. manifest 与磁盘必须一一对应：少一个、多一个、改一个字节都失败。
//
// 为什么单列一个测试而不是塞进 docs_blocks：语料是**冻结快照**，它的失败信息要说
// 「语料是冻结快照，不要改它」；和文档代码块混在一起会让这条信息被淹掉。
//
// 只编译，不执行：T4 明确「只保证还能编译」。example 的行为归 `thesis test`（T3）
// 与 `api-diff`（T1）。
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "thesis/package.h"    // sha256Hex
#include "thesis/toolchain.h"  // captureProcess

namespace fs = std::filesystem;
using thesis::ProcResult;
using thesis::captureProcess;

namespace {

int failures = 0;

struct Entry {
  std::string path;
  std::string sha256;
};

std::string readFile(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

bool isHex64(const std::string &s) {
  if (s.size() != 64) return false;
  for (char c : s) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

/// 读一个 JSON 字符串。manifest.json 由本仓库生成，只有路径与哈希两种值，
/// 没有需要转义的字符；这里仍然处理 `\\` 与 `\"`，免得将来手写一条路径就解析错。
bool readJsonString(const std::string &text, size_t &pos, std::string &out) {
  const size_t open = text.find('"', pos);
  if (open == std::string::npos) return false;
  out.clear();
  size_t i = open + 1;
  while (i < text.size()) {
    const char c = text[i++];
    if (c == '"') {
      pos = i;
      return true;
    }
    if (c == '\\' && i < text.size()) {
      const char esc = text[i++];
      out.push_back(esc == 'n' ? '\n' : esc == 't' ? '\t' : esc);
      continue;
    }
    out.push_back(c);
  }
  return false;
}

std::vector<Entry> parseManifest(const std::string &text) {
  std::vector<Entry> entries;
  const size_t filesKey = text.find("\"files\"");
  if (filesKey == std::string::npos) return entries;
  size_t pos = filesKey;
  while (true) {
    const size_t pathKey = text.find("\"path\"", pos);
    if (pathKey == std::string::npos) break;
    Entry e;
    size_t cursor = pathKey + 6;
    if (!readJsonString(text, cursor, e.path)) break;
    const size_t hashKey = text.find("\"sha256\"", cursor);
    if (hashKey == std::string::npos) break;
    cursor = hashKey + 8;
    if (!readJsonString(text, cursor, e.sha256)) break;
    entries.push_back(e);
    pos = cursor;
  }
  return entries;
}

std::vector<std::string> walkThs(const fs::path &root) {
  std::vector<std::string> out;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(root, ec);
       it != fs::recursive_directory_iterator(); ++it) {
    if (ec) break;
    if (!it->is_regular_file()) continue;
    if (it->path().extension() != ".ths") continue;
    out.push_back(fs::relative(it->path(), root, ec).generic_string());
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::string firstLines(const std::string &text, size_t maxLines) {
  std::string out;
  size_t start = 0;
  size_t lines = 0;
  while (start < text.size() && lines < maxLines) {
    const size_t nl = text.find('\n', start);
    const size_t end = nl == std::string::npos ? text.size() : nl;
    out += text.substr(start, end - start);
    out += '\n';
    ++lines;
    if (nl == std::string::npos) break;
    start = nl + 1;
  }
  return out;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::printf("用法: corpus_tests <thesis 可执行文件>\n");
    return 2;
  }
  const std::string exe = argv[1];
  const fs::path repo = fs::current_path().parent_path();  // ctest 的 cwd 是 cpp/
  const fs::path corpus = repo / "specs" / "regression-corpus";
  const fs::path files = corpus / "files";
  const fs::path manifestFile = corpus / "manifest.json";

  if (!fs::exists(manifestFile) || !fs::exists(files)) {
    std::printf("FAIL 找不到 %s 或 %s\n", manifestFile.string().c_str(),
                files.string().c_str());
    return 1;
  }

  const std::string manifestText = readFile(manifestFile);
  const std::vector<Entry> entries = parseManifest(manifestText);
  if (entries.empty()) {
    std::printf("FAIL manifest.json 里一个文件都没解析到——测试会变成空转\n");
    return 1;
  }

  // 一一对应：manifest 里的每个文件都在磁盘上，磁盘上的每个 .ths 都在 manifest 里。
  // manifest 的路径相对 corpus 根（以 `files/` 开头），walk 的路径相对 files/。
  std::vector<std::string> onDisk = walkThs(files);
  for (std::string &p : onDisk) p = "files/" + p;
  std::sort(onDisk.begin(), onDisk.end());
  std::vector<std::string> declared;
  for (const Entry &e : entries) declared.push_back(e.path);
  std::sort(declared.begin(), declared.end());

  if (declared != onDisk) {
    ++failures;
    std::printf("FAIL 语料清单与磁盘不一致（%zu 条清单 / %zu 个文件）\n",
                declared.size(), onDisk.size());
    for (const std::string &p : declared) {
      if (!std::binary_search(onDisk.begin(), onDisk.end(), p))
        std::printf("  清单有、磁盘没有: %s\n", p.c_str());
    }
    for (const std::string &p : onDisk) {
      if (!std::binary_search(declared.begin(), declared.end(), p))
        std::printf("  磁盘有、清单没有: %s（新增语料要同时写进 manifest.json）\n", p.c_str());
    }
  }

  size_t checked = 0;
  for (const Entry &e : entries) {
    const fs::path file = corpus / e.path;
    if (!fs::exists(file)) {
      ++failures;
      std::printf("FAIL 清单里的文件不存在: %s\n", e.path.c_str());
      continue;
    }
    if (!isHex64(e.sha256)) {
      ++failures;
      std::printf("FAIL manifest 里的 sha256 不是 64 位小写十六进制: %s\n", e.path.c_str());
      continue;
    }

    const std::string bytes = readFile(file);
    const std::string actual = thesis::sha256Hex(bytes);
    if (actual != e.sha256) {
      ++failures;
      std::printf("FAIL %s 的 sha256 变了\n  清单: %s\n  磁盘: %s\n"
                  "  语料是冻结快照，不要改它。要加新代码，复制进 files/ 并在 manifest.json 追加一项。\n",
                  e.path.c_str(), e.sha256.c_str(), actual.c_str());
      continue;
    }

    const ProcResult r = captureProcess(exe, {"check", fs::absolute(file).string()});
    if (r.code != 0) {
      ++failures;
      std::printf("FAIL %s 编译不过（退出码 %lld）\n%s", e.path.c_str(),
                  static_cast<long long>(r.code), firstLines(r.stderrText, 8).c_str());
      continue;
    }
    ++checked;
  }

  if (failures) {
    std::printf("\n%d 个问题；回归语料是 compatibility.md T4 的守卫，红了先判是不是 B1 破坏\n",
                failures);
    return 1;
  }
  std::printf("回归语料：%zu 个 .ths 全部通过 check，sha256 与 manifest 一致\n", checked);
  return 0;
}
