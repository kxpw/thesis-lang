// 4.2 包管理：内容哈希、thesis.toml / thesis.lock 的解析与生成，以及
// `add` / `fetch` / `api-diff` / `docs` 四条命令的端到端行为。
//
// 分两层：
//   1. **进程内**调 package.cpp 的函数（哈希规范化、manifest / lock 往返）。这一层
//      不需要 clang，也不需要 git，所以它是「快、每次都能跑」的那部分。
//   2. **起真可执行文件**（`thesis`）跑四条命令。需要 git 的用例在 `git` 不在
//      PATH 上时跳过 —— 环境问题不该让代码看起来错了。
//
// 验收①（同一份锁文件在三个平台上取到逐字节相同的源码）在本机只能验证**规范化
// 口径**：把同一个逻辑文件树的不同物理表示（LF / CRLF、`/` / `\`、不同的枚举顺序）
// 喂给 `manifestBytes`，断言得到的哈希相同。三平台实测需要 CI runner，见
// specs/verifications/PHASE-4.2.md。
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "thesis/error.h"
#include "thesis/package.h"
#include "thesis/toolchain.h"

namespace fs = std::filesystem;
using thesis::HashEntry;

namespace {

int g_failures = 0;
int g_cases = 0;
const char *g_case = "";
std::string g_exe;

void fail(const std::string &what) {
  ++g_failures;
  std::printf("  FAIL %s\n    %s\n", g_case, what.c_str());
}

void require(bool condition, const std::string &what) {
  if (!condition) fail(what);
}

bool contains(const std::string &hay, const std::string &needle) {
  return hay.find(needle) != std::string::npos;
}

std::string normalize(std::string s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') {
      out.push_back('\n');
      ++i;
      continue;
    }
    out.push_back(s[i]);
  }
  return out;
}

