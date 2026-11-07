#include "thesis/package.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <string>

#include "thesis/error.h"

namespace thesis {
namespace fs = std::filesystem;
namespace {
struct Manifest { fs::path root; fs::path entry; std::map<std::string, fs::path> deps; };

std::string trim(std::string s) {
  const size_t b = s.find_first_not_of(" \t\r");
  if (b == std::string::npos) return {};
  const size_t e = s.find_last_not_of(" \t\r");
  return s.substr(b, e - b + 1);
}

bool identifier(const std::string &s) {
  return !s.empty() && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
}

fs::path realPath(const fs::path &p) {
  std::error_code ec;
  fs::path result = fs::canonical(p, ec);
  if (ec) throw ThesisError("无法解析路径 " + p.string() + ": " + ec.message());
  return result;
}

bool contained(const fs::path &path, const fs::path &root) {
  const fs::path relative = path.lexically_relative(root);
  return !relative.empty() && relative.begin()->string() != ".." && !relative.has_root_path();
}

Manifest readManifest(const fs::path &file) {
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  if (ec || size > 65536) throw ThesisError("manifest 不可读或超过 64 KiB: " + file.string());
  Manifest m{file.parent_path(), file.parent_path() / "src/main.ths", {}};
  std::ifstream in(file);
  if (!in) throw ThesisError("读不了 manifest: " + file.string());
  std::set<std::string> sections, keys;
  std::string line, section;
  while (std::getline(in, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#') continue;
    if (line.front() == '[') {
      if (line.back() != ']') throw ThesisError("manifest 段格式无效: " + line);
      section = line.substr(1, line.size() - 2);
      if ((section != "package" && section != "dependencies") || !sections.insert(section).second)
        throw ThesisError("manifest 不支持或重复的段: " + section);
      continue;
    }
    const size_t eq = line.find('=');
    if (eq == std::string::npos) throw ThesisError("manifest 需要 name = value: " + line);
    const std::string key = trim(line.substr(0, eq));
    const std::string quoted = trim(line.substr(eq + 1));
    if (quoted.size() < 3 || quoted.front() != char(34) || quoted.back() != char(34) ||
        quoted.find(char(34), 1) != quoted.size() - 1 || quoted.find(char(92)) != std::string::npos ||
        quoted.find(char(0)) != std::string::npos)
      throw ThesisError("manifest 的值必须是非空双引号字符串（路径使用 /）: " + key);
    if (!identifier(key) || !keys.insert(section + "." + key).second)
      throw ThesisError("manifest 的键无效或重复: " + key);
    const std::string value = quoted.substr(1, quoted.size() - 2);
    if (section == "package" && key == "name") {
      if (!identifier(value)) throw ThesisError("manifest 的包名无效: " + value);
      continue;
    }
    const fs::path path(value);
    if (path.has_root_path() || value.find(':') != std::string::npos)
      throw ThesisError("manifest 路径必须是相对路径: " + key);
    if (section == "package" && key == "entry") m.entry = m.root / path;
    else if (section == "dependencies") m.deps.emplace(key, m.root / path);
    else throw ThesisError("manifest 不支持的键或段: " + key);
  }
  if (in.bad()) throw ThesisError("读不了 manifest: " + file.string());
  return m;
}

void visit(const fs::path &manifestFile, const fs::path &workspace, std::vector<fs::path> &order,
           std::vector<fs::path> &stack, std::set<fs::path> &done) {
  const fs::path key = realPath(manifestFile);
  if (!contained(key, workspace)) throw ThesisError("包依赖越界: " + key.string());
  if (std::find(stack.begin(), stack.end(), key) != stack.end())
    throw ThesisError("包依赖循环: " + key.string());
  if (done.count(key)) return;
  if (stack.size() >= 64 || done.size() + stack.size() >= 256)
    throw ThesisError("包依赖超过限制（深度 64，包数 256）");
  const Manifest m = readManifest(key);
  const fs::path entry = realPath(m.entry);
  if (!contained(entry, m.root)) throw ThesisError("包入口越界: " + m.entry.string());
  if (entry.extension() != ".ths" || !fs::is_regular_file(entry))
    throw ThesisError("包入口不是 .ths 文件: " + entry.string());
  stack.push_back(key);
  for (const auto &dep : m.deps) {
    const fs::path root = realPath(dep.second);
    if (!contained(root, workspace)) throw ThesisError("包依赖越界: " + dep.first);
    const fs::path manifest = root / "thesis.toml";
    if (!fs::is_directory(root) || !fs::is_regular_file(manifest))
      throw ThesisError("依赖不是本地包: " + dep.first);
    visit(manifest, workspace, order, stack, done);
  }
  stack.pop_back();
  done.insert(key);
  order.push_back(entry);
}
}  // namespace

PackageGraph resolvePackage(const fs::path &target) {
  std::error_code ec;
  if (fs::is_regular_file(target, ec) && target.extension() == ".ths")
    return {target.parent_path(), target, {target}};
  fs::path manifest = target;
  if (fs::is_directory(target, ec)) manifest /= "thesis.toml";
  if (manifest.filename() != "thesis.toml")
    throw ThesisError("不是 .ths 文件或 thesis.toml: " + target.string());
  manifest = realPath(manifest);
  const fs::path root = manifest.parent_path();
  std::vector<fs::path> order, stack;
  std::set<fs::path> done;
  // ponytail: workspace is the top-level package's parent; add an explicit workspace manifest if wider roots are needed.
  visit(manifest, root.parent_path(), order, stack, done);
  return {root, order.back(), std::move(order)};
}
}  // namespace thesis
