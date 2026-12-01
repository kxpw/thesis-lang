#include "thesis/package.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>

#include "thesis/codes.h"
#include "thesis/error.h"

namespace thesis {
namespace fs = std::filesystem;
namespace {

/* ---------- 小工具 ---------- */

std::string trim(std::string s) {
  const size_t b = s.find_first_not_of(" \t\r");
  if (b == std::string::npos) return {};
  const size_t e = s.find_last_not_of(" \t\r");
  return s.substr(b, e - b + 1);
}

/// `[package]` → `package`。段名两侧的空白先去掉了（`trim`），首尾方括号也去掉。
std::string trimmedSection(const std::string &bracketed) {
  const size_t begin = bracketed.find('[');
  const size_t end = bracketed.rfind(']');
  if (begin == std::string::npos || end == std::string::npos || end <= begin) return {};
  return trim(bracketed.substr(begin + 1, end - begin - 1));
}

/// 老的最小解析器认的字符集：短包名、依赖键名。**保持原样**，因为现有 7 份
/// fixture 和 `cli_tests` 的断言都建立在这个字符集上。
bool identifier(const std::string &s) {
  return !s.empty() &&
         s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
             std::string::npos;
}

/// 4.2 的包名：带来源的全名（`github.com/kxpw/textkit`）。在 `identifier` 的
/// 字符集上放开 `.` 和 `/`，但**不许**以 `/` 开头、不许出现空的 `//` 段。
///
/// 为什么不拒绝 `.` / `..` 段：`github.com` 就是一个带点的段，而全名里合法的
/// 段本来就只有「主机名」和「路径」两种写法 —— 拒绝会误伤最常见的那个名字。
/// 越界检查不靠这里：全名只当身份用，不拼成文件系统路径（设计稿 §5.1）。
bool packageName(const std::string &s) {
  if (s.empty() || s.front() == '/') return false;
  if (s.find("//") != std::string::npos) return false;
  for (const char c : s) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-' || c == '.' || c == '/';
    if (!ok) return false;
  }
  return true;
}

std::string toLower(std::string s) {
  for (char &c : s) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  return s;
}

bool isHex(const std::string &s, size_t width) {
  if (s.size() != width) return false;
  for (const char c : s) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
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

/* ---------- 最小解析器（`resolvePackage` 用的那一层） ---------- */

/// 4.2 之前 `readManifest` 返回的东西，原样保留：`resolvePackage` 的
/// `visit()` 一个字段都没动，向后兼容的兼容点就在这里。
struct LocalManifest {
  fs::path root;
  fs::path entry;
  std::map<std::string, fs::path> deps;
};

LocalManifest readManifest(const fs::path &file) {
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  if (ec || size > 65536) throw ThesisError("manifest 不可读或超过 64 KiB: " + file.string());
  LocalManifest m{file.parent_path(), file.parent_path() / "src/main.ths", {}};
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
    // 4.2 起 `[dependencies]` 的值可以是 `{ … }`，而这一段解析器不认它 ——
    // 见到就明确说「这是 4.2 的写法，用 thesis fetch 或新解析器」，而不是给一句
    // 「值必须是双引号字符串」。包管理命令读的是 `parseManifest`，不是这里。
    const std::string quotedValue = trim(line.substr(eq + 1));
    if (quotedValue.size() >= 2 && quotedValue.front() == '{')
      throw ThesisError("manifest 里有 4.2 的 git 依赖写法: " + key)
          .withCode(DiagCode::ManifestField)
          .withFile(file.string())
          .withHint("thesis fetch / thesis docs / thesis api-diff 认这个写法；"
                    "`thesis test` / `build` 读的是解析过的本地依赖");
    if (quotedValue.size() < 3 || quotedValue.front() != char(34) || quotedValue.back() != char(34) ||
        quotedValue.find(char(34), 1) != quotedValue.size() - 1 ||
        quotedValue.find(char(92)) != std::string::npos ||
        quotedValue.find(char(0)) != std::string::npos)
      throw ThesisError("manifest 的值必须是非空双引号字符串（路径使用 /）: " + key);
    if (!identifier(key) || !keys.insert(section + "." + key).second)
      throw ThesisError("manifest 的键无效或重复: " + key);
    const std::string value = quotedValue.substr(1, quotedValue.size() - 2);
    if (section == "package" && key == "name") {
      // 4.2 起包名可以是带来源的全名（`github.com/kxpw/textkit`）。`resolvePackage`
      // 只把包名当标签看（它不影响任何路径），所以这里只要「像个身份」就够了 ——
      // 严格的那一份校验在 `parseManifest` 里。
      if (!packageName(value)) throw ThesisError("manifest 的包名无效: " + value);
      continue;
    }
    const fs::path path(value);
    if (path.has_root_path() || value.find(':') != std::string::npos)
      throw ThesisError("manifest 路径必须是相对路径: " + key);
    if (section == "package" && key == "entry") m.entry = m.root / path;
    // `edition` / `version` 是 4.2 的元数据，不影响依赖图和入口路径。
    // 这里只认下来、不解释 —— 它们的取值规则在 `parseManifest` 里。
    else if (section == "package" && (key == "edition" || key == "version")) continue;
    else if (section == "dependencies") m.deps.emplace(key, m.root / path);
    else throw ThesisError("manifest 不支持的键或段: " + key);
  }
  if (in.bad()) throw ThesisError("读不了 manifest: " + file.string());
  return m;
}

void visit(const fs::path &manifestFile, const fs::path &workspace, std::vector<fs::path> &order,
           std::vector<fs::path> &roots, std::vector<fs::path> &stack, std::set<fs::path> &done) {
  const fs::path key = realPath(manifestFile);
  if (!contained(key, workspace)) throw ThesisError("包依赖越界: " + key.string());
  if (std::find(stack.begin(), stack.end(), key) != stack.end())
    throw ThesisError("包依赖循环: " + key.string());
  if (done.count(key)) return;
  if (stack.size() >= 64 || done.size() + stack.size() >= 256)
    throw ThesisError("包依赖超过限制（深度 64，包数 256）");
  const LocalManifest m = readManifest(key);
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
    visit(manifest, workspace, order, roots, stack, done);
  }
  stack.pop_back();
  done.insert(key);
  order.push_back(entry);
  roots.push_back(m.root);
}