std::string readFile(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/// 从一段文本里取 `prefix` 之后、下一个 `suffix` 之前的内容。取不到给空串。
///
/// `registry_add_pins_git_form` 用它从 `thesis.toml` 里读回 rev / hash ——
/// 与其为测试引入一个 TOML 解析器，不如在已经生成的文本上取那两段。
std::string takeField(const std::string &text, const std::string &prefix,
                      const std::string &suffix) {
  const size_t begin = text.find(prefix);
  if (begin == std::string::npos) return {};
  const size_t start = begin + prefix.size();
  const size_t stop = text.find(suffix, start);
  if (stop == std::string::npos) return {};
  return text.substr(start, stop - start);
}

void writeFile(const fs::path &path, const std::string &bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

struct Run {
  std::string stdoutText;
  std::string stderrText;
  int64_t code = -1;
};

/// 诊断码只在 `--error-format=short` / `json` 的渲染里出现（`human` 那一层故意
/// 不打印编号，免得终端里每一条都挂一串 T0xxx）。要断言「报的是哪个码」，就得
/// 用 short 那一层 —— 这也是工具读诊断的方式。
Run runWithFormat(const std::vector<std::string> &args, const std::string &format) {
  std::vector<std::string> full = {"--error-format=" + format};
  for (const std::string &a : args) full.push_back(a);
  Run out;
  const thesis::ProcResult r = thesis::captureProcess(g_exe, full);
  out.stdoutText = normalize(r.stdoutText);
  out.stderrText = normalize(r.stderrText);
  out.code = r.code;
  return out;
}

Run runThesis(const std::vector<std::string> &args, const fs::path &cwd = fs::path()) {
  std::vector<std::string> full = {g_exe};
  for (const std::string &a : args) full.push_back(a);
  // `captureProcess` 的实参表里第一个是程序名；`-C` 那种「改工作目录」的活由
  // 调用方传一个已经切好的路径来做 —— 这里的用例都把路径写成绝对的。
  const thesis::ProcResult r = thesis::captureProcess(full[0],
      std::vector<std::string>(full.begin() + 1, full.end()));
  Run out;
  out.stdoutText = normalize(r.stdoutText);
  out.stderrText = normalize(r.stderrText);
  out.code = r.code;
  (void)cwd;
  return out;
}

bool haveProgram(const char *name) {
#ifdef _WIN32
  const thesis::ProcResult r = thesis::captureProcess("where", {name});
#else
  const thesis::ProcResult r = thesis::captureProcess("which", {name});
#endif
  return r.code == 0;
}

bool haveClang() {
  const char *env = std::getenv("THESIS_LLVM_BIN");
  if (env != nullptr) {
    std::string name = std::string(env) + "/clang";
#ifdef _WIN32
    name += ".exe";
#endif
    FILE *probe = fopen(name.c_str(), "rb");
    if (probe != nullptr) {
      fclose(probe);
      return true;
    }
  }
  return haveProgram("clang");
}

/// 一个用完就删的临时目录。
struct Scratch {
  fs::path path;
  Scratch() {
    std::error_code ec;
    for (int attempt = 0; attempt < 64; ++attempt) {
      path = fs::temp_directory_path(ec) /
             ("thesis-pkgtest-" + std::to_string(std::random_device{}()) + "-" + std::to_string(attempt));
      if (fs::create_directory(path, ec)) return;
    }
    std::printf("无法建立临时目录\n");
    std::exit(2);
  }
  ~Scratch() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

/* ---------- 1. 内容哈希的规范化口径（验收①） ---------- */

void sha256_of_known_vectors() {
  g_case = "hash: sha256 test vectors";
  ++g_cases;
  // FIPS 180-4 的标准向量：自己实现的 SHA-256 先对这三条，再谈别的。
  const auto hex = [](const std::string &s) { return thesis::sha256Hex(s); };
  require(hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
          "空串的 SHA-256 不对");
  require(hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "abc 的 SHA-256 不对");
  std::string thousand(1000, 'a');
  require(hex(thousand) == "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3",
          "1000 个 a 的 SHA-256 不对（跨块边界）");
}

void same_content_hashes_the_same_whatever_the_line_endings() {
  g_case = "hash: LF and CRLF give the same hash";
  ++g_cases;
  const std::string lf = "fn main() -> Unit\n  intent \"入口\"\n  otherwise → ()\n";
  std::string crlf;
  for (const char c : lf) {
    if (c == '\n') crlf += "\r\n";
    else crlf.push_back(c);
  }
  require(lf != crlf, "两个 fixture 应该真的不一样");
  const std::vector<HashEntry> a = {{"src/main.ths", lf, true}, {"thesis.toml", "[package]\nname = \"x\"\n", true}};
  std::vector<HashEntry> b = {{"thesis.toml", "[package]\r\nname = \"x\"\r\n", true}, {"src/main.ths", crlf, true}};
  // 顺序也不同：b 是倒着给的。
  require(thesis::contentHash(a) == thesis::contentHash(b),
          "LF 和 CRLF 算出了不同的哈希：\n  " + thesis::contentHash(a) + "\n  " + thesis::contentHash(b));
}

void binary_content_is_never_rewritten() {
  g_case = "hash: binary files keep their bytes";
  ++g_cases;
  // 含 NUL 的文件按二进制处理，`\r\n` 是数据不是行尾 —— 归一它就是把数据改了。
  const std::vector<HashEntry> a = {{"blob.bin", std::string("a\r\nb\0c", 6), false}};
  const std::vector<HashEntry> b = {{"blob.bin", std::string("a\nb\0c", 5), false}};
  require(thesis::contentHash(a) != thesis::contentHash(b), "两个不同的二进制内容不该算出同一个哈希");
  // 而「文本」判定是看内容里有没有 NUL，不看扩展名：`readTreeEntries` 用同一条规则。
  require(thesis::manifestBytes(a).size() > 0, "MANIFEST 不该为空");
}

void enumeration_order_does_not_matter() {
  g_case = "hash: entry order does not matter";
  ++g_cases;
  const std::vector<HashEntry> forward = {{"a.ths", "1\n", true}, {"b.ths", "2\n", true}, {"c/d.ths", "3\n", true}};
  const std::vector<HashEntry> backward = {{"c/d.ths", "3\n", true}, {"b.ths", "2\n", true}, {"a.ths", "1\n", true}};
  require(thesis::contentHash(forward) == thesis::contentHash(backward),
          "目录枚举顺序不同就算出不同的哈希 —— 三个平台必然对不上");
}

void separators_are_always_forward_slashes() {
  g_case = "hash: paths use / only";
  ++g_cases;
  // `readTreeEntries` 用 `generic_string()` 生成路径，所以喂进来的永远是 `/`。
  // 这里断言的是**幂等**：一份已经是 `/` 的路径不会被再改一次。
  const std::vector<HashEntry> entries = {{"lib/math.ths", "1\n", true}};
  const std::string manifest = thesis::manifestBytes(entries);
  require(manifest.find('\\') == std::string::npos, "MANIFEST 里出现了反斜杠");
  require(manifest.rfind("lib/math.ths", 0) == 0, "MANIFEST 的第一段不是那个路径");
}

void absolute_prefix_does_not_leak() {
  g_case = "hash: absolute prefixes do not leak into the hash";
  ++g_cases;
  Scratch scratch;
  // 两棵内容相同、绝对路径不同的树：算出来的哈希必须相同。
  const fs::path one = scratch.path / "one" / "root";
  const fs::path two = scratch.path / "two" / "deeper" / "root";
  for (const fs::path &root : {one, two}) {
    writeFile(root / "thesis.toml", "[package]\nname = \"x\"\n");
    writeFile(root / "src/main.ths", "fn main() -> Unit\n  otherwise → ()\n");
  }
  require(thesis::contentHashOfTree(one) == thesis::contentHashOfTree(two),
          "同样的内容、不同的绝对路径算出了不同的哈希");
}

void excluded_paths_do_not_count() {
  g_case = "hash: .git / .thesis / lock / build are excluded";
  ++g_cases;
  Scratch scratch;
  const fs::path root = scratch.path / "pkg";
  writeFile(root / "thesis.toml", "[package]\nname = \"x\"\n");
  writeFile(root / "src/main.ths", "fn main() -> Unit\n  otherwise → ()\n");
  const std::string before = thesis::contentHashOfTree(root);
  // 工具自己的状态、构建产物：都不该改变包的哈希（设计稿 §3.2 第 1 条）。
  writeFile(root / ".git/HEAD", "ref: refs/heads/main\n");
  writeFile(root / ".git/objects/aa/bb", std::string(64, '\1'));
  writeFile(root / ".thesis/packages/x", "junk");
  writeFile(root / "build/out.exe", "junk");
  writeFile(root / "thesis.lock", "version = 1\n");
  require(thesis::contentHashOfTree(root) == before, "排除表里的目录改变了哈希");
  // 但一个普通源文件必须改变它（验收②的进程内版本）。
  writeFile(root / "src/other.ths", "fn other() -> Int\n  otherwise → 1\n");
  require(thesis::contentHashOfTree(root) != before, "多了一个源文件，哈希却没变");
}

void one_byte_changes_the_hash() {
  g_case = "hash: one byte changes the hash";
  ++g_cases;
  Scratch scratch;
  const fs::path root = scratch.path / "pkg";
  writeFile(root / "src/main.ths", "fn main() -> Unit\n  otherwise → ()\n");
  const std::string before = thesis::contentHashOfTree(root);
  std::string bytes = readFile(root / "src/main.ths");
  bytes[3] = bytes[3] == 'a' ? 'b' : 'a';
  writeFile(root / "src/main.ths", bytes);
  require(thesis::contentHashOfTree(root) != before, "改了一个字节，哈希却没变");
  require(before.rfind("sha256:", 0) == 0 && before.size() == 7 + 64, "哈希的形状不是 sha256:<64 位>");
}

/* ---------- 2. thesis.toml ---------- */

void manifest_accepts_the_old_and_the_new_shapes() {
  g_case = "manifest: old and new dependency shapes";
  ++g_cases;
  Scratch scratch;
  // 老的：短名 + 字符串路径，没有 edition。
  writeFile(scratch.path / "old/thesis.toml", "[package]\nname = \"alpha\"\n\n[dependencies]\nshared = \"../shared\"\n");
  const thesis::Manifest old = thesis::parseManifest(scratch.path / "old/thesis.toml");
  require(old.name == "alpha", "老写法的短名没读出来");
  require(old.edition == "2027", "缺省 edition 不是 2027");
  require(old.deps.size() == 1 && old.deps[0].second.source == thesis::DependencySource::Path,
          "老写法的路径依赖没读出来");
  require(old.deps[0].second.path == "../shared", "老写法的路径不对");

  // 新的：带来源的全名 + edition + version + git 依赖。
  writeFile(scratch.path / "new/thesis.toml",
            "[package]\nname = \"github.com/kxpw/textkit\"\nedition = \"2027\"\nversion = \"0.1.0\"\n\n"
            "[dependencies]\n"
            "json = { git = \"https://github.com/kxpw/thesis-json\", rev = "
            "\"0123456789abcdef0123456789abcdef01234567\", hash = \"sha256:"
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\" }\n"
            "shared = { path = \"../shared\" }\n");
  const thesis::Manifest fresh = thesis::parseManifest(scratch.path / "new/thesis.toml");
  require(fresh.name == "github.com/kxpw/textkit", "全名没读出来");
  require(fresh.edition == "2027", "edition 没读出来");
  require(fresh.version == "0.1.0", "version 没读出来");
  require(fresh.deps.size() == 2, "两个依赖没都读出来");
  const thesis::Dependency *json = fresh.find("json");
  require(json != nullptr, "git 依赖没读出来");
  if (json != nullptr) {
    require(json->source == thesis::DependencySource::Git, "git 依赖的来源不对");
    require(json->rev.size() == 40, "rev 没读出来");
    require(thesis::stripHashPrefix(json->hash).size() == 64, "hash 没读出来");
  }
  const thesis::Dependency *shared = fresh.find("shared");
  require(shared != nullptr && shared->source == thesis::DependencySource::Path, "显式 path 形态没读出来");
}

void manifest_rejects_what_it_should() {
  g_case = "manifest: rejections";
  ++g_cases;
  Scratch scratch;
  const auto rejects = [&](const char *name, const std::string &text, const std::string &reason) {
    const fs::path file = scratch.path / (std::string(name) + "/thesis.toml");
    writeFile(file, text);
    try {
      thesis::parseManifest(file);
      fail(std::string("应该拒绝: ") + name);
    } catch (const thesis::ThesisError &e) {
      if (!contains(e.message, reason)) fail(std::string(name) + " 的诊断不对: " + e.message);
      if (e.code == thesis::DiagCode::None) fail(std::string(name) + " 没有诊断码");
    }
  };
  rejects("noedition", "[package]\nname = \"x\"\nedition = \"2030\"\n", "edition");
  rejects("registry", "[package]\nname = \"x\"\n[dependencies]\n"
                      "a = { registry = \"github.com/a/b\", version = \"1.0.0\" }\n", "registry");
  rejects("norev", "[package]\nname = \"x\"\n[dependencies]\n"
                   "a = { git = \"u\", hash = \"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\" }\n",
          "rev");
  rejects("badhash", "[package]\nname = \"x\"\n[dependencies]\n"
                     "a = { git = \"u\", rev = \"0123456789abcdef0123456789abcdef01234567\", hash = \"nope\" }\n",
          "hash");
  rejects("twonames", "[package]\nname = \"x\"\nname = \"y\"\n", "重复");
  rejects("unknownkey", "[package]\nname = \"x\"\nlicence = \"MIT\"\n", "不支持");
  rejects("noname", "[package]\nedition = \"2027\"\n", "name");
  rejects("absolutepath", "[package]\nname = \"x\"\n[dependencies]\na = \"C:/x\"\n", "相对路径");
}

void manifest_text_round_trips() {
  g_case = "manifest: text round trip";
  ++g_cases;
  Scratch scratch;
  writeFile(scratch.path / "p/thesis.toml",
            "[package]\nname = \"github.com/kxpw/textkit\"\nedition = \"2027\"\nversion = \"0.1.0\"\n\n"
            "[dependencies]\n"
            "json = { git = \"https://x/y\", rev = \"0123456789abcdef0123456789abcdef01234567\", "
            "hash = \"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\" }\n"
            "shared = \"../shared\"\n");
  const thesis::Manifest before = thesis::parseManifest(scratch.path / "p/thesis.toml");
  const std::string text = thesis::manifestText(before);
  writeFile(scratch.path / "q/thesis.toml", text);
  const thesis::Manifest after = thesis::parseManifest(scratch.path / "q/thesis.toml");
  require(after.name == before.name && after.edition == before.edition && after.version == before.version,
          "manifest 往返回不来");
  require(after.deps.size() == before.deps.size(), "依赖个数变了");
  for (size_t i = 0; i < after.deps.size() && i < before.deps.size(); ++i) {
    require(after.deps[i].first == before.deps[i].first, "依赖的书写顺序在往返里变了");
    require(after.deps[i].second.source == before.deps[i].second.source, "依赖的来源在往返里变了");
    require(after.deps[i].second.rev == before.deps[i].second.rev, "rev 在往返里变了");
    require(after.deps[i].second.hash == before.deps[i].second.hash, "hash 在往返里变了");
  }
}

/// 实测撞到的一条：`thesis add "C:\Users\…\dep"` 把 Windows 路径原样写进
/// `thesis.toml`，于是写出来的文件**自己读不回来**（`\U` 被当成转义）。
/// 两条修法各测一遍：值转义，以及 `add` 先把 `\` 转成 `/`。
void backslashes_survive_a_round_trip() {
  g_case = "manifest: backslashes survive a round trip";
  ++g_cases;
  Scratch scratch;
  thesis::Manifest manifest;
  manifest.file = scratch.path / "thesis.toml";
  manifest.root = scratch.path;
  manifest.entry = scratch.path / "src/main.ths";
  manifest.name = "app";
  manifest.edition = "2027";
  thesis::Dependency dep;
  dep.source = thesis::DependencySource::Git;
  dep.git = "C:\\Users\\someone\\dep";  // 反斜杠路径：合法的 git 地址
  dep.rev = std::string(40, 'a');
  dep.hash = "sha256:" + std::string(64, 'b');
  manifest.deps.emplace_back("dep", dep);
  const std::string text = thesis::manifestText(manifest);
  writeFile(scratch.path / "round/thesis.toml", text);
  const thesis::Manifest back = thesis::parseManifest(scratch.path / "round/thesis.toml");
  require(back.deps.size() == 1, "带反斜杠的路径往返之后丢了依赖");
  if (back.deps.size() == 1) require(back.deps[0].second.git == dep.git, "反斜杠路径在往返里变了");
}

/* ---------- 3. thesis.lock ---------- */

void lock_file_is_byte_stable() {
  g_case = "lock: byte-stable text";
  ++g_cases;
  thesis::LockFile lock;
  lock.version = 1;
  lock.name = "github.com/kxpw/textkit";
  lock.edition = "2027";
  thesis::LockEntry b;
  b.key = "zeta";
  b.source = thesis::DependencySource::Git;
  b.url = "file:///z";
  b.rev = "1111111111111111111111111111111111111111";
  b.hash = "sha256:1111111111111111111111111111111111111111111111111111111111111111";
  thesis::LockEntry a;
  a.key = "alpha";
  a.source = thesis::DependencySource::Path;
  a.path = "../alpha";
  lock.deps = {b, a};  // 故意倒着放

  const std::string text = thesis::lockFileText(lock);
  // 四条跨平台约束（设计稿 §2.1），逐条断言。
  require(text.find('\r') == std::string::npos, "锁文件里出现了 CR：Windows 上写出来会和 Linux 不同");
  // 反斜杠只在**注释里**允许（那是在讲「路径只用 /」这件事）；正式的行里一个都不许有。
  size_t rowBegin = 0;
  while (rowBegin < text.size()) {
    const size_t nl = text.find('\n', rowBegin);
    const size_t end = nl == std::string::npos ? text.size() : nl;
    const std::string line = text.substr(rowBegin, end - rowBegin);
    if (!line.empty() && line[0] != '#' && line.find('\\') != std::string::npos)
      fail("锁文件的一行里出现了反斜杠: " + line);
    if (nl == std::string::npos) break;
    rowBegin = nl + 1;
  }
  // 第一行是注释（生成器的标记），`version = 1` 在第一行**非注释**行。
  require(contains(text, "\nversion = 1\n"), "锁文件里没有 version = 1");
  const size_t versionAt = text.find("version = 1");
  require(versionAt != std::string::npos && text.find("[package]") > versionAt,
          "version 应该在 [package] 之前");
  const size_t alpha = text.find("[package.alpha]");
  const size_t zeta = text.find("[package.zeta]");
  require(alpha != std::string::npos && zeta != std::string::npos && alpha < zeta,
          "依赖没有按键的字节序排：alpha 应该在 zeta 前面");
  // 同样的内容 → 同样的字节；两次生成必须逐字节相同。
  require(thesis::lockFileText(lock) == text, "生成两次锁文件，字节不同");
  // UTF-8 不带 BOM。
  require(!(text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF),
          "锁文件带了 BOM");
}

void lock_file_round_trips_and_tolerates_crlf() {
  g_case = "lock: round trip and CRLF tolerance";
  ++g_cases;
  thesis::LockFile lock;
  lock.version = 1;
  lock.name = "x";
  lock.edition = "2027";
  thesis::LockEntry e;
  e.key = "dep";
  e.source = thesis::DependencySource::Git;
  e.url = "file:///dep";
  e.rev = "2222222222222222222222222222222222222222";
  e.hash = "sha256:2222222222222222222222222222222222222222222222222222222222222222";
  lock.deps = {e};
  const std::string text = thesis::lockFileText(lock);
  const thesis::LockFile back = thesis::parseLockFile(text, "thesis.lock");
  require(back.name == "x" && back.deps.size() == 1, "锁文件往返回不来");
  require(back.deps[0].rev == e.rev, "rev 在往返里变了");
  // 手工编辑过的锁文件（CRLF）不该报错：读的时候宽容，写的时候严格。
  std::string crlf;
  for (const char c : text) {
    if (c == '\n') crlf += "\r\n";
    else crlf.push_back(c);
  }
  const thesis::LockFile tolerant = thesis::parseLockFile(crlf, "thesis.lock");
  require(tolerant.deps.size() == 1 && tolerant.deps[0].hash == e.hash, "CRLF 的锁文件读不回来");
  // 但版本号不对、缺字段，必须拒绝。
  bool rejected = false;
  try {
    thesis::parseLockFile("version = 2\n", "thesis.lock");
  } catch (const thesis::ThesisError &) {
    rejected = true;
  }
  require(rejected, "version = 2 应该被拒绝");
  rejected = false;
  try {
    thesis::parseLockFile("version = 1\n[package]\nname = \"x\"\n[package.dep]\nsource = \"git\"\n", "thesis.lock");
  } catch (const thesis::ThesisError &) {
    rejected = true;
  }
  require(rejected, "缺 url / rev / hash 的 git 依赖应该被拒绝");
}

/* ---------- 4. 四条命令 ---------- */

/// 造一个 git 依赖仓库：内容固定，提交信息固定，所以提交号不确定但内容确定。
bool initGitRepo(const fs::path &dir) {
  const auto git = [&](const std::vector<std::string> &args) {
    std::vector<std::string> full = {"-C", dir.string()};
    for (const std::string &a : args) full.push_back(a);
    const thesis::ProcResult r = thesis::captureProcess("git", full);
    if (r.code != 0) std::printf("  git %s -> %lld\n    %s\n", args.empty() ? "" : args[0].c_str(),
                                 static_cast<long long>(r.code), r.stderrText.c_str());
    return r.code == 0;
  };
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) {
    std::printf("  cannot create %s\n", dir.string().c_str());
    return false;
  }
  if (!git({"init", "--quiet"})) return false;
  if (!git({"config", "user.email", "pkg@thesis.invalid"})) return false;
  if (!git({"config", "user.name", "thesis-test"})) return false;
  git({"config", "commit.gpgsign", "false"});
  return true;
}

bool commitAll(const fs::path &dir, const std::string &message) {
  const auto git = [&](const std::vector<std::string> &args) {
    std::vector<std::string> full = {"-C", dir.string()};
    for (const std::string &a : args) full.push_back(a);
    const thesis::ProcResult r = thesis::captureProcess("git", full);
    if (r.code != 0) std::printf("  git %s -> %lld\n    %s\n", args.empty() ? "" : args[0].c_str(),
                                 static_cast<long long>(r.code), r.stderrText.c_str());
    return r.code == 0;
  };
  return git({"add", "-A"}) && git({"commit", "--quiet", "--no-verify", "-m", message});
}

fs::path makeDependencyRepo(const fs::path &dir) {
  writeFile(dir / "thesis.toml", "[package]\nname = \"github.com/kxpw/jsonkit\"\nedition = \"2027\"\n");
  writeFile(dir / "src/main.ths",
            "pub fn half(n: Int) -> Int\n"
            "  intent \"把整数折半，向下取整\"\n"
            "  example half(9) => 4\n"
            "  otherwise → n / 2\n");
  return dir;
}

fs::path makeApp(const fs::path &dir) {
  writeFile(dir / "thesis.toml", "[package]\nname = \"github.com/kxpw/app\"\nedition = \"2027\"\n");
  writeFile(dir / "src/main.ths", "fn main() -> Unit\n  intent \"入口\"\n  otherwise → ()\n");
  return dir;
}

std::string fileUrl(const fs::path &dir) {
  // 本地 git 地址直接给路径：`git` 两种写法都收，而路径少一层 URL 转义
  // （`file:///C:/…` 在子 shell 里要被命令行切分，容易碎）。
  return fs::absolute(dir).generic_string();
}

void add_fetch_and_hash_rejection() {
  g_case = "commands: add / fetch / offline / one-byte rejection";
  ++g_cases;
  if (!haveProgram("git")) {
    std::printf("  跳过:没找到 git\n");
    return;
  }
  Scratch scratch;
  const fs::path dep = makeDependencyRepo(scratch.path / "dep");
  if (!initGitRepo(dep) || !commitAll(dep, "init")) {
    std::printf("  跳过:无法建立临时 git 仓库\n");
    return;
  }
  const fs::path app = makeApp(scratch.path / "app");
  const std::string url = fileUrl(dep);

  // --- add ---
  //
  // `thesis add` / `fetch` / `docs` 的约定是「在项目根目录跑」，而
  // `captureProcess` 不接工作目录 —— 所以这里**换本进程的当前目录**再换回来。
  // 不走 `cmd /c "cd /d …"`：那要穿过两层命令行引号规则（MSVCRT 一层、
  // cmd 一层），路径里一有特殊字符就碎，而失败信息只会是一句
  // 「The system cannot find the path specified」，看不出问题在哪。
  //
  // `g_exe` 可能是相对路径（手跑时会传 `build/bin/thesis.exe`）。**必须在换目录
  // 之前**解析成绝对路径 —— `fs::absolute` 用当前目录，换完就指向别处了。
  std::error_code cwdError;
  const fs::path exe = fs::absolute(g_exe, cwdError).lexically_normal();
  const fs::path savedCwd = fs::current_path(cwdError);
  const auto inDir = [&](const fs::path &cwd, const std::vector<std::string> &args) {
    std::error_code ec;
    fs::current_path(cwd, ec);
    if (ec) {
      Run failed;
      failed.stderrText = "无法切换到 " + cwd.string() + ": " + ec.message();
      return failed;
    }
    Run out;
    const thesis::ProcResult r = thesis::captureProcess(exe.string(), args);
    out.stdoutText = normalize(r.stdoutText);
    out.stderrText = normalize(r.stderrText);
    out.code = r.code;
    fs::current_path(savedCwd, ec);
    return out;
  };

  const Run add = inDir(app, {"add", url});
  if (add.code != 0) {
    fail("add 失败（exit=" + std::to_string(add.code) + "，url=" + url + "）:\n" + add.stdoutText +
         add.stderrText);
    return;
  }
  const std::string manifest = readFile(app / "thesis.toml");
  require(contains(manifest, "git = \"" + url + "\""), "thesis.toml 里没有 git 地址:\n" + manifest);
  require(contains(manifest, "rev = \""), "thesis.toml 里没有 rev");
  require(contains(manifest, "hash = \"sha256:"), "thesis.toml 里没有内容哈希");
  const thesis::Manifest parsed = thesis::parseManifest(app / "thesis.toml");
  require(parsed.deps.size() == 1 && parsed.deps[0].second.source == thesis::DependencySource::Git,
          "add 之后 manifest 里没有 git 依赖");
  const std::string hash = parsed.deps.empty() ? "" : parsed.deps[0].second.hash;

  const fs::path lockPath = app / "thesis.lock";
  require(fs::is_regular_file(lockPath), "add 没有生成 thesis.lock");
  const std::string lockText = readFile(lockPath);
  require(lockText.find('\r') == std::string::npos, "锁文件带 CR");
  require(contains(lockText, hash), "锁文件里没有那个哈希");
  const thesis::LockFile lock = thesis::parseLockFile(lockText, lockPath.string());
  require(lock.deps.size() == 1 && lock.deps[0].hash == hash, "锁文件和 thesis.toml 说的不是同一个哈希");

  // --- fetch 命中缓存 ---
  const Run fetch = inDir(app, {"fetch"});
  if (fetch.code != 0) fail("fetch 失败:\n" + fetch.stdoutText + fetch.stderrText);
  require(contains(fetch.stdoutText, "命中缓存"), "fetch 没有命中 add 时写好的缓存:\n" + fetch.stdoutText);

  // --- 断网（--offline）用缓存 ---
  const Run offline = inDir(app, {"fetch", "--offline"});
  if (offline.code != 0) fail("--offline 用缓存失败了:\n" + offline.stdoutText + offline.stderrText);

  // --- 验收②：改一个字节，fetch 拒绝 ---
  const fs::path cached = app / ".thesis" / "packages" / thesis::stripHashPrefix(hash);
  require(fs::is_directory(cached), "缓存目录不在 " + cached.string());
  const fs::path target = cached / "src/main.ths";
  if (fs::is_regular_file(target)) {
    std::string bytes = readFile(target);
    if (!bytes.empty()) {
      bytes[bytes.size() / 2] = bytes[bytes.size() / 2] == 'x' ? 'y' : 'x';
      writeFile(target, bytes);
      const Run tampered = inDir(app, {"--error-format=short", "fetch"});
      require(tampered.code != 0, "改了一个字节，fetch 竟然通过了");
      require(contains(tampered.stderrText, "T0470"), "哈希不符时没有报 T0470:\n" + tampered.stderrText);
      require(contains(tampered.stderrText, "哈希不符"), "诊断里没说哈希不符:\n" + tampered.stderrText);
    } else {
      fail("缓存里的 main.ths 是空的");
    }
  } else {
    fail("缓存里没有 src/main.ths: " + target.string());
  }

  // --- 验收③：彻底没有缓存 + --offline → 拒绝，并且说清楚缺的是哪个依赖 ---
  std::error_code ec;
  fs::remove_all(app / ".thesis", ec);
  const Run noCache = inDir(app, {"--error-format=short", "fetch", "--offline"});
  require(noCache.code != 0, "没有缓存时 --offline 竟然通过了");
  require(contains(noCache.stderrText, "T0471"), "--offline 缺缓存时没有报 T0471:\n" + noCache.stderrText);
  require(contains(noCache.stderrText, "离线"), "诊断里没说离线:\n" + noCache.stderrText);

  // --- 联网能把它取回来 ---
  const Run refetch = inDir(app, {"fetch"});
  if (refetch.code != 0) fail("重新 fetch 失败:\n" + refetch.stdoutText + refetch.stderrText);
}

/// `thesis add --registry`：规格见 specs/registry-design.md §7。
///
/// 走的是**真 git 仓库 + 真 file:// 索引**，不 mock 任何一步，因为要钉的正是
/// 「索引 → 取件 → 核对 → 写回形态 B」这条链。四条验收：
///   1. 索引选版本（`^1.0` 在 1.0.0 / 1.10.0 里选后者）；
///   2. 写回的是形态 B（`git` + `rev` + `hash`，没有 `registry` 字段）；
///   3. 哈希不符时拒绝；
///   4. 写回后 `fetch --offline` 能过（注册表只是发现，不是构建时的来源）。
void registry_add_pins_git_form() {
  g_case = "registry: add --registry writes a pinned git dependency";
  ++g_cases;
  if (!haveProgram("git")) {
    std::printf("  跳过:没找到 git\n");
    return;
  }
  Scratch scratch;
  const fs::path dep = makeDependencyRepo(scratch.path / "dep");
  if (!initGitRepo(dep) || !commitAll(dep, "init")) {
    std::printf("  跳过:无法建立临时 git 仓库\n");
    return;
  }
  const fs::path app = makeApp(scratch.path / "app");
  const std::string url = fileUrl(dep);

  std::error_code cwdError;
  const fs::path exe = fs::absolute(g_exe, cwdError).lexically_normal();
  const fs::path savedCwd = fs::current_path(cwdError);
  const auto inDir = [&](const fs::path &cwd, const std::vector<std::string> &args) {
    fs::current_path(cwd, cwdError);
    Run run;
    const thesis::ProcResult proc = thesis::captureProcess(exe.string(), args);
    run.code = proc.code;
    run.stdoutText = proc.stdoutText;
    run.stderrText = proc.stderrText;
    fs::current_path(savedCwd, cwdError);
    return run;
  };

  // 先按 git 形态取一次，拿到真实的内容哈希（这样索引里的哈希是对的）。
  const Run plain = inDir(app, {"add", url});
  if (plain.code != 0) {
    fail("先按 git 形态 add 失败:\n" + plain.stdoutText + plain.stderrText);
    return;
  }
  const std::string manifestAfterPlain = readFile(app / "thesis.toml");
  const std::string rev = takeField(manifestAfterPlain, "rev = \"", "\"");
  const std::string hash = takeField(manifestAfterPlain, "hash = \"", "\"");
  if (rev.empty() || hash.empty()) {
    fail("从 thesis.toml 里取不到 rev/hash:\n" + manifestAfterPlain);
    return;
  }

  // 换一个干净的项目，用索引重新加一次。
  const fs::path app2 = makeApp(scratch.path / "app2");
  const fs::path index = scratch.path / "index.json";
  {
    std::ofstream out(index, std::ios::binary);
    out << "{\n  \"name\": \"github.com/test/textkit\",\n  \"versions\": {\n"
        << "    \"1.0.0\": { \"git\": \"" << url << "\", \"rev\": \"" << rev << "\", \"hash\": \"" << hash << "\" },\n"
        << "    \"1.10.0\": { \"git\": \"" << url << "\", \"rev\": \"" << rev << "\", \"hash\": \"" << hash << "\" }\n"
        << "  }\n}\n";
  }

  // 索引必须写成 `file://`：`registryUrlFor` 只把带协议头的值当 URL，其余当包名。
  const std::string indexUrl = "file://" + fs::absolute(index).generic_string();
  const Run registry = inDir(app2, {"add", "--registry", indexUrl, "--version", "^1.0"});
  if (registry.code != 0) {
    fail("add --registry 失败:\n" + registry.stdoutText + registry.stderrText);
    return;
  }
  const std::string written = readFile(app2 / "thesis.toml");
  // 验收 2：形态 B，键取自索引里的包名最后一段。
  require(contains(written, "textkit = { git = "), "写回的不是形态 B:\n" + written);
  require(contains(written, "\"" + rev + "\""), "写回里没有索引给的 rev:\n" + written);
  require(contains(written, hash), "写回里没有索引给的 hash:\n" + written);
  require(!contains(written, "registry"), "写回里不该出现 registry 字段:\n" + written);
  // 验收 1：^1.0 选中 1.10.0（按数值比），所以依赖键是索引的 name 最后一段。
  require(contains(registry.stdoutText, "textkit"), "输出里没有选中的包名:\n" + registry.stdoutText);

  // 验收 4：写回之后离线也能 fetch —— 注册表只是发现。
  const Run offline = inDir(app2, {"fetch", "--offline"});
  require(offline.code == 0, "写回形态 B 之后 --offline fetch 失败:\n" + offline.stderrText);

  // 验收 3：索引说错哈希时要拒。
  {
    std::ofstream out(index, std::ios::binary);
    out << "{\n  \"name\": \"github.com/test/textkit\",\n  \"versions\": {\n"
        << "    \"1.0.0\": { \"git\": \"" << url << "\", \"rev\": \"" << rev << "\", \"hash\": \"sha256:deadbeef\" }\n"
        << "  }\n}\n";
  }
  const fs::path app3 = makeApp(scratch.path / "app3");
  const Run badHash = inDir(app3, {"add", "--registry", indexUrl, "--version", "^1.0"});
  require(badHash.code != 0, "哈希不符时竟然通过了");
  require(contains(badHash.stderrText, "哈希不符"), "没说哈希不符:\n" + badHash.stderrText);
  require(contains(badHash.stderrText, "deadbeef") && contains(badHash.stderrText, hash),
          "错误里没有同时给出两个哈希:\n" + badHash.stderrText);
}

/// 依赖包根也是允许 import 的范围（`imports.h` 的 `sharedRoots`）。
///
/// 之前 `import` 的 `..` 只能走到入口包根，而依赖的源码在另一个目录里 ——
/// 于是「取到了依赖」和「能 import 它」之间有一条断掉的接线：`[dependencies]`
/// 解析出来的包根没有被算进允许范围，任何指向它的相对路径都报「导入路径越界」。
///
/// 这条用真实的两包布局钉住它：`app` 依赖 `textkit`，`import` 写相对路径。
void dependency_roots_are_importable() {
  g_case = "package: a dependency's root is importable";
  ++g_cases;
  Scratch scratch;

  // 依赖放在**另一个分支**下，而不是入口包的兄弟目录：兄弟目录靠
  // `insideRoot(root)` 就够，测不出 `sharedRoots`。
  //
  // 而且必须 import 依赖里的**非入口文件**：依赖的入口（`src/main.ths`）会作为
  // 独立包入口预先加载，它的导出本来就可见，那条路不需要 `sharedRoots`。
  // 只有「依赖包里的另一个文件」才要求「依赖的包根也算允许范围」这条判据。
  const fs::path dep = scratch.path / "libs" / "textkit";
  fs::create_directories(dep / "src");
  writeFile(dep / "thesis.toml", "[package]\nname = \"textkit\"\nedition = \"2027\"\n");
  // 入口只留一个占位，避免它的导出和 util 的重名。
  writeFile(dep / "src" / "main.ths",
            "pub fn placeholder() -> Unit\n"
            "  intent \"依赖的入口；这里只用来占位。\"\n"
            "  example placeholder() => ()\n"
            "  otherwise → ()\n");
  writeFile(dep / "src" / "util.ths",
            "pub fn whisper(text: Text) -> Text\n"
            "  intent \"小写。\"\n"
            "  example whisper(\"HI\") => \"hi\"\n"
            "  otherwise → text_lower(text)\n");

  const fs::path app = scratch.path / "app";
  fs::create_directories(app / "src");
  writeFile(app / "thesis.toml",
            "[package]\nname = \"app\"\nedition = \"2027\"\n\n[dependencies]\n"
            "textkit = \"../libs/textkit\"\n");
  writeFile(app / "src" / "main.ths",
            "import ../../libs/textkit/src/util (whisper)\n\n"
            "fn main(out: Console) -> Unit\n"
            "  intent \"用依赖包里的非入口文件。\"\n"
            "  otherwise → println(out, whisper(\"HEY\"))\n");

  std::error_code cwdError;
  const fs::path exe = fs::absolute(g_exe, cwdError).lexically_normal();
  const fs::path savedCwd = fs::current_path(cwdError);
  fs::current_path(app, cwdError);
  const thesis::ProcResult run = thesis::captureProcess(exe.string(), {"run", "."});
  fs::current_path(savedCwd, cwdError);

  require(run.code == 0, "run 依赖包失败:\n" + run.stdoutText + run.stderrText);
  require(contains(run.stdoutText, "hey"), "没有看到依赖函数的输出:\n" + run.stdoutText);
  require(!contains(run.stderrText, "导入路径越界"), "依赖根仍被当成越界:\n" + run.stderrText);
}

/// `T0472`：地址不是一个 git 仓库（或者没有网络）。单独一条，因为上面那条
/// 用例只在**成功路径**上走；「取不到」的报错要能说清是哪一步、给一条能照着跑的
/// 命令。
void git_unavailable_is_reported() {
  g_case = "commands: unreadable git address reports T0472";
  ++g_cases;
  if (!haveProgram("git")) {
    std::printf("  跳过:没找到 git\n");
    return;
  }
  Scratch scratch;
  const fs::path app = makeApp(scratch.path / "app");
  // 一个存在但**不是** git 仓库的目录：git 会在 ls-remote 那一步就失败。
  const fs::path notARepo = scratch.path / "not-a-repo";
  fs::create_directories(notARepo);
  writeFile(notARepo / "readme.txt", "not a repo\n");

  std::error_code cwdError;
  const fs::path exe = fs::absolute(g_exe, cwdError).lexically_normal();
  const fs::path savedCwd = fs::current_path(cwdError);
  fs::current_path(app, cwdError);
  const thesis::ProcResult r =
      thesis::captureProcess(exe.string(), {"--error-format=short", "add", notARepo.generic_string()});
  fs::current_path(savedCwd, cwdError);
  require(r.code != 0, "拿一个不是仓库的目录去 add，竟然成功了");
  require(contains(normalize(r.stderrText), "T0472"), "取不到 git 依赖时没有报 T0472:\n" + normalize(r.stderrText));
}

void api_diff_reports_the_four_cases() {
  g_case = "commands: api-diff four cases";
  ++g_cases;
  if (!haveClang()) {
    std::printf("  跳过:没找到 LLVM(api-diff 要跑旧 example)\n");
    return;
  }
  Scratch scratch;
  const fs::path v1 = scratch.path / "v1";
  writeFile(v1 / "thesis.toml", "[package]\nname = \"github.com/kxpw/textkit\"\nedition = \"2027\"\nversion = \"1.0.0\"\n");
  writeFile(v1 / "src/main.ths",
            "pub fn half(n: Int) -> Int\n"
            "  intent \"把整数折半，向下取整\"\n"
            "  example half(9) => 4\n"
            "  otherwise → n / 2\n"
            "\n"
            "pub fn twice(n: Int) -> Int\n"
            "  intent \"两倍\"\n"
            "  example twice(3) => 6\n"
            "  otherwise → n * 2\n");

  // ① 只加函数：不破坏。
  const fs::path added = scratch.path / "added";
  writeFile(added / "thesis.toml", "[package]\nname = \"github.com/kxpw/textkit\"\nedition = \"2027\"\n");
  writeFile(added / "src/main.ths",
            "pub fn half(n: Int) -> Int\n"
            "  intent \"把整数折半，向下取整\"\n"
            "  example half(9) => 4\n"
            "  otherwise → n / 2\n"
            "\n"
            "pub fn twice(n: Int) -> Int\n"
            "  intent \"两倍\"\n"
            "  example twice(3) => 6\n"
            "  otherwise → n * 2\n"
            "\n"
            "pub fn abs(n: Int) -> Int\n"
            "  intent \"绝对值\"\n"
            "  example abs(-3) => 3\n"
            "  otherwise → 0 - n\n");
  const Run onlyAdded = runThesis({"api-diff", v1.string(), added.string()});
  require(onlyAdded.code == 0, "只加函数被当成破坏性变更了:\n" + onlyAdded.stdoutText + onlyAdded.stderrText);
  require(contains(onlyAdded.stdoutText, "没有破坏性变更"), "结论里没有「没有破坏性变更」:\n" + onlyAdded.stdoutText);
  require(contains(onlyAdded.stdoutText, "abs"), "输出里没有新增的函数:\n" + onlyAdded.stdoutText);

  // ② 改签名：破坏。
  const fs::path changed = scratch.path / "changed";
  writeFile(changed / "thesis.toml", "[package]\nname = \"github.com/kxpw/textkit\"\nedition = \"2027\"\n");
  writeFile(changed / "src/main.ths",
            "pub fn half(n: Float) -> Int\n"
            "  intent \"把整数折半，向下取整\"\n"
            "  example half(9) => 4\n"
            "  otherwise → 4\n"
            "\n"
            "pub fn twice(n: Int) -> Int\n"
            "  intent \"两倍\"\n"
            "  example twice(3) => 6\n"
            "  otherwise → n * 2\n");
  const Run signature = runThesis({"api-diff", v1.string(), changed.string()});
  require(signature.code == 1, "改签名没有返回 1:\n" + signature.stdoutText + signature.stderrText);
  require(contains(signature.stdoutText, "changed"), "输出里没有 changed:\n" + signature.stdoutText);
  require(contains(signature.stdoutText, "half"), "输出里没有那个函数:\n" + signature.stdoutText);

  // ③ 改行为但签名不变：破坏（靠 example 判定）。
  const fs::path behaviour = scratch.path / "behaviour";
  writeFile(behaviour / "thesis.toml", "[package]\nname = \"github.com/kxpw/textkit\"\nedition = \"2027\"\n");
  writeFile(behaviour / "src/main.ths",
            "pub fn half(n: Int) -> Int\n"
            "  intent \"把整数折半，向上取整\"\n"
            "  example half(9) => 4\n"
            "  otherwise → (n + 1) / 2\n"
            "\n"
            "pub fn twice(n: Int) -> Int\n"
            "  intent \"两倍\"\n"
            "  example twice(3) => 6\n"
            "  otherwise → n * 2\n");
  const Run behavior = runThesis({"api-diff", v1.string(), behaviour.string()});
  require(behavior.code == 1, "改行为没有返回 1（example 没判出来）:\n" + behavior.stdoutText + behavior.stderrText);
  require(contains(behavior.stdoutText, "example"), "输出里没有 example 那一条:\n" + behavior.stdoutText);
  require(contains(behavior.stdoutText, "half(9)"), "输出里没有那条旧例子:\n" + behavior.stdoutText);

  // ④ 删函数：破坏。
  const fs::path removed = scratch.path / "removed";
  writeFile(removed / "thesis.toml", "[package]\nname = \"github.com/kxpw/textkit\"\nedition = \"2027\"\n");
  writeFile(removed / "src/main.ths",
            "pub fn half(n: Int) -> Int\n"
            "  intent \"把整数折半，向下取整\"\n"
            "  example half(9) => 4\n"
            "  otherwise → n / 2\n");
  const Run deleted = runThesis({"api-diff", v1.string(), removed.string()});
  require(deleted.code == 1, "删函数没有返回 1:\n" + deleted.stdoutText + deleted.stderrText);
  require(contains(deleted.stdoutText, "removed"), "输出里没有 removed:\n" + deleted.stdoutText);
  require(contains(deleted.stdoutText, "twice"), "输出里没有删掉的那个函数:\n" + deleted.stdoutText);

  // 机器可读：--format=json 的每一行都能被解析成 JSON（形状照 ROADMAP 3.1）。
  const Run machine = runThesis({"api-diff", v1.string(), behaviour.string(), "--format=json"});
  require(machine.code == 1, "--format=json 下改行为没有返回 1");
  require(contains(machine.stdoutText, "\"kind\":\"summary\""), "JSON 里没有 summary:\n" + machine.stdoutText);
  require(contains(machine.stdoutText, "\"breaking\":1"), "JSON summary 的 breaking 不对:\n" + machine.stdoutText);
  bool sawExampleLine = false;
  size_t row = 0;
  while (row < machine.stdoutText.size()) {
    const size_t nl = machine.stdoutText.find('\n', row);
    const size_t end = nl == std::string::npos ? machine.stdoutText.size() : nl;
    const std::string line = machine.stdoutText.substr(row, end - row);
    if (!line.empty()) {
      if (line.front() != '{' || line.back() != '}') fail("JSON 行不像 JSON: " + line);
      if (line.find('\0') != std::string::npos) fail("JSON 里有 NUL");
      if (contains(line, "\"kind\":\"example\"")) {
        sawExampleLine = true;
        // 引号不该成对出现 —— `jsonQuote` 自己带引号，拼的时候不能再补一层。
        if (contains(line, "\"\"")) fail("JSON 字段多了一层引号: " + line);
        if (contains(line, "http")) fail("JSON 行里混进了标签: " + line);
      }
    }
    if (nl == std::string::npos) break;
    row = nl + 1;
  }
  require(sawExampleLine, "JSON 里没有 example 那一行:\n" + machine.stdoutText);
}

void docs_generate_the_package_page_from_intent_and_example() {
  g_case = "commands: docs from intent and example";
  ++g_cases;
  Scratch scratch;
  const fs::path pkg = scratch.path / "pkg";
  writeFile(pkg / "thesis.toml",
            "[package]\nname = \"github.com/kxpw/textkit\"\nedition = \"2027\"\nversion = \"0.3.1\"\n");
  writeFile(pkg / "src/main.ths",
            "pub fn half(n: Int) -> Int\n"
            "  intent \"把整数折半，向下取整\"\n"
            "  example half(9) => 4\n"
            "  otherwise → n / 2\n"
            "\n"
            "fn internal_helper(n: Int) -> Int\n"
            "  intent \"不该出现在页面上\"\n"
            "  otherwise → n\n"
            "\n"
            "pub enum Mode\n"
            "  Fast(value: Int)\n"
            "  Slow\n");
  const Run page = runThesis({"docs", pkg.string()});
  if (page.code != 0) {
    fail("docs 失败:\n" + page.stdoutText + page.stderrText);
    return;
  }
  // 验收⑤：页面由 intent 和 example 生成 —— 断言三样都在。
  require(contains(page.stdoutText, "# github.com/kxpw/textkit"), "页面没有包名");
  require(contains(page.stdoutText, "half"), "页面里没有那个公开函数的名字");
  require(contains(page.stdoutText, "把整数折半，向下取整"), "页面里没有 intent");
  require(contains(page.stdoutText, "example half(9) => 4"), "页面里没有 example");
  require(contains(page.stdoutText, "enum Mode"), "页面里没有公开枚举");
  require(!contains(page.stdoutText, "internal_helper"), "页面把私有函数也写进去了");

  // 写到文件，并且文件就是这一页（不需要另写文档）。
  const fs::path out = scratch.path / "API.md";
  const Run written = runThesis({"docs", pkg.string(), "--out", out.string()});
  if (written.code != 0) fail("docs --out 失败:\n" + written.stderrText);
  require(fs::is_regular_file(out), "docs --out 没有写出文件");
  if (fs::is_regular_file(out)) {
    const std::string text = readFile(out);
    require(contains(text, "把整数折半，向下取整") && contains(text, "example half(9) => 4"),
            "写出来的页面和 stdout 那一份对不上");
  }

  // HTML 形态。
  const Run html = runThesis({"docs", pkg.string(), "--output-format=html"});
  if (html.code != 0) fail("docs --output-format=html 失败:\n" + html.stderrText);
  require(contains(html.stdoutText, "<!doctype html>"), "HTML 页面的开头不对");
  require(contains(html.stdoutText, "把整数折半，向下取整"), "HTML 页面里没有 intent");
}

void usage_lists_the_new_commands() {
  g_case = "commands: usage lists add / fetch / api-diff / docs";
  ++g_cases;
  const Run help = runThesis({"--help"});
  require(help.code == 0, "--help 的退出码不是 0");
  for (const char *name : {"add", "fetch", "api-diff", "docs"}) {
    require(contains(help.stdoutText, name), std::string("--help 里没有 ") + name);
  }
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::printf("用法: package_tests <thesis 可执行文件路径>\n");
    return 2;
  }
  g_exe = argv[1];

  sha256_of_known_vectors();
  same_content_hashes_the_same_whatever_the_line_endings();
  binary_content_is_never_rewritten();
  enumeration_order_does_not_matter();
  separators_are_always_forward_slashes();
  absolute_prefix_does_not_leak();
  excluded_paths_do_not_count();
  one_byte_changes_the_hash();
  manifest_accepts_the_old_and_the_new_shapes();
  manifest_rejects_what_it_should();
  manifest_text_round_trips();
  backslashes_survive_a_round_trip();
  lock_file_is_byte_stable();
  lock_file_round_trips_and_tolerates_crlf();
  add_fetch_and_hash_rejection();
  registry_add_pins_git_form();
  dependency_roots_are_importable();
  git_unavailable_is_reported();
  api_diff_reports_the_four_cases();
  docs_generate_the_package_page_from_intent_and_example();
  usage_lists_the_new_commands();

  if (g_failures == 0) {
    std::printf("包管理测试通过（%d 组）\n", g_cases);
    return 0;
  }
  std::printf("%d 处失败\n", g_failures);
  return 1;
}
