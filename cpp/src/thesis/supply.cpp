#include "thesis/supply.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "thesis/codes.h"
#include "thesis/error.h"
#include "thesis/package.h"
#include "thesis/ty.h"

namespace thesis {
namespace fs = std::filesystem;
namespace {

fs::path normalized(const fs::path &path) {
  std::error_code ec;
  fs::path result = fs::weakly_canonical(path, ec);
  if (ec) {
    ec.clear();
    result = fs::absolute(path, ec);
  }
  if (ec) return path.lexically_normal();
  return result.lexically_normal();
}

bool contained(const fs::path &path, const fs::path &root) {
  const fs::path relative = path.lexically_relative(root);
  return !relative.empty() && relative.begin()->string() != ".." && !relative.has_root_path();
}

std::string locationOf(const fs::path &rootPath, const fs::path &projectRoot) {
  std::error_code ec;
  const fs::path relative = fs::relative(rootPath, projectRoot, ec);
  if (ec || relative.empty()) return rootPath.generic_string();
  return relative.generic_string();
}

fs::path gitCachePath(const fs::path &cacheRoot, const Dependency &dep) {
  const std::string hex = stripHashPrefix(dep.hash);
  if (hex.empty())
    throw ThesisError("git 依赖的哈希格式不对: " + dep.hash).withCode(DiagCode::LockFileInvalid);
  return cacheRoot / ".thesis" / "packages" / hex;
}

/// 深度优先遍历。`workspace` 是 path 依赖的越界边界：
///   * 根包与 path 依赖：根包的父目录（和 `resolvePackage` 一致）；
///   * git 缓存包：那个缓存目录自己（缓存里的 path 依赖不能跑出这份字节）。
struct Scanner {
  fs::path projectRoot;
  fs::path cacheRoot;
  std::vector<AuditNode> nodes;
  std::vector<fs::path> stack;
  std::map<std::string, size_t> seen;