/* ---------- 依赖 / manifest 的错误 ---------- */

[[noreturn]] void manifestError(const std::string &file, size_t line, const std::string &message,
                                const std::string &hint) {
  ThesisError e(message);
  e.withCode(DiagCode::ManifestField).withFile(file).at(line, 1).withHint(hint);
  throw e;
}

/* ---------- 值：双引号字符串 / inline table ---------- */

/// 一个已经读完的值。
struct Value {
  std::string scalar;
  bool isTable = false;
  std::vector<std::pair<std::string, std::string>> fields;
  /// 值第一次出现的那一列（1 起）。诊断指到这里，而不是指到行首。
  size_t col = 1;
};

/// 从 `text[at]` 开始读一个**双引号字符串**，返回解码后的内容并推进 `at`。
/// 只认 `\\` 和 `\"` 两种转义：TOML 的 `\n` / `\uXXXX` 这一版用不上，收了就等于
/// 承诺了它的语义。
std::string readQuoted(const std::string &text, size_t &at, size_t line, const std::string &file) {
  if (at >= text.size() || text[at] != '"') manifestError(file, line, "这里需要一个双引号字符串", "值写成 \"…\"");
  ++at;
  std::string out;
  while (at < text.size() && text[at] != '"') {
    if (text[at] == '\\') {
      if (at + 1 >= text.size()) break;
      if (text[at + 1] != '\\' && text[at + 1] != '"')
        manifestError(file, line, "字符串里不认识的转义 \\" + std::string(1, text[at + 1]),
                      "只支持 \\\\ 和 \\\"；路径直接用 / 分隔");
      out.push_back(text[at + 1]);
      at += 2;
      continue;
    }
    out.push_back(text[at]);
    ++at;
  }
  if (at >= text.size() || text[at] != '"') manifestError(file, line, "字符串没有结尾的双引号", "值写成 \"…\"");
  ++at;
  return out;
}

void skipSpaces(const std::string &text, size_t &at) {
  while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) ++at;
}

/// inline table：`{ key = value, key = value }`。值只能是双引号字符串 ——
/// `thesis add` 只写字符串，收数组/嵌套表就等于承诺它们的语义。
void readInlineTable(const std::string &text, size_t &at, Value &value, size_t line,
                     const std::string &file) {
  value.isTable = true;
  ++at;  // '{'
  skipSpaces(text, at);
  if (at < text.size() && text[at] == '}') {
    ++at;
    return;
  }
  while (true) {
    skipSpaces(text, at);
    const size_t keyBegin = at;
    while (at < text.size() && (std::isalnum(static_cast<unsigned char>(text[at])) || text[at] == '_' ||
                                text[at] == '-'))
      ++at;
    if (at == keyBegin) manifestError(file, line, "inline table 里需要一个键名", "写成 { rev = \"…\" }");
    const std::string key = text.substr(keyBegin, at - keyBegin);
    skipSpaces(text, at);
    if (at >= text.size() || text[at] != '=')
      manifestError(file, line, "inline table 的键后面要有 =", "写成 { rev = \"…\" }");
    ++at;
    skipSpaces(text, at);
    if (at >= text.size() || text[at] != '"')
      manifestError(file, line, "inline table 的值必须是双引号字符串", "写成 { rev = \"…\" }");
    for (const auto &seen : value.fields) {
      if (seen.first == key) manifestError(file, line, "inline table 里的键重复了: " + key, "删掉重复的那个");
    }
    value.fields.emplace_back(key, readQuoted(text, at, line, file));
    skipSpaces(text, at);
    if (at < text.size() && text[at] == ',') {
      ++at;
      continue;
    }
    break;
  }
  if (at >= text.size() || text[at] != '}')
    manifestError(file, line, "inline table 没有结尾的 }", "写成 { rev = \"…\" }");
  ++at;
}

const std::string *field(const Value &value, const std::string &key) {
  for (const auto &f : value.fields) {
    if (f.first == key) return &f.second;
  }
  return nullptr;
}

}  // namespace

/* ---------- Manifest ---------- */

const Dependency *Manifest::find(const std::string &key) const {
  for (const auto &d : deps) {
    if (d.first == key) return &d.second;
  }
  return nullptr;
}

