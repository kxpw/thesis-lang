#include "thesis/package.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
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

std::string unquote(std::string s) {
  s = trim(std::move(s));
  if (s.size() >= 2 && s.front() == '"' && s.back() == '"') return s.substr(1, s.size() - 2);
  return {};
}

Manifest readManifest(const fs::path &file) {
  Manifest m;
  m.root = file.parent_path();
  m.entry = m.root / "src/main.ths";
  std::ifstream in(file);
  if (!in) throw ThesisError("读不了 manifest: " + file.string());
  std::string line, section;
  while (std::getline(in, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#') continue;
    if (line.front() == '[' && line.back() == ']') { section = line.substr(1, line.size() - 2); continue; }
    const size_t eq = line.find('=');
    if (eq == std::string::npos) throw ThesisError("manifest 需要 name = value: " + line);
    const std::string key = trim(line.substr(0, eq));
    const std::string value = unquote(line.substr(eq + 1));
    if (value.empty()) throw ThesisError("manifest 的值必须是双引号字符串: " + key);
    if (section == "package" && key == "entry") m.entry = m.root / value;
    else if (section == "package" && key == "name") continue;
    else if (section == "dependencies") {
      if (key.empty() || key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
        throw ThesisError("manifest 的依赖名无效: " + key);
      m.deps[key] = m.root / value;
    } else {
      throw ThesisError("manifest 不支持的键或段: " + key);
    }
  }
  return m;
}

fs::path realPath(const fs::path &p) {
  std::error_code ec;
  fs::path result = fs::weakly_canonical(p, ec);
  if (ec) throw ThesisError("无法解析路径 " + p.string() + ": " + ec.message());
  return result;
}

void visit(const fs::path &manifestFile, std::vector<fs::path> &order,
           std::vector<fs::path> &stack, std::set<fs::path> &done) {
  const fs::path key = realPath(manifestFile);
  if (std::find(stack.begin(), stack.end(), key) != stack.end()) {
    throw ThesisError("包依赖循环: " + key.string());
  }
  if (done.count(key)) return;
  Manifest m = readManifest(key);
  const fs::path root = realPath(m.root);
  const fs::path entry = realPath(m.entry);
  const fs::path relative = entry.lexically_relative(root);
  if (relative.empty() || relative.begin()->string() == "..")
    throw ThesisError("包入口越界: " + m.entry.string());
  if (!fs::is_regular_file(entry)) throw ThesisError("包入口不存在: " + entry.string());
  stack.push_back(key);
  for (const auto &dep : m.deps) {
    const fs::path depRoot = realPath(dep.second);
    const fs::path depManifest = depRoot / "thesis.toml";
    if (!fs::is_directory(depRoot) || !fs::is_regular_file(depManifest))
      throw ThesisError("依赖不是本地包: " + dep.first);
    visit(depManifest, order, stack, done);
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
  if (manifest.filename() != "thesis.toml") throw ThesisError("不是 .ths 文件或 thesis.toml: " + target.string());
  std::vector<fs::path> order, stack;
  std::set<fs::path> done;
  visit(manifest, order, stack, done);
  const fs::path root = realPath(manifest.parent_path());
  return {root, order.back(), std::move(order)};
}
}  // namespace thesis
