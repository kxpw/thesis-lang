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
struct Manifest { fs::path root, entry; std::map<std::string, fs::path> deps; };

std::string trim(std::string s) {
  const size_t b = s.find_first_not_of(" \t\r");
  return b == std::string::npos ? std::string() : s.substr(b, s.find_last_not_of(" \t\r") - b + 1);
}

fs::path canonical(const fs::path &p) {
  std::error_code ec;
  fs::path result = fs::weakly_canonical(p, ec);
  if (ec) throw ThesisError("无法解析路径 " + p.generic_string() + ": " + ec.message());
  return result;
}

std::string stringValue(const std::string &raw) {
  if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"' || raw.find('\\') != std::string::npos)
    return {};
  return raw.substr(1, raw.size() - 2);
}

Manifest readManifest(const fs::path &file) {
  Manifest m;
  m.root = file.parent_path();
  m.entry = m.root / "src/main.ths";
  std::ifstream in(file);
  if (!in) throw ThesisError("读不了 manifest: " + file.generic_string());
  std::string line, section;
  std::set<std::string> keys, sections;
  while (std::getline(in, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#') continue;
    if (line.front() == '[' && line.back() == ']') {
      section = line.substr(1, line.size() - 2);
      if ((section != "package" && section != "dependencies") || !sections.insert(section).second)
        throw ThesisError("manifest 段未知或重复: " + section);
      continue;
    }
    const size_t eq = line.find('=');
    if (eq == std::string::npos || line.find('=', eq + 1) != std::string::npos)
      throw ThesisError("manifest 语法无效: " + line);
    const std::string key = trim(line.substr(0, eq));
    const std::string value = stringValue(trim(line.substr(eq + 1)));
    if (value.empty()) throw ThesisError("manifest 字段必须是非空字符串: " + key);
    if (!keys.insert(section + "." + key).second) throw ThesisError("manifest 字段重复: " + key);
    if (section == "package" && (key == "name" || key == "entry")) {
      if (key == "entry") m.entry = m.root / value;
      continue;
    }
    if (section == "dependencies" && !key.empty() &&
        key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos) {
      m.deps.emplace(key, m.root / value);
      continue;
    }
    throw ThesisError("manifest 未知字段或字段类型错误: " + key);
  }
  return m;
}

void visit(const fs::path &file, std::vector<fs::path> &order,
           std::vector<fs::path> &stack, std::set<fs::path> &done) {
  const fs::path key = canonical(file);
  if (std::find(stack.begin(), stack.end(), key) != stack.end())
    throw ThesisError("包依赖循环: " + key.generic_string());
  if (done.count(key)) return;
  const Manifest m = readManifest(key);
  const fs::path root = canonical(m.root);
  const fs::path entry = canonical(m.entry);
  const fs::path relative = entry.lexically_relative(root);
  if (relative.empty() || relative.begin()->string() == "..")
    throw ThesisError("包入口越界: " + m.entry.generic_string());
  if (!fs::is_regular_file(entry)) throw ThesisError("包入口不存在: " + entry.generic_string());
  stack.push_back(key);
  for (const auto &dep : m.deps) {
    const fs::path depRoot = canonical(dep.second);
    if (!fs::is_directory(depRoot)) throw ThesisError("依赖路径不存在: " + dep.first);
    const fs::path depManifest = depRoot / "thesis.toml";
    if (!fs::is_regular_file(depManifest)) throw ThesisError("依赖不是本地包: " + dep.first);
    visit(depManifest, order, stack, done);
  }
  stack.pop_back();
  done.insert(key);
  order.push_back(entry);
}
}  // namespace

PackageGraph resolvePackage(const fs::path &target) {
  std::error_code ec;
  if (fs::is_regular_file(target, ec) && target.extension() == ".ths") {
    const fs::path file = canonical(target);
    return {file.parent_path(), file, {file}};
  }
  fs::path manifest = target;
  if (fs::is_directory(target, ec)) manifest /= "thesis.toml";
  if (manifest.filename() != "thesis.toml")
    throw ThesisError("不是 .ths 文件或 thesis.toml: " + target.generic_string());
  std::vector<fs::path> order, stack;
  std::set<fs::path> done;
  visit(manifest, order, stack, done);
  return {canonical(manifest.parent_path()), order.back(), std::move(order)};
}
}  // namespace thesis