Manifest parseManifest(const fs::path &file) {
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  const std::string shown = file.string();
  if (ec) throw ThesisError("manifest 不可读: " + shown);
  if (size > 65536) throw ThesisError("manifest 超过 64 KiB: " + shown);

  std::ifstream in(file, std::ios::binary);
  if (!in) throw ThesisError("读不了 manifest: " + shown);
  std::ostringstream buffer;
  buffer << in.rdbuf();
  const std::string text = buffer.str();

  Manifest m;
  m.file = file;
  m.root = file.parent_path();
  m.entry = m.root / "src/main.ths";

  std::set<std::string> sections, keys;
  bool sawPackage = false;
  std::string section;
  size_t line = 0;
  size_t at = 0;
  while (at <= text.size()) {
    const size_t nl = text.find('\n', at);
    const size_t end = nl == std::string::npos ? text.size() : nl;
    std::string raw = text.substr(at, end - at);
    ++line;
    if (!raw.empty() && raw.back() == '\r') raw.pop_back();
    at = nl == std::string::npos ? text.size() + 1 : nl + 1;

    const std::string stripped = trim(raw);
    if (stripped.empty() || stripped[0] == '#') continue;
    if (stripped.front() == '[') {
      if (stripped.back() != ']') manifestError(shown, line, "manifest 段格式无效: " + stripped, "段写成 [package]");
      const std::string name = trimmedSection(stripped);
      if ((name != "package" && name != "dependencies") || !sections.insert(name).second)
        manifestError(shown, line, "manifest 不支持或重复的段: " + name,
                      "只认 [package] 和 [dependencies]，各出现一次");
      section = name;
      if (name == "package") sawPackage = true;
      continue;
    }
    if (section.empty())
      manifestError(shown, line, "这一行不属于任何段", "先写一行 [package]");
    const size_t eq = stripped.find('=');
    if (eq == std::string::npos) manifestError(shown, line, "manifest 需要 name = value: " + stripped,
                                               "写成 name = \"…\"");
    const std::string key = trim(stripped.substr(0, eq));
    size_t valueAt = eq + 1;
    skipSpaces(stripped, valueAt);
    if (!identifier(key))
      manifestError(shown, line, "manifest 的键无效: " + key,
                    "键只能用字母、数字、_ 和 -");

    Value value;
    value.col = valueAt + 1;
    if (valueAt < stripped.size() && stripped[valueAt] == '{') {
      readInlineTable(stripped, valueAt, value, line, shown);
    } else if (valueAt < stripped.size() && stripped[valueAt] == '"') {
      value.scalar = readQuoted(stripped, valueAt, line, shown);
      if (value.scalar.empty())
        manifestError(shown, line, "manifest 的值不能是空串: " + key, "写一个非空的值");
    } else {
      manifestError(shown, line, "manifest 的值必须是双引号字符串或 { … }: " + key,
                    "例如 name = \"pkg\"，或 json = { git = \"…\", rev = \"…\", hash = \"…\" }");
    }
    skipSpaces(stripped, valueAt);
    if (valueAt != stripped.size())
      manifestError(shown, line, "值后面还有多余的内容: " + key, "一行只写一个 键 = 值");

    // ---- package 段 ----
    if (section == "package") {
      if (!keys.insert("package." + key).second)
        manifestError(shown, line, "manifest 的键重复了: " + key, "删掉重复的那一行");
      if (value.isTable)
        manifestError(shown, line, "[package] 的值不能是 inline table: " + key, "写成 键 = \"字符串\"");
      if (key == "name") {
        if (!packageName(value.scalar))
          manifestError(shown, line, "manifest 的包名无效: " + value.scalar,
                        "包名带来源，例如 github.com/kxpw/textkit；字符只用字母、数字、. _ - /");
        m.name = value.scalar;
      } else if (key == "edition") {
        // ROADMAP §10 第 6 条：edition 从第一天就有，现在只有一个取值。
        // 多个取值就是「同一份源码在两个 edition 下语义不同」，那要设计稿。
        if (value.scalar != "2027")
          manifestError(shown, line, "edition 只有 2027 一个取值，给的是 " + value.scalar,
                        "写 edition = \"2027\"；以后加取值会有迁移规则");
        m.edition = value.scalar;
      } else if (key == "version") {
        if (value.scalar.find_first_of(" \t") != std::string::npos)
          manifestError(shown, line, "version 里不能有空白: " + value.scalar, "例如 version = \"0.1.0\"");
        m.version = value.scalar;
      } else if (key == "entry") {
        if (value.scalar.find(':') != std::string::npos ||
            fs::path(value.scalar).has_root_path() || value.scalar.find('\\') != std::string::npos)
          manifestError(shown, line, "entry 必须是 / 分隔的相对路径: " + value.scalar,
                        "例如 entry = \"src/main.ths\"");
        m.entry = m.root / fs::path(value.scalar);
      } else {
        manifestError(shown, line, "manifest 不支持的键: package." + key,
                      "只认 name / edition / version / entry");
      }
      continue;
    }

    // ---- dependencies 段 ----
    if (!keys.insert("dependencies." + key).second)
      manifestError(shown, line, "依赖名重复了: " + key, "删掉重复的那一行");
    if (std::any_of(m.deps.begin(), m.deps.end(), [&](const std::pair<std::string, Dependency> &d) {
          return d.first == key;
        }))
      manifestError(shown, line, "依赖名重复了: " + key, "删掉重复的那一行");
    Dependency dep;
    if (!value.isTable) {
      dep.source = DependencySource::Path;
      dep.path = value.scalar;
    } else {
      const std::string *path = field(value, "path");
      const std::string *git = field(value, "git");
      const std::string *registry = field(value, "registry");
      const int forms = (path ? 1 : 0) + (git ? 1 : 0) + (registry ? 1 : 0);
      if (forms != 1)
        manifestError(shown, line, "依赖 " + key + " 必须且只能写 path / git / registry 中的一个",
                      "本地依赖写 path，git 依赖写 git；三种形态不能混");
      for (const auto &f : value.fields) {
        const std::string &k = f.first;
        if (k != "path" && k != "git" && k != "rev" && k != "hash" && k != "registry" && k != "version")
          manifestError(shown, line, "依赖 " + key + " 不支持的字段: " + k,
                        "只认 path / git / rev / hash / registry / version");
      }
      if (path != nullptr) {
        dep.source = DependencySource::Path;
        dep.path = *path;
      } else if (git != nullptr) {
        dep.source = DependencySource::Git;
        dep.git = *git;
        const std::string *rev = field(value, "rev");
        const std::string *hash = field(value, "hash");
        if (rev == nullptr || hash == nullptr)
          manifestError(shown, line, "git 依赖 " + key + " 必须同时写 rev 和 hash",
                        "钉在提交上：rev 是 40 位提交号，hash 是内容哈希");
        // 从大写到小写是一次**规范化**，不是猜：git 自己就把 SHA 写成小写，
        // 而 `thesis add` 生成的值一定是小写。接受大写输入，写回小写。
        if (!isHex(toLower(*rev), 40))
          manifestError(shown, line, "rev 必须是 40 位十六进制提交号，给的是 " + *rev,
                        "用 thesis add <git 地址> 自动填；分支名和 tag 不是钉死的版本");
        dep.rev = toLower(*rev);
        const std::string bare = *hash;
        const std::string hexPart = stripHashPrefix(bare);
        if (hexPart.empty())
          manifestError(shown, line, "hash 必须写成 sha256:<64 位十六进制>，给的是 " + bare,
                        "用 thesis add 自动算；口径见 specs/package-manager-design.md §3");
        if (hexPart != toLower(hexPart))
          manifestError(shown, line, "hash 的十六进制必须是小写: " + bare, "用 thesis add 重新生成");
        dep.hash = bare;
      } else {
        dep.source = DependencySource::Registry;
        dep.registry = *registry;
        // 注册表索引（ROADMAP-DETAIL §4.2 里 4.2 之后的那一半）还没做。认得这个
        // 字段、明确报错，比「不认识的键」强：读者知道它是被划出去的，而不是写错了。
        manifestError(shown, line, "registry 依赖这一版还不支持: " + key,
                      "现在只支持 path 和 git；注册表索引是 4.2 之后的工作");
      }
    }
    if (dep.source == DependencySource::Path) {
      if (dep.path.empty()) manifestError(shown, line, "依赖 " + key + " 的路径是空的", "写一个相对路径");
      if (fs::path(dep.path).has_root_path() || dep.path.find(':') != std::string::npos ||
          dep.path.find('\\') != std::string::npos)
        manifestError(shown, line, "依赖 " + key + " 必须是 / 分隔的相对路径: " + dep.path,
                      "例如 shared = \"../shared\"");
    }
    m.deps.emplace_back(key, std::move(dep));
  }
  if (buffer.bad()) throw ThesisError("读不了 manifest: " + shown);
  if (!sawPackage) manifestError(shown, 1, "manifest 缺少 [package] 段", "第一段写 [package]，里面写 name");
  if (m.name.empty()) manifestError(shown, 1, "manifest 缺少 package.name", "写 name = \"<带来源的全名>\"");
  return m;
}