  void visit(const fs::path &manifestFile, const std::string &key, const std::string &source,
             bool direct, const std::string &rev, const std::string &hash,
             const fs::path &workspace) {
    const fs::path identity = normalized(manifestFile);
    if (std::find(stack.begin(), stack.end(), identity) != stack.end())
      throw ThesisError("包依赖循环: " + identity.string());
    if (stack.size() >= 64 || nodes.size() >= 256)
      throw ThesisError("包依赖超过限制（深度 64，包数 256）");
    const auto found = seen.find(identity.generic_string());
    if (found != seen.end()) {
      // 同一份字节被两条路径要求：只留一个节点；直接依赖压过传递依赖。
      if (direct) nodes[found->second].direct = true;
      return;
    }

    std::error_code ec;
    if (!fs::is_regular_file(manifestFile, ec))
      throw ThesisError("依赖 " + (key.empty() ? std::string("根包") : key) + " 的 thesis.toml 不存在: " +
                        manifestFile.string())
          .withHint("检查 thesis.toml 里的 path；git 依赖先跑一次 thesis fetch");

    const Manifest manifest = parseManifest(manifestFile);
    const fs::path rootPath = manifestFile.parent_path();
    if (!fs::is_regular_file(manifest.entry, ec) || manifest.entry.extension() != ".ths")
      throw ThesisError("包入口不是 .ths 文件: " + manifest.entry.string())
          .withFile(manifestFile.string())
          .withHint("检查 [package] entry；缺省是 src/main.ths");

    AuditNode node;
    node.key = key;
    node.name = manifest.name;
    node.edition = manifest.edition;
    node.source = source;
    node.isRoot = key.empty() && source == "root";
    node.direct = direct;
    node.rootPath = rootPath;
    node.entry = manifest.entry;
    node.location = locationOf(rootPath, projectRoot);
    node.rev = rev;
    node.hash = hash;
    const size_t index = nodes.size();
    nodes.push_back(node);
    seen.emplace(identity.generic_string(), index);

    stack.push_back(identity);
    for (const auto &pair : manifest.deps) {
      const std::string &depKey = pair.first;
      const Dependency &dep = pair.second;
      if (dep.source == DependencySource::Path) {
        const fs::path depRoot = normalized(rootPath / fs::path(dep.path));
        if (!contained(depRoot, workspace))
          throw ThesisError("包依赖越界: " + depKey + " → " + depRoot.string())
              .withHint("path 依赖必须留在工作区里（根包的父目录，或 git 缓存包自己）");
        visit(depRoot / "thesis.toml", depKey, "path", node.isRoot, "", "", workspace);
        continue;
      }
      const fs::path depRoot = gitCachePath(cacheRoot, dep);
      std::error_code inner;
      if (!fs::is_directory(depRoot, inner))
        throw ThesisError("依赖 " + depKey + " 的源码不在缓存里: " + depRoot.string())
            .withCode(DiagCode::OfflineCacheMiss)
            .withFile(depRoot.generic_string())
            .withHint("thesis audit 只读磁盘上已有的源码；先跑一次 thesis fetch");
      visit(depRoot / "thesis.toml", depKey, "git", node.isRoot, dep.rev, dep.hash, depRoot);
    }
    stack.pop_back();
  }
};

}  // namespace

/* ---------- 公开签名 ---------- */

std::string typeRefText(const TypeRef &t) {
  std::string out = t.name;
  if (!t.args.empty()) {
    out += "<";
    for (size_t i = 0; i < t.args.size(); ++i) {
      if (i) out += ", ";
      out += typeRefText(t.args[i]);
    }
    out += ">";
  }
  if (!t.ret.empty()) {
    out += " -> ";
    for (size_t i = 0; i < t.ret.size(); ++i) {
      if (i) out += ", ";
      out += typeRefText(t.ret[i]);
    }
  }
  return out;
}

std::string functionSignature(const FnDecl &fn, bool isPublic) {
  std::string out = isPublic ? "pub fn " : "fn ";
  out += fn.name;
  if (!fn.typeParams.empty()) {
    out += "<";
    for (size_t i = 0; i < fn.typeParams.size(); ++i) {
      if (i) out += ", ";
      out += fn.typeParams[i].name;
      for (size_t k = 0; k < fn.typeParams[i].constraints.size(); ++k) {
        out += (k == 0 ? ": " : " + ");
        out += typeRefText(fn.typeParams[i].constraints[k]);
      }
    }
    out += ">";
  }
  out += "(";
  for (size_t i = 0; i < fn.params.size(); ++i) {
    if (i) out += ", ";
    out += fn.params[i].name + ": " + typeRefText(fn.params[i].ty);
    if (fn.params[i].hasDefault) out += " = …";
  }
  out += ")";
  if (fn.hasRet) out += " -> " + typeRefText(fn.ret);
  return out;
}

bool hasAnyPublic(const Program &program) {
  for (const Decl &d : program.decls) {
    if (d.isPublic && (d.kind == Decl::Fn || d.kind == Decl::Enum || d.kind == Decl::Const)) return true;
  }
  return false;
}

/* ---------- 能力集合 ---------- */

bool CapabilitySet::has(const std::string &capability) const {
  return std::any_of(uses.begin(), uses.end(),
                     [&](const CapabilityUse &use) { return use.capability == capability; });
}

CapabilitySet collectCapabilities(const Program &program) {
  CapabilitySet caps;
  const bool anyPub = hasAnyPublic(program);
  std::set<std::string> seen;
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::Fn) continue;
    if (anyPub && !d.isPublic) continue;
    if (!d.fn.genericOrigin.empty()) continue;  // 特化副本不是声明
    for (const Param &param : d.fn.params) {
      if (!Ty::isCapabilityName(param.ty.name)) continue;
      // 同一个函数的同一个能力写了两次（`fn f(a: Fs, b: Fs)`）只留一条证据：
      // 读者关心的是「谁要求了 Fs」，不是「要了几个」。
      const std::string id = param.ty.name + "\x1f" + d.fn.name;
      if (!seen.insert(id).second) continue;
      caps.uses.push_back({param.ty.name, d.fn.name, functionSignature(d.fn, d.isPublic)});
    }
  }
  return caps;
}

std::vector<std::string> capabilityNames(const CapabilitySet &caps) {
  static const char *const kOrder[] = {"Console", "Fs", "Env", "Clock", "Net", "Process", "Foreign"};
  std::vector<std::string> names;
  for (const char *name : kOrder) {
    if (caps.has(name)) names.emplace_back(name);
  }
  // 理论上没有别的能力名；真出现了也不静默丢掉（排到最后，按字节序）。
  std::set<std::string> known(std::begin(kOrder), std::end(kOrder));
  std::vector<std::string> extra;
  for (const CapabilityUse &use : caps.uses) {
    if (known.count(use.capability) == 0 &&
        std::find(extra.begin(), extra.end(), use.capability) == extra.end())
      extra.push_back(use.capability);
  }
  std::sort(extra.begin(), extra.end());
  names.insert(names.end(), extra.begin(), extra.end());
  return names;
}

/* ---------- 包图 ---------- */

std::vector<AuditNode> resolveAuditGraph(const fs::path &projectRootIn, const fs::path &cacheRootIn) {
  const fs::path projectRoot = normalized(projectRootIn);
  const fs::path cacheRoot = normalized(cacheRootIn);
  Scanner scanner;
  scanner.projectRoot = projectRoot;
  scanner.cacheRoot = cacheRoot;
  // 根包的父目录就是工作区（和 `resolvePackage` 的越界边界一致）。
  scanner.visit(projectRoot / "thesis.toml", "", "root", false, "", "", projectRoot.parent_path());
  return std::move(scanner.nodes);
}

}  // namespace thesis