/* ---------- 内容哈希 ---------- */

namespace {

/// 排除表（设计稿 §3.2 第 1 条）。前三样是工具自己的状态，后两样是构建结果；
/// 把它们算进去，同一个包在两台机器上就有两个哈希。
bool excludedTopLevel(const std::string &name) {
  return name == ".git" || name == ".thesis" || name == "build" || name == "node_modules";
}

bool excludedFile(const std::string &name) { return name == "thesis.lock"; }

bool looksBinary(const std::string &bytes) { return bytes.find('\0') != std::string::npos; }

/// CRLF / 单独的 CR → LF。只对文本做（设计稿 §3.2 第 3 条）。
std::string normalizeLineEndings(const std::string &bytes) {
  std::string out;
  out.reserve(bytes.size());
  for (size_t i = 0; i < bytes.size(); ++i) {
    if (bytes[i] == '\r') {
      out.push_back('\n');
      if (i + 1 < bytes.size() && bytes[i + 1] == '\n') ++i;
      continue;
    }
    out.push_back(bytes[i]);
  }
  return out;
}

void walkTree(const fs::path &root, const fs::path &dir, std::vector<HashEntry> &out, size_t depth) {
  if (depth >= 64 || out.size() >= 20000)
    throw ThesisError("包目录超过限制（深度 64，文件数 20000）");
  std::error_code ec;
  std::vector<fs::directory_entry> entries;
  for (const fs::directory_entry &e : fs::directory_iterator(dir, ec)) {
    if (ec) break;
    entries.push_back(e);
  }
  if (ec) throw ThesisError("读不了目录 " + dir.string() + ": " + ec.message());
  std::sort(entries.begin(), entries.end(), [](const fs::directory_entry &a, const fs::directory_entry &b) {
    return a.path().filename().string() < b.path().filename().string();
  });
  for (const fs::directory_entry &e : entries) {
    const std::string name = e.path().filename().string();
    std::error_code inner;
    const bool isDir = fs::is_directory(e.path(), inner);
    if (depth == 0 && isDir && excludedTopLevel(name)) continue;
    if (isDir) {
      walkTree(root, e.path(), out, depth + 1);
      continue;
    }
    if (!fs::is_regular_file(e.path(), inner)) continue;  // 符号链接、设备文件：不是包的源码
    if (excludedFile(name)) continue;
    HashEntry entry;
    entry.path = fs::relative(e.path(), root, inner).generic_string();
    if (inner) throw ThesisError("无法计算相对路径: " + e.path().string());
    std::ifstream in(e.path(), std::ios::binary);
    if (!in) throw ThesisError("读不了文件: " + e.path().string());
    entry.bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (in.bad()) throw ThesisError("读文件失败: " + e.path().string());
    entry.text = !looksBinary(entry.bytes);
    out.push_back(std::move(entry));
  }
}

}  // namespace

std::vector<HashEntry> readTreeEntries(const fs::path &root) {
  std::error_code ec;
  if (!fs::is_directory(root, ec)) throw ThesisError("不是目录: " + root.string());
  std::vector<HashEntry> out;
  walkTree(root, root, out, 0);
  std::sort(out.begin(), out.end(), [](const HashEntry &a, const HashEntry &b) { return a.path < b.path; });
  return out;
}

std::string manifestBytes(std::vector<HashEntry> entries) {
  // 排序是**哈希口径的一部分**，不是优化：目录枚举顺序在 NTFS / ext4 / APFS 上
  // 各不相同，不排序的话同一个包在三个平台上是三个哈希（设计稿 §2.1）。
  std::sort(entries.begin(), entries.end(),
            [](const HashEntry &a, const HashEntry &b) { return a.path < b.path; });
  std::string out;
  for (const HashEntry &entry : entries) {
    const std::string body = entry.text ? normalizeLineEndings(entry.bytes) : entry.bytes;
    out += entry.path;
    out.push_back('\0');
    // 大小进 MANIFEST 是为了让拼接是单射：只拼内容时 `a`+`b` 和 `ab` 可能撞成同一串
    // （设计稿 §3.3）。
    out += std::to_string(body.size());
    out.push_back('\0');
    out += body;
    out.push_back('\0');
  }
  return out;
}

std::string stripHashPrefix(const std::string &hash) {
  const std::string prefix = "sha256:";
  if (hash.rfind(prefix, 0) != 0) return {};
  const std::string hex = hash.substr(prefix.size());
  return isHex(hex, 64) ? hex : std::string();
}

namespace {

/// SHA-256（FIPS 180-4）。自己写而不是引一个依赖：整个项目只在这一处需要摘要，
/// 而 LLVM 那边的 `llvm::SHA256` 需要 target 组件、MSVC 上没有，引 crypto 库
/// 又给构建加一个外部依赖。60 行、有测试向量、没有平台分支。
constexpr uint32_t kK[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

void sha256Block(const unsigned char *block, uint32_t *h) {
  uint32_t w[64];
  for (size_t i = 0; i < 16; ++i) {
    w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
           (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
  }
  for (size_t i = 16; i < 64; ++i) {
    const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
  for (size_t i = 0; i < 64; ++i) {
    const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    const uint32_t ch = (e & f) ^ (~e & g);
    const uint32_t temp1 = k + s1 + ch + kK[i] + w[i];
    const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const uint32_t temp2 = s0 + maj;
    k = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }
  h[0] += a;
  h[1] += b;
  h[2] += c;
  h[3] += d;
  h[4] += e;
  h[5] += f;
  h[6] += g;
  h[7] += k;
}

}  // namespace

std::string sha256Hex(const std::string &bytes) {
  uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                   0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  const size_t full = bytes.size() / 64 * 64;
  for (size_t i = 0; i < full; i += 64) sha256Block(reinterpret_cast<const unsigned char *>(bytes.data() + i), h);

  std::string tail = bytes.substr(full);
  const uint64_t bits = static_cast<uint64_t>(bytes.size()) * 8;
  tail.push_back(char(0x80));
  while (tail.size() % 64 != 56) tail.push_back(char(0));
  for (int shift = 56; shift >= 0; shift -= 8) tail.push_back(char((bits >> shift) & 0xff));
  for (size_t i = 0; i < tail.size(); i += 64)
    sha256Block(reinterpret_cast<const unsigned char *>(tail.data() + i), h);

  static const char *const digits = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (uint32_t word : h) {
    for (int shift = 28; shift >= 0; shift -= 4) out.push_back(digits[(word >> shift) & 0xf]);
  }
  return out;
}

std::string contentHash(const std::vector<HashEntry> &entries) { return "sha256:" + sha256Hex(manifestBytes(entries)); }

std::string contentHashOfTree(const fs::path &root) { return contentHash(readTreeEntries(root)); }

/* ---------- 锁文件 ---------- */

const LockEntry *LockFile::find(const std::string &key) const {
  for (const LockEntry &e : deps) {
    if (e.key == key) return &e;
  }
  return nullptr;
}

std::string lockFileText(const LockFile &lock) {
  std::string out;
  out += "# thesis.lock 由 `thesis add` 生成，不要手改。\n";
  out += "# 行尾一律 LF，路径只用正斜杠，依赖按键的字节序排列：\n";
  out += "# 同一份锁文件在三个平台上是同一串字节（specs/package-manager-design.md §2.1）。\n";
  out += "version = " + std::to_string(lock.version) + "\n";
  out += "\n[package]\n";
  out += "name = \"" + lock.name + "\"\n";
  out += "edition = \"" + lock.edition + "\"\n";
  // 排序是 §2.1 第三条约束：依赖按键的**字节序**。std::map 的迭代顺序就是它。
  std::map<std::string, const LockEntry *> ordered;
  for (const LockEntry &entry : lock.deps) ordered[entry.key] = &entry;
  for (const auto &pair : ordered) {
    const LockEntry &entry = *pair.second;
    out += "\n[package." + entry.key + "]\n";
    if (entry.source == DependencySource::Path) {
      out += "source = \"path\"\n";
      out += "path = \"" + entry.path + "\"\n";
      continue;
    }
    out += "source = \"git\"\n";
    out += "url = \"" + entry.url + "\"\n";
    out += "rev = \"" + entry.rev + "\"\n";
    out += "hash = \"" + entry.hash + "\"\n";
  }
  return out;
}

LockFile parseLockFile(const std::string &text, const std::string &file) {
  const auto reject = [&](const std::string &message, const std::string &hint) -> void {
    ThesisError e(message);
    e.withCode(DiagCode::LockFileInvalid).withFile(file).withHint(hint);
    throw e;
  };
  LockFile lock;
  std::set<std::string> sections, keys;
  std::string section;
  bool sawVersion = false;
  size_t line = 0;
  size_t at = 0;
  while (at <= text.size()) {
    const size_t nl = text.find('\n', at);
    const size_t end = nl == std::string::npos ? text.size() : nl;
    std::string raw = text.substr(at, end - at);
    ++line;
    if (!raw.empty() && raw.back() == '\r') raw.pop_back();  // 手工编辑过的锁文件不该报错
    at = nl == std::string::npos ? text.size() + 1 : nl + 1;
    const std::string stripped = trim(raw);
    if (stripped.empty() || stripped[0] == '#') continue;
    if (stripped.front() == '[') {
      if (stripped.back() != ']') reject("锁文件段格式无效: " + stripped, "thesis.lock 由 thesis add 生成");
      const std::string name = trimmedSection(stripped);
      const bool isPackage = name == "package";
      const bool isEntry = name.rfind("package.", 0) == 0 && name.size() > 8;
      if ((!isPackage && !isEntry) || !sections.insert(name).second)
        reject("锁文件不支持或重复的段: " + name, "thesis.lock 由 thesis add 生成，不要手改段名");
      section = name;
      continue;
    }
    const size_t eq = stripped.find('=');
    if (eq == std::string::npos) reject("锁文件需要 name = value: " + stripped, "thesis.lock 由 thesis add 生成");
    const std::string key = trim(stripped.substr(0, eq));
    const std::string value = trim(stripped.substr(eq + 1));
    if (section.empty()) {
      // 顶层只有 version，而且它是**唯一**一个裸整数：它写的是格式版本，不是
      // 一个值。其余字段全是双引号字符串 —— 引号让「空串」「前导空格」这种
      // 容易出错的输入在解析期就被挡住。
      if (key != "version") reject("锁文件顶层只认 version", "thesis.lock 由 thesis add 生成");
      if (value != "1") reject("锁文件的版本不支持: " + value, "这一版只读 version = 1");
      sawVersion = true;
      continue;
    }
    if (value.size() < 2 || value.front() != '"' || value.back() != '"')
      reject("锁文件的值必须是双引号字符串: " + key, "thesis.lock 由 thesis add 生成");
    const std::string inner = value.substr(1, value.size() - 2);
    if (!keys.insert(section + "." + key).second) reject("锁文件的键重复了: " + key, "thesis.lock 由 thesis add 生成");
    if (section == "package") {
      if (key == "name") lock.name = inner;
      else if (key == "edition") lock.edition = inner;
      else reject("锁文件 [package] 不支持的键: " + key, "thesis.lock 由 thesis add 生成");
      continue;
    }
    LockEntry &entry = [&]() -> LockEntry & {
      for (LockEntry &e : lock.deps) {
        if (e.key == section.substr(8)) return e;
      }
      lock.deps.push_back(LockEntry{});
      lock.deps.back().key = section.substr(8);
      return lock.deps.back();
    }();
    if (key == "source") {
      if (inner == "path") entry.source = DependencySource::Path;
      else if (inner == "git") entry.source = DependencySource::Git;
      else reject("锁文件的依赖来源不认识: " + inner, "只认 path 和 git");
    } else if (key == "path") entry.path = inner;
    else if (key == "url") entry.url = inner;
    else if (key == "rev") entry.rev = inner;
    else if (key == "hash") entry.hash = inner;
    else reject("锁文件的依赖不支持的键: " + key, "thesis.lock 由 thesis add 生成");
  }
  if (!sawVersion) reject("锁文件缺少 version", "第一行写 version = \"1\"");
  for (const LockEntry &entry : lock.deps) {
    if (entry.source == DependencySource::Git) {
      if (entry.url.empty() || entry.rev.empty() || entry.hash.empty())
        reject("锁文件里 " + entry.key + " 缺 url / rev / hash", "用 thesis add 重新生成锁文件");
      if (stripHashPrefix(entry.hash).empty())
        reject("锁文件里 " + entry.key + " 的 hash 不是 sha256:<64 位十六进制>", "用 thesis add 重新生成锁文件");
    } else if (entry.path.empty()) {
      reject("锁文件里 " + entry.key + " 缺 path", "用 thesis add 重新生成锁文件");
    }
  }
  return lock;
}

std::string readTextFile(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) throw ThesisError("读不了文件: " + file.string());
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad()) throw ThesisError("读取失败: " + file.string());
  return text;
}

fs::path projectRoot(const std::string &target) {
  std::error_code ec;
  fs::path at = target.empty() ? fs::current_path(ec) : fs::path(target);
  if (ec) throw ThesisError("无法取当前目录: " + ec.message());
  at = fs::absolute(at, ec).lexically_normal();
  if (ec) throw ThesisError("无法解析路径 " + target + ": " + ec.message());
  if (fs::is_regular_file(at, ec)) at = at.parent_path();
  for (int depth = 0; depth < 64; ++depth) {
    if (fs::is_regular_file(at / "thesis.toml", ec)) return at;
    if (!at.has_parent_path() || at.parent_path() == at) break;
    at = at.parent_path();
  }
  throw ThesisError("找不到 thesis.toml：" + (target.empty() ? std::string("当前目录") : target))
      .withCode(DiagCode::ManifestField)
      .withHint("在项目根目录跑，或者给一个含 thesis.toml 的路径");
}

void writeTextFile(const fs::path &file, const std::string &text) {
  // 二进制模式是**有意的**：文本模式在 Windows 上会把 `\n` 变成 `\r\n`，
  // 同一份锁文件在两个平台上就不是逐字节相同的文件（设计稿 §2.1）。
  std::error_code ec;
  if (!file.parent_path().empty()) fs::create_directories(file.parent_path(), ec);
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  if (!out) throw ThesisError("写不了文件: " + file.string());
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  out.flush();
  if (!out) throw ThesisError("写入失败: " + file.string());
}

/* ---------- manifest 的生成 ---------- */

/// 写进 `thesis.toml` 之前的值转义。
///
/// 只转两样：`\` 和 `"`。原因很实际 —— `thesis add "C:\Users\…\dep"` 这种
/// **Windows 路径**是合法的 git 地址，而解析器把 `\` 当成转义引导符。不转的话，
/// 写出来的 `thesis.toml` **自己读不回来**（`\U` 会变成「字符串里不认识的转义」）。
/// 从 `add` 里传进来的路径先转成 `/`（见 cmdAdd），这里兜底处理剩下的情况。
std::string quoteValue(const std::string &value) {
  std::string out;
  out.reserve(value.size());
  for (const char c : value) {
    if (c == '\\' || c == '"') out.push_back('\\');
    out.push_back(c);
  }
  return out;
}

std::string manifestText(const Manifest &manifest) {
  std::string out;
  out += "# thesis.toml。字段说明见 cpp/docs/packages.md。\n";
  out += "[package]\n";
  out += "name = \"" + quoteValue(manifest.name) + "\"\n";
  out += "edition = \"" + quoteValue(manifest.edition) + "\"\n";
  if (!manifest.version.empty()) out += "version = \"" + quoteValue(manifest.version) + "\"\n";
  const std::string entry = fs::relative(manifest.entry, manifest.root).generic_string();
  if (entry != "src/main.ths") out += "entry = \"" + quoteValue(entry) + "\"\n";
  if (manifest.deps.empty()) return out;
  out += "\n[dependencies]\n";
  for (const auto &pair : manifest.deps) {
    const Dependency &dep = pair.second;
    if (dep.source == DependencySource::Path) {
      out += pair.first + " = \"" + quoteValue(dep.path) + "\"\n";
      continue;
    }
    out += pair.first + " = { git = \"" + quoteValue(dep.git) + "\", rev = \"" + dep.rev +
           "\", hash = \"" + dep.hash + "\" }\n";
  }
  return out;
}

}  // namespace thesis

namespace thesis {

PackageGraph resolvePackage(const fs::path &target) {
  std::error_code ec;
  if (fs::is_regular_file(target, ec) && target.extension() == ".ths") {
    // 单文件也是「可能在包里」：往上找 `thesis.toml`，找到就用包根当工作区，
    // 这样包内 `src/main.ths` 能写 `import ../lib/util`。找不到才退回文件所在目录
    // （独立脚本没有工作区，`..` 依旧越界）。
    fs::path root = target.parent_path();
    for (fs::path at = fs::absolute(target, ec).parent_path(); !at.empty(); at = at.parent_path()) {
      if (fs::is_regular_file(at / "thesis.toml", ec)) { root = at; break; }
      if (at.parent_path() == at) break;
    }
    return {root, target, {target}, {root}};
  }
  fs::path manifest = target;
  if (fs::is_directory(target, ec)) manifest /= "thesis.toml";
  if (manifest.filename() != "thesis.toml")
    throw ThesisError("不是 .ths 文件或 thesis.toml: " + target.string());
  manifest = realPath(manifest);
  const fs::path root = manifest.parent_path();
  std::vector<fs::path> order, roots, stack;
  std::set<fs::path> done;
  // ponytail: workspace is the top-level package's parent; add an explicit workspace manifest if wider roots are needed.
  visit(manifest, root.parent_path(), order, roots, stack, done);
  return {root, order.back(), std::move(order), std::move(roots)};
}

/* ---------- 7.2 单文件脚本：文件头的依赖声明 ---------- */

namespace {

/// `#!dep` 的诊断。行号指到声明那一行，文件名是脚本自己。
///
/// 为什么单独一个码（`T0473`）而不是复用 `T0468`（`ManifestField`）：后者的说明整段
/// 在讲 `thesis.toml` 的 schema。把一份**脚本**的头指向那段说明，读者会去找一个
/// 不存在的 `thesis.toml`（设计稿 §8）。
[[noreturn]] void scriptError(const std::string &file, size_t line, const std::string &message,
                              const std::string &hint) {
  ThesisError e(message);
  e.withCode(DiagCode::ScriptDependency).withFile(file).at(line, 1).withHint(hint);
  throw e;
}

/// 一行是不是「空白或注释」。`#` 后面的东西一律不看 —— 这正是词法层对注释的处理，
/// 所以头部区的判定和「什么东西算代码」是同一个事实，不会各说各的。
bool blankOrComment(const std::string &line) {
  for (const char c : line) {
    if (c == ' ' || c == '\t' || c == '\r') continue;
    return c == '#';
  }
  return true;
}

/// 行首（允许前置空格）是不是恰好 `#!dep` **后面跟一个分隔符**。
///
/// `#!deps` / `#!depot` 不算：`dep` 后面必须是行的空白开头，否则那是另一个词。
/// 不做这条检查，`#!dependency …` 会被当成一条坏掉的声明，而不是一句普通注释。
bool startsScriptDep(const std::string &line, size_t &afterKeyword) {
  size_t i = 0;
  while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
  static const char kKeyword[] = "#!dep";
  const size_t n = sizeof(kKeyword) - 1;
  if (line.size() < i + n || line.compare(i, n, kKeyword) != 0) return false;
  const size_t next = i + n;
  afterKeyword = next;
  return next >= line.size() || line[next] == ' ' || line[next] == '\t';
}

/// 一行 `#!dep …` 的**内容**（`#!dep` 之后的部分）切成字段。
///
/// 只按单空格 / 多空格切，不做引号与续行：设计稿 §7 明确「一行一条、字段之间
/// 一个空格」，宽松的空白规则要一份完整的词法，换不来什么。
std::vector<std::string> splitFields(const std::string &text, size_t from) {
  std::vector<std::string> fields;
  size_t i = from;
  while (i < text.size()) {
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r')) ++i;
    if (i >= text.size()) break;
    const size_t begin = i;
    while (i < text.size() && text[i] != ' ' && text[i] != '\t' && text[i] != '\r') ++i;
    fields.push_back(text.substr(begin, i - begin));
  }
  return fields;
}

bool allLowerHex(const std::string &s, size_t width) {
  if (s.size() != width) return false;
  for (const char c : s) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

/// 依赖键的字符集：字母、数字、`_`、`-`，且**不能以数字开头**。
///
/// 比 `identifier()` 严一档是因为这个键要直接当 `import` 的别名用，而首字符是数字
/// 的名字在 thesis 里不是一个标识符。`thesis add` 那一侧遇到数字开头会补 `dep_`
/// 前缀（`scriptDependencyKey`），但 `as` 是**人写的**——人写的就报错，不替他改。
bool keyName(const std::string &s) {
  return identifier(s) && !(s[0] >= '0' && s[0] <= '9');
}

}  // namespace

std::string scriptDependencyKey(const std::string &url) {
  std::string last = url;
  while (!last.empty() && (last.back() == '/' || last.back() == '\\')) last.pop_back();
  for (size_t i = last.size(); i > 0; --i) {
    const char c = last[i - 1];
    if (c == '/' || c == '\\' || c == ':') {
      last = last.substr(i);
      break;
    }
  }
  if (last.size() > 4 && last.compare(last.size() - 4, 4, ".git") == 0) last.resize(last.size() - 4);
  std::string key;
  for (const char c : last) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-';
    key.push_back(ok ? c : '_');
  }
  if (key.empty() || (key[0] >= '0' && key[0] <= '9')) key = "dep_" + key;
  return key;
}

ScriptHeader readScriptHeader(const std::string &text, const std::string &file) {
  ScriptHeader header;
  std::set<std::string> seen;
  bool appeared = false;  ///< 见到过第一条 `#!dep`（之后的 `#!dep` 仍算头部）
  bool left = false;      ///< 头部区已经结束
  size_t line = 0;
  size_t at = 0;
  // 头部区结束的**判定点**：一旦遇到既不是空行也不是注释的行，后面的 `#!dep`
  // 就落在头部之外。设计稿 §3.4：依赖清单必须一眼看完。
  while (at <= text.size()) {
    const size_t nl = text.find('\n', at);
    const size_t end = nl == std::string::npos ? text.size() : nl;
    std::string raw = text.substr(at, end - at);
    ++line;
    at = nl == std::string::npos ? text.size() + 1 : nl + 1;
    // 第一行的 BOM：不加这一句，`#!dep` 就成了 `\xEF\xBB\xBF#!dep`，那条声明会
    // 被静默当成一句看不懂的注释。
    if (line == 1 && raw.size() >= 3 && raw.compare(0, 3, "\xEF\xBB\xBF") == 0) raw.erase(0, 3);

    const bool blank = blankOrComment(raw);
    if (!blank && !appeared && !left) {
      left = true;
      header.headerEndLine = line - 1;
    }

    size_t after = 0;
    if (!startsScriptDep(raw, after)) {
      if (!blank && !left && !appeared) {
        left = true;
        header.headerEndLine = line - 1;
      }
      continue;
    }

    if (left) {
      scriptError(file, line, "第 " + std::to_string(line) + " 行的 #!dep 不在文件头部",
                  "把依赖声明移到文件开头连续的注释区里（第一个 fn / enum / const 之前）；"
                  "一份脚本的依赖清单要能一眼看完");
    }
    appeared = true;

    const std::vector<std::string> fields = splitFields(raw, after);
    if (fields.empty())
      scriptError(file, line, "#!dep 后面什么也没有",
                  "写成 #!dep <git 地址> rev=<40 位提交号> hash=sha256:<64 位十六进制>，"
                  "两条都写全；rev 和 hash 可以由 thesis add 在一个项目目录里跑出来，再抄进来");
    ScriptDependency dep;
    dep.line = line;
    dep.git = fields[0];
    if (dep.git.find_first_of(" \t") != std::string::npos)
      scriptError(file, line, "#!dep 的地址里有空白：" + dep.git,
                  "仓库路径里不能有空格：把仓库放到没有空格的目录，或者用一个不带空格的地址");
    if (dep.git.empty())
      scriptError(file, line, "#!dep 的地址是空的", "第一个字段写 git 地址");

    bool sawRev = false, sawHash = false, sawKey = false;
    for (size_t i = 1; i < fields.size(); ++i) {
      const std::string &f = fields[i];
      const size_t eq = f.find('=');
      if (f == "as") {
        if (sawKey)
          scriptError(file, line, "as 写了两次", "只写一个 as <键名>");
        if (i + 1 >= fields.size())
          scriptError(file, line, "as 后面要跟一个键名",
                      "写成 … as textkit；键名只能用字母、数字、_ 和 -");
        dep.key = fields[++i];
        dep.explicitKey = true;
        sawKey = true;
        if (!keyName(dep.key))
          scriptError(file, line, "as 的键名不合法: " + dep.key,
                      "键名只能用字母、数字、_ 和 -（它会被当作 import 的别名用）");
        continue;
      }
      if (eq == std::string::npos)
        scriptError(file, line, "#!dep 里不认识的字段: " + f,
                    "只认 rev=<提交>、hash=sha256:<十六进制>、as <键名>；"
                    "每个字段写成 键=值，键和值之间不要空格");
      const std::string name = f.substr(0, eq);
      const std::string value = f.substr(eq + 1);
      if (name == "rev") {
        if (sawRev) scriptError(file, line, "rev 写了两次", "只写一个 rev=");
        if (!allLowerHex(value, 40))
          scriptError(file, line, "rev 必须是 40 位小写十六进制提交号，给的是 " + value,
                      "分支名和 tag 都不是钉死的版本；用 thesis add <git 地址> 在一个项目目录里"
                      "解析出完整提交号，再抄进来");
        dep.rev = value;
        sawRev = true;
      } else if (name == "hash") {
        if (sawHash) scriptError(file, line, "hash 写了两次", "只写一个 hash=");
        const std::string hex = stripHashPrefix(value);
        if (hex.empty())
          scriptError(file, line, "hash 必须写成 sha256:<64 位十六进制>，给的是 " + value,
                      "哈希的口径见 specs/package-manager-design.md §3；手动写全，脚本头没有生成器回写");
        if (!allLowerHex(hex, 64))
          scriptError(file, line, "hash 必须是 64 位小写十六进制，给的是 " + value,
                      "用 thesis add 算出来的那一串小写十六进制");
        dep.hash = value;
        sawHash = true;
      } else if (name == "registry") {
        scriptError(file, line, "注册表依赖这一版还不支持: " + value,
                    "现在只支持 git 地址 + 钉死的 rev 和 hash；注册表索引是 4.2 之后的工作");
      } else {
        scriptError(file, line, "#!dep 里不认识的键: " + name,
                    "只认 rev=、hash=、as；写成 #!dep <地址> rev=<40 位> hash=sha256:<64 位>");
      }
    }
    if (!sawRev)
      scriptError(file, line, "这一条 #!dep 缺 rev=",
                  "写成 rev=<40 位小写十六进制提交号>；它和 hash 一样都是必填 —— 脚本头没有生成器回写");
    if (!sawHash)
      scriptError(file, line, "这一条 #!dep 缺 hash=",
                  "写成 hash=sha256:<64 位小写十六进制>；它和 rev 一样都是必填");
    if (!dep.explicitKey) dep.key = scriptDependencyKey(dep.git);
    if (dep.key.empty())
      scriptError(file, line, "从地址推不出键名，加一个 as <键名>", "写成 … as textkit");
    if (!seen.insert(dep.key).second)
      scriptError(file, line, "依赖键 " + dep.key + " 声明了两次",
                  "两个依赖不能同名：给其中一个加 as <另一个名字>；"
                  "同名时工具不裁决用哪一个（这一版没有版本求解）");
    header.deps.push_back(std::move(dep));
  }
  return header;
}

}  // namespace thesis
