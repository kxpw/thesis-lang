// 7.2 单文件脚本：`#!dep` 头部声明的解析，以及「一条命令跑起来 / 第二次不联网」。
//
// 分两层，和 `package_tests` 一个形状：
//   1. **进程内**调 `readScriptHeader`（`package.cpp`）—— 纯文本 → 结构。这一层
//      不需要 git、不需要 clang，所以它每次都跑，且能把每一条 `T0473` 钉住。
//   2. **起真可执行文件**（`thesis`）跑 `run` / `check` / `scripts`。依赖是**本地
//      `git init` 的临时仓库**（`file:///…` 或绝对路径），全程不联网。
//
// 验收②（第二次运行不联网）的模拟办法：第一次 `run` 之后把**依赖仓库整个删掉**，
// 再 `run --offline`。仓库没了，任何真的去取件的路径都会失败；而它跑通了，
// 就只能是命中了 `.thesis/packages/<hash>/`。
//
// 需要 git 的用例在 `git` 不在 PATH 上时跳过 —— 环境问题不该让代码看起来错了。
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

namespace {

int g_failures = 0;
int g_cases = 0;
/// `const char *` 是不够的：`expectHeaderError` 里拼出来的名字是临时 `std::string`。
/// 悬垂指针表现在「FAIL 后面跟着一串乱码」—— 这一行就是为了让失败信息能读。
std::string g_case = "";
std::string g_exe;

void fail(const std::string &what) {
  ++g_failures;
  std::printf("  FAIL %s\n    %s\n", g_case.c_str(), what.c_str());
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

/// 诊断码只在 `short` / `json` 的渲染里出现（`human` 那一层故意不打印编号）。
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

Run runThesis(const std::vector<std::string> &args) { return runWithFormat(args, "human"); }

bool haveProgram(const char *name) {
#ifdef _WIN32
  const thesis::ProcResult r = thesis::captureProcess("where", {name});
#else
  const thesis::ProcResult r = thesis::captureProcess("which", {name});
#endif
  return r.code == 0;
}

/// 一个用完就删的临时目录。
struct Scratch {
  fs::path path;
  Scratch() {
    std::error_code ec;
    for (int attempt = 0; attempt < 64; ++attempt) {
      path = fs::temp_directory_path(ec) /
             ("thesis-script-" + std::to_string(std::random_device{}()) + "-" +
              std::to_string(attempt));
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

/* ---------- git 夹具 ---------- */

bool runGit(const fs::path &cwd, const std::vector<std::string> &args) {
  std::vector<std::string> full = {"-C", cwd.string()};
  for (const std::string &a : args) full.push_back(a);
  return thesis::captureProcess("git", full).code == 0;
}

/// 一个临时 git 仓库，里面是一个**最小的 thesis 包**（`src/main.ths`）。
///
/// 这个函数就是「干净的机器上的一条命令」里的那个依赖：它由本地的 `git init`
/// 造出来，地址是绝对路径（`thesis` 直接把它当 git 地址用，见
/// `cmdAdd` 里那段「Windows 路径当 git 地址」的注释）。
fs::path makeDependencyRepo(const fs::path &root) {
  fs::create_directories(root / "src");
  writeFile(root / "thesis.toml", "[package]\nname = \"textkit\"\n");
  writeFile(root / "src/main.ths",
            "pub fn half(n: Int) -> Int\n"
            "  intent \"把整数折半，向下取整。\"\n"
            "  example half(9) => 4\n"
            "  otherwise → n / 2\n"
            "\n"
            "pub fn triple(n: Int) -> Int\n"
            "  intent \"三倍。\"\n"
            "  example triple(4) => 12\n"
            "  otherwise → n * 3\n");
  return root;
}

bool commitAll(const fs::path &repo, const std::string &message) {
  // `-c user.name/-c user.email`：机器上没配全局身份时也要能提交（CI 上常见）。
  return runGit(repo, {"init", "--quiet"}) &&
         runGit(repo, {"add", "-A"}) &&
         thesis::captureProcess("git",
             {"-C", repo.string(), "-c", "user.name=thesis", "-c", "user.email=thesis@local",
              "commit", "--quiet", "-m", message})
                 .code == 0;
}

std::string headOf(const fs::path &repo) {
  const thesis::ProcResult r = thesis::captureProcess("git", {"-C", repo.string(), "rev-parse", "HEAD"});
  std::string text = r.stdoutText;
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
  return text;
}

/// 仓库地址写成 `/` 分隔（`thesis` 要求这样，见 `cmdAdd`）。
///
/// 空格是 `#!dep` 的字段分隔符，所以临时目录里一有空格就得换一个 —— 这里明确
/// 断言一次，免得测试在别人的 `%TEMP%` 下神秘失败。
std::string asUrl(const fs::path &repo) {
  std::string s = repo.generic_string();
  if (s.find(' ') != std::string::npos) {
    std::printf("  跳过:临时目录路径里有空格（#!dep 的字段分隔符是空格）: %s\n", s.c_str());
    return {};
  }
  return s;
}

/// 造一个脚本：头部 + 一段 `main`。
std::string scriptText(const std::string &header, const std::string &body) {
  return header + "\n\nfn main(out: Console) -> Unit\n"
                  "  intent \"用依赖里的函数算一下。\"\n"
                  "  otherwise → " + body + "\n";
}

/* ---------- 1. 头部解析（进程内） ---------- */

/// 一条合法声明。
const char *const kRev = "4d68767f0da3d8704b82a3e0d13a696281d8eaa5";
const char *const kHash = "sha256:08bc0fa5e0fe299794f35c5f726f326e34bbb7c1174c982162c8c82f9a312042";

std::string dep(const std::string &url, const std::string &extra = "") {
  return "#!dep " + url + " rev=" + kRev + " hash=" + kHash + (extra.empty() ? "" : " " + extra);
}

/// 跑一次 `readScriptHeader` 并断言它抛出 `T0473`。
void expectHeaderError(const std::string &name, const std::string &text, const std::string &want) {
  g_case = "header: " + name;
  ++g_cases;
  try {
    const thesis::ScriptHeader header = thesis::readScriptHeader(text, "t.ths");
    fail(std::string("应该报 T0473，却解析成功了（") + std::to_string(header.deps.size()) + " 条依赖）");
  } catch (const thesis::ThesisError &e) {
    require(e.code == thesis::DiagCode::ScriptDependency,
            std::string("诊断码应该是 T0473，实际是 ") +
                (thesis::codeId(e.code) == nullptr ? "无码" : thesis::codeId(e.code)));
    require(contains(e.message, want), "诊断说的是「" + e.message + "」，应该提到「" + want + "」");
    // 每条诊断都要给出改法（1.11 的规矩，`explain_tests` 只是对码表抽查）。
    require(!e.hint.empty(), "T0473 没有 hint（改法）");
  }
}

void header_accepts_a_minimal_dependency() {
  g_case = "header: 一条合法声明";
  ++g_cases;
  const thesis::ScriptHeader h =
      thesis::readScriptHeader(dep("https://example.com/x/textkit") + "\n", "t.ths");
  require(h.deps.size() == 1, "应该读出 1 条依赖");
  if (h.deps.size() != 1) return;
  require(h.deps[0].git == "https://example.com/x/textkit", "git 地址读错了: " + h.deps[0].git);
  require(h.deps[0].rev == kRev, "rev 读错了");
  require(h.deps[0].hash == kHash, "hash 读错了");
  // 键由地址最后一段推出来（和 `thesis add` 同一口径）。
  require(h.deps[0].key == "textkit", "推出来的键应该是 textkit，实际是 " + h.deps[0].key);
  require(!h.deps[0].explicitKey, "没写 as 时不该标成显式键");
  require(h.deps[0].line == 1, "行号应该是 1");
}

void header_accepts_a_crlf_file_and_a_bom() {
  g_case = "header: CRLF 与 BOM";
  ++g_cases;
  // 词法层容忍 CRLF；头部解析必须和它一致 —— 否则同一个脚本在 Windows 上
  // 检出（CRLF）就报一条「字段里有多余的 \r」。
  const std::string text = std::string("\xEF\xBB\xBF") + dep("https://e.com/a/lib") + "\r\n";
  const thesis::ScriptHeader h = thesis::readScriptHeader(text, "t.ths");
  require(h.deps.size() == 1, "带 BOM 和 CRLF 的文件应该读得出 1 条依赖");
  if (!h.deps.empty()) require(h.deps[0].key == "lib", "键读错了: " + h.deps[0].key);
}

void header_accepts_comments_and_blank_lines_around_it() {
  g_case = "header: 注释与空行包围";
  ++g_cases;
  const std::string text = "# 一个脚本\n\n#!dep https://e.com/a/lib rev=" + std::string(kRev) +
                           " hash=" + kHash + "\n\n# 后面还有注释\n";
  const thesis::ScriptHeader h = thesis::readScriptHeader(text, "t.ths");
  require(h.deps.size() == 1, "头部区里的 #!dep 应该被读出来");
  if (!h.deps.empty()) require(h.deps[0].line == 3, "行号应该是 3，实际是 " + std::to_string(h.deps[0].line));
}

void header_accepts_two_dependencies_and_an_alias() {
  g_case = "header: 两条依赖 + as 别名";
  ++g_cases;
  const std::string text = dep("https://e.com/a/jsonkit") + "\n" +
                           dep("https://e.com/b/jsonkit", "as jsonkit2") + "\n";
  const thesis::ScriptHeader h = thesis::readScriptHeader(text, "t.ths");
  require(h.deps.size() == 2, "应该读出 2 条依赖");
  if (h.deps.size() != 2) return;
  // 两条地址最后一段同名，靠 `as` 区分 —— 这正是 `as` 存在的理由（设计稿 §3.3）。
  require(h.deps[0].key == "jsonkit", "第一条的键应该是 jsonkit，实际 " + h.deps[0].key);
  require(h.deps[1].key == "jsonkit2", "as 的键没生效，实际 " + h.deps[1].key);
  require(h.deps[1].explicitKey, "写了 as 应该标成显式键");
}

void header_rejects_every_broken_shape() {
  const std::string url = "https://e.com/a/lib";
  expectHeaderError("缺 rev", "#!dep " + url + " hash=" + kHash, "rev");
  expectHeaderError("缺 hash", "#!dep " + url + " rev=" + kRev, "hash");
  expectHeaderError("rev 不是 40 位", dep(url, "").substr(0, 0) + "#!dep " + url + " rev=deadbeef hash=" + kHash,
                    "40 位");
  expectHeaderError("hash 不是 sha256", "#!dep " + url + " rev=" + kRev + " hash=abc123", "sha256");
  // 大写十六进制：说明里那句话是「必须写成 sha256:<64 位十六进制>」。诊断**不**降级成
  // 「大小写错了」而不是「形状不对」—— 因为 `stripHashPrefix` 在形状那一层就拒了。
  expectHeaderError("hash 大写", "#!dep " + url + " rev=" + kRev +
                                      " hash=sha256:08BC0FA5E0FE299794F35C5F726F326E34BBB7C1174C982162C8C82F9A312042",
                    "sha256");
  expectHeaderError("未知键", dep(url, "version=1"), "不认识的键");
  expectHeaderError("registry", dep(url, "registry=x"), "注册表");
  expectHeaderError("#!dep 后面什么都没有", "#!dep", "什么也没有");
  expectHeaderError("#!dep 后面只有空格", "#!dep   ", "什么也没有");
  expectHeaderError("as 没值", dep(url, "as"), "键名");
  expectHeaderError("as 的键名不合法", dep(url, "as 1bad"), "不合法");
  expectHeaderError("同一个键两次", dep(url) + "\n" + dep(url), "两次");
  // 地址里带空格**无法表达**：空格是字段分隔符，所以 `#!dep /a b rev=…` 的第一个
  // 字段是 `/a`，而 `b` 会被当成一个不认识的字段（设计稿 §3.3 把这条写成了已知的
  // 限制：仓库放在没有空格的路径里）。这里断言的是那条实际会报出来的诊断。
  expectHeaderError("地址里有空格（不可表达）",
                    "#!dep https://e.com/a/b c rev=" + std::string(kRev) + " hash=" + kHash,
                    "不认识的字段");
}

void header_rejects_a_dep_after_the_header() {
  g_case = "header: 头部之外的 #!dep";
  ++g_cases;
  const std::string text = "fn main(out: Console) -> Unit\n  otherwise → ()\n\n" + dep("https://e.com/a/lib") + "\n";
  try {
    thesis::readScriptHeader(text, "t.ths");
    fail("函数之后的 #!dep 应该报 T0473，却解析成功了");
  } catch (const thesis::ThesisError &e) {
    require(e.code == thesis::DiagCode::ScriptDependency, "应该报 T0473");
    require(contains(e.message, "不在文件头部"), "诊断应该说明「不在文件头部」: " + e.message);
    require(e.line == 4, "行号应该是 4，实际是 " + std::to_string(e.line));
  }
}

void header_does_not_confuse_similar_words() {
  g_case = "header: #!deps / #!deposit 不是声明";
  ++g_cases;
  // 没有这条检查，`#!dependency …` 会被当成一条坏掉的声明，而不是普通注释。
  const thesis::ScriptHeader h =
      thesis::readScriptHeader("#!deps https://e.com/a/lib\n#!deposit\n", "t.ths");
  require(h.deps.empty(), "前缀相近的词不该被当成 #!dep");
}

void header_key_is_derived_like_thesis_add() {
  g_case = "header: 推键名的口径";
  ++g_cases;
  // 和 `thesis add` 的 `dependencyKey` 是同一口径（`cli.cpp`）。
  require(thesis::scriptDependencyKey("https://e.com/a/textkit") == "textkit", "普通地址");
  require(thesis::scriptDependencyKey("https://e.com/a/textkit.git") == "textkit", "去掉 .git");
  require(thesis::scriptDependencyKey("C:/tmp/my-lib/") == "my-lib", "尾部斜杠");
  require(thesis::scriptDependencyKey("lib") == "lib", "没有斜杠");
  // 开头是数字时要加前缀，否则它不是一个合法的标识符。
  require(thesis::scriptDependencyKey("https://e.com/9lives") == "dep_9lives", "数字开头");
}

/* ---------- 2. 端到端：一条命令跑起来 + 第二次不联网 ---------- */

void one_command_runs_a_script_with_a_declared_dependency() {
  g_case = "e2e: 一条命令跑起来";
  ++g_cases;
  if (!haveProgram("git")) {
    std::printf("  跳过:没找到 git\n");
    return;
  }
  Scratch scratch;
  const fs::path repo = makeDependencyRepo(scratch.path / "textkit");
  if (!commitAll(repo, "init")) {
    std::printf("  跳过:无法建立临时 git 仓库\n");
    return;
  }
  const std::string url = asUrl(repo);
  if (url.empty()) return;
  const std::string rev = headOf(repo);
  require(rev.size() == 40, "临时仓库的 HEAD 不是 40 位: " + rev);

  // 内容哈希：**不自己算**，直接问 `thesis add` —— 那是 rev / hash 的唯一来源，
  // 测试如果自己算一遍，算错了就两边一起错。
  scratch.path /= "project";
  fs::create_directories(scratch.path / "src");
  writeFile(scratch.path / "thesis.toml", "[package]\nname = \"probe\"\n");
  writeFile(scratch.path / "src/main.ths",
            "fn main(out: Console) -> Unit\n  intent \"探针。\"\n  otherwise → ()\n");
  std::error_code cwdError;
  const fs::path exe = fs::absolute(g_exe, cwdError).lexically_normal();
  const fs::path savedCwd = fs::current_path(cwdError);
  fs::current_path(scratch.path);
  const thesis::ProcResult addResult = thesis::captureProcess(exe.string(), {"add", url});
  fs::current_path(savedCwd);
  if (addResult.code != 0) {
    fail("thesis add 失败:\n" + addResult.stdoutText + addResult.stderrText);
    return;
  }
  const thesis::Manifest manifest = thesis::parseManifest(scratch.path / "thesis.toml");
  require(manifest.deps.size() == 1, "add 之后应该有 1 条依赖");
  if (manifest.deps.size() != 1) return;
  const thesis::Dependency &declared = manifest.deps[0].second;

  // 脚本：头部声明依赖，正文直接用它的**公开名字**（不写 import —— 设计稿 §5.1）。
  const fs::path script = scratch.path / "tool.ths";
  writeFile(script, scriptText("#!dep " + url + " rev=" + declared.rev + " hash=" + declared.hash,
                               "println(out, text_from_int(half(9) + triple(4)))"));

  // --- 一条命令跑起来 ---
  const Run run = runThesis({"run", script.string()});
  if (run.code != 0) {
    fail("run 失败（exit=" + std::to_string(run.code) + "）:\n" + run.stdoutText + run.stderrText);
    return;
  }
  // 4 + 12。这一行同时证明了：依赖被取到、被当包加载、它的 pub 函数进了脚本的名字表。
  require(contains(run.stdoutText, "16"), "程序输出应该是 16，实际:\n" + run.stdoutText);

  // --- 缓存落在哪 ---
  const fs::path cached = scratch.path / ".thesis" / "packages" / thesis::stripHashPrefix(declared.hash);
  require(fs::is_directory(cached), "第一次 run 之后缓存里应该有 " + cached.string());

  // --- 第二次运行不联网 ---
  //
  // 模拟断网：**把依赖仓库整个删掉**。任何真的去取件的路径都会在这一步失败；
  // 而 `run --offline` 跑通了，就只可能是命中了缓存（`T0471` 的语义保证它
  // 不会退回去试联网）。这比「拔网线」可复现得多，也是 4.2 验收③的同一手法。
  std::error_code ec;
  fs::remove_all(repo, ec);
  require(!fs::is_directory(repo, ec), "依赖仓库应该已经被删掉（模拟断网）");
  const Run again = runThesis({"run", "--offline", script.string()});
  if (again.code != 0) {
    fail("第二次 run --offline 失败（依赖本该命中缓存）:\n" + again.stdoutText + again.stderrText);
    return;
  }
  require(contains(again.stdoutText, "16"), "第二次运行的输出应该还是 16:\n" + again.stdoutText);

  // 不带 `--offline` 也一样：命中缓存就不该去联网（设计稿 §5 第 2 步）。
  const Run third = runThesis({"run", script.string()});
  require(third.code == 0, "第三次 run 失败（没写 --offline，仓库已删）:\n" + third.stderrText);
  require(contains(third.stdoutText, "16"), "第三次运行的输出应该还是 16");
}

void scripts_lists_dependencies_without_fetching() {
  g_case = "e2e: thesis scripts 只读头部";
  ++g_cases;
  if (!haveProgram("git")) {
    std::printf("  跳过:没找到 git\n");
    return;
  }
  Scratch scratch;
  const fs::path repo = makeDependencyRepo(scratch.path / "textkit");
  if (!commitAll(repo, "init")) {
    std::printf("  跳过:无法建立临时 git 仓库\n");
    return;
  }
  const std::string url = asUrl(repo);
  if (url.empty()) return;
  const std::string rev = headOf(repo);

  // 一个随便的哈希：`scripts` 不取件，所以它只该说「缺失」，不该去联网对口令。
  const std::string fakeHash =
      "sha256:1111111111111111111111111111111111111111111111111111111111111111";
  const fs::path script = scratch.path / "tool.ths";
  writeFile(script, scriptText("#!dep " + url + " rev=" + rev + " hash=" + fakeHash,
                               "println(out, \"never runs\")"));

  const Run listed = runThesis({"scripts", script.string()});
  require(listed.code == 0, "scripts 应该成功（它是查询，不是校验）:\n" + listed.stderrText);
  require(contains(listed.stdoutText, "textkit"), "输出里应该有依赖键 textkit:\n" + listed.stdoutText);
  require(contains(listed.stdoutText, "缺失"), "缓存里没有的东西应该标「缺失」:\n" + listed.stdoutText);
  // 关键：它**没有**去取件。取件会失败（哈希是假的），所以 `scripts` 成功本身
  // 就是「不取件」的证据；这里再确认缓存目录确实没被建出来。
  const fs::path cached = scratch.path / ".thesis" / "packages" / thesis::stripHashPrefix(fakeHash);
  std::error_code ec;
  require(!fs::is_directory(cached, ec), "scripts 不该往缓存里写东西");

  // `--offline` 在 scripts 上没有意义 —— 明确拒绝，不静默忽略。
  const Run refused = runThesis({"scripts", "--offline", script.string()});
  require(refused.code != 0, "scripts --offline 应该被拒绝");
  require(contains(refused.stderrText, "不接受 --offline"), "拒绝的理由要写清楚:\n" + refused.stderrText);
}

void a_broken_header_is_a_diagnostic_not_a_crash() {
  g_case = "e2e: 头部写错 → 带码的诊断";
  ++g_cases;
  Scratch scratch;
  // 三条反例，每条都要 `T0473`，且都走的是 `check`（不取件就能判定的那一层）。
  struct Bad {
    const char *name;
    std::string header;
    const char *want;
  };
  const std::vector<Bad> bad{
      {"缺 rev", "#!dep https://e.com/a/lib hash=sha256:" + std::string(64, 'a'), "rev"},
      {"缺 hash", "#!dep https://e.com/a/lib rev=" + std::string(kRev), "hash"},
      {"rev 太短", "#!dep https://e.com/a/lib rev=abc hash=sha256:" + std::string(64, 'a'), "40 位"},
  };
  for (size_t i = 0; i < bad.size(); ++i) {
    const fs::path script = scratch.path / ("bad" + std::to_string(i) + ".ths");
    writeFile(script, scriptText(bad[i].header, "()"));
    const Run r = runWithFormat({"check", script.string()}, "short");
    require(r.code != 0, std::string(bad[i].name) + "：check 应该失败");
    require(contains(r.stderrText, "T0473"),
            std::string(bad[i].name) + "：诊断里应该有 T0473，实际:\n" + r.stderrText);
    require(contains(r.stderrText, bad[i].want),
            std::string(bad[i].name) + "：诊断应该提到「" + bad[i].want + "」:\n" + r.stderrText);
  }
}

void offline_without_a_cache_reports_the_right_code() {
  g_case = "e2e: 离线且没缓存 → T0471";
  ++g_cases;
  Scratch scratch;
  // 哈希是一个真哈希的形状，但缓存里没有；地址指向一个不存在的地方 ——
  // 关键是 `--offline` 让工具**根本不去碰**那个地址。
  const std::string hash = "sha256:" + std::string(64, 'b');
  const fs::path script = scratch.path / "tool.ths";
  writeFile(script, scriptText("#!dep https://127.0.0.1:1/never/lib rev=" + std::string(kRev) +
                                   " hash=" + hash,
                               "()"));
  const Run r = runWithFormat({"run", "--offline", script.string()}, "short");
  require(r.code != 0, "离线 + 没缓存应该失败");
  require(contains(r.stderrText, "T0471"),
          "应该报 T0471（离线且没缓存），实际:\n" + r.stderrText);
}

void a_dependency_that_is_not_a_package_reports_t0474() {
  g_case = "e2e: 依赖不是包 → T0474";
  ++g_cases;
  if (!haveProgram("git")) {
    std::printf("  跳过:没找到 git\n");
    return;
  }
  Scratch scratch;
  // 一个真的 git 仓库，但**没有** src/main.ths。
  const fs::path repo = scratch.path / "notapkg";
  fs::create_directories(repo);
  writeFile(repo / "readme.txt", "这不是一个 thesis 包\n");
  if (!commitAll(repo, "init")) {
    std::printf("  跳过:无法建立临时 git 仓库\n");
    return;
  }
  const std::string url = asUrl(repo);
  if (url.empty()) return;
  const std::string rev = headOf(repo);

  // 先让 `thesis add` 把这个仓库取进**一个临时项目**的缓存，拿到真哈希。
  scratch.path /= "project";
  fs::create_directories(scratch.path / "src");
  writeFile(scratch.path / "thesis.toml", "[package]\nname = \"probe\"\n");
  writeFile(scratch.path / "src/main.ths",
            "fn main(out: Console) -> Unit\n  intent \"探针。\"\n  otherwise → ()\n");
  std::error_code cwdError;
  const fs::path exe = fs::absolute(g_exe, cwdError).lexically_normal();
  const fs::path savedCwd = fs::current_path(cwdError);
  fs::current_path(scratch.path);
  const thesis::ProcResult addResult = thesis::captureProcess(exe.string(), {"add", url});
  fs::current_path(savedCwd);
  if (addResult.code != 0) {
    fail("thesis add 失败:\n" + addResult.stdoutText + addResult.stderrText);
    return;
  }
  const thesis::Manifest manifest = thesis::parseManifest(scratch.path / "thesis.toml");
  if (manifest.deps.size() != 1) {
    fail("add 之后应该有 1 条依赖");
    return;
  }
  const thesis::Dependency &declared = manifest.deps[0].second;

  // 脚本放在**另一个**目录：缓存往上找不到 `project/.thesis` 之外的，于是它在
  // 自己的位置上重新取一次 —— 哈希对得上（同一个仓库），然后「不是包」这一步才
  // 会浮出来。这正是 `T0474` 要覆盖的场景。
  const fs::path elseWhere = scratch.path.parent_path() / (scratch.path.filename().string() + "-sol");
  fs::create_directories(elseWhere);
  const fs::path script = elseWhere / "tool.ths";
  writeFile(script, scriptText("#!dep " + url + " rev=" + declared.rev + " hash=" + declared.hash, "()"));
  const Run r = runWithFormat({"check", script.string()}, "short");
  require(r.code != 0, "依赖不是包时 check 应该失败");
  require(contains(r.stderrText, "T0474"),
          "应该报 T0474（依赖不是包），实际:\n" + r.stderrText);
  require(contains(r.stderrText, "src/main.ths"), "诊断应该指出缺的是 src/main.ths:\n" + r.stderrText);
  std::error_code ec;
  fs::remove_all(elseWhere, ec);
}

/// `thesis add --version <区间>`：从 tag 里挑满足区间的**最高**版本
/// （ROADMAP 4.2「版本求解」的第一步）。全程用本地 `git init` 的仓库，不联网。
void add_resolves_the_highest_matching_tag() {
  g_case = "e2e: add --version 从 tag 里挑最高版本";
  ++g_cases;
  Scratch scratch;
  const fs::path repo = makeDependencyRepo(scratch.path / "versioned");
  auto tagHead = [&](const std::string &tag) {
    thesis::captureProcess("git", {"-C", repo.string(), "-c", "user.name=thesis", "-c",
                                   "user.email=thesis@local", "commit", "--quiet", "--allow-empty",
                                   "-am", tag});
    thesis::captureProcess("git", {"-C", repo.string(), "tag", tag});
    std::string head = thesis::captureProcess("git", {"-C", repo.string(), "rev-parse", "HEAD"}).stdoutText;
    while (!head.empty() && (head.back() == '\n' || head.back() == '\r')) head.pop_back();
    return head;
  };
  if (!commitAll(repo, "first")) { fail("依赖仓库初始化失败"); return; }
  const std::string rev100 = tagHead("v1.0.0");
  const std::string rev120 = tagHead("v1.2.0");
  const std::string rev200 = tagHead("v2.0.0");

  std::error_code cwdError;
  const fs::path exe = fs::absolute(g_exe, cwdError).lexically_normal();
  const std::string url = asUrl(repo);
  auto appDir = [&](const char *name) {
    const fs::path dir = scratch.path / name;
    fs::create_directories(dir / "src");
    writeFile(dir / "thesis.toml", "[package]\nname = \"" + std::string(name) + "\"\n");
    writeFile(dir / "src/main.ths",
              "fn main(out: Console) -> Unit\n  intent \"探针。\"\n  otherwise → ()\n");
    return dir;
  };
  auto addWith = [&](const fs::path &dir, const std::string &range) {
    const fs::path saved = fs::current_path(cwdError);
    fs::current_path(dir);
    const thesis::ProcResult r =
        thesis::captureProcess(exe.string(), {"add", url, "--version", range});
    fs::current_path(saved);
    return r;
  };

  const fs::path caret = appDir("caret");
  const thesis::ProcResult ok = addWith(caret, "^1.0");
  if (ok.code != 0) { fail("add --version ^1.0 失败:\n" + ok.stderrText); return; }
  const thesis::Manifest manifest = thesis::parseManifest(caret / "thesis.toml");
  if (manifest.deps.size() != 1) { fail("应该有 1 条依赖"); return; }
  require(manifest.deps[0].second.rev == rev120,
          "^1.0 应该挑 v1.2.0（" + rev120 + "），实际 " + manifest.deps[0].second.rev);

  const fs::path major = appDir("major");
  if (addWith(major, "^2.0").code != 0) fail("add --version ^2.0 失败");
  require(thesis::parseManifest(major / "thesis.toml").deps[0].second.rev == rev200,
          "^2.0 应该挑 v2.0.0");

  const fs::path missing = appDir("missing");
  const thesis::ProcResult none = addWith(missing, "^3.0");
  require(none.code != 0, "没有满足的版本时 add 应该失败");
  require(contains(none.stderrText, "没有满足"), "诊断应该说清是没有满足的版本:\n" + none.stderrText);
  require(contains(none.stderrText, "v2.0.0"), "诊断应该列出已有的 tag:\n" + none.stderrText);

  const fs::path tidy = appDir("tidy");
  if (addWith(tidy, "~1.0").code != 0) fail("add --version ~1.0 失败");
  require(thesis::parseManifest(tidy / "thesis.toml").deps[0].second.rev == rev100,
          "~1.0 应该挑 v1.0.0（<1.1.0），实际 " +
              thesis::parseManifest(tidy / "thesis.toml").deps[0].second.rev);
}

void a_plain_file_still_works_unchanged() {
  g_case = "e2e: 没有 #!dep 的文件走老路径";
  ++g_cases;
  Scratch scratch;
  const fs::path plain = scratch.path / "plain.ths";
  writeFile(plain,
            "fn main(out: Console) -> Unit\n"
            "  intent \"没有依赖声明。\"\n"
            "  otherwise → println(out, \"plain\")\n");
  // 老路径一个字都不该变：`check` 过、`run` 出那句 plain、`scripts` 说没有依赖。
  const Run checked = runThesis({"check", plain.string()});
  require(checked.code == 0, "普通文件 check 应该通过:\n" + checked.stderrText);
  const Run ran = runThesis({"run", plain.string()});
  require(ran.code == 0, "普通文件 run 应该通过:\n" + ran.stderrText);
  require(contains(ran.stdoutText, "plain"), "输出应该是 plain:\n" + ran.stdoutText);
  const Run listed = runThesis({"scripts", plain.string()});
  require(listed.code == 0, "scripts 对普通文件应该成功");
  require(contains(listed.stdoutText, "没有脚本头依赖"), "应该说是「没有脚本头依赖」:\n" + listed.stdoutText);
}

void help_mentions_the_script_path() {
  g_case = "e2e: --help 提到 scripts 与 #!dep";
  ++g_cases;
  const Run help = runThesis({"--help"});
  require(help.code == 0, "--help 应该成功");
  require(contains(help.stdoutText, "scripts"), "--help 里应该有 scripts 命令");
  require(contains(help.stdoutText, "#!dep"), "--help 里应该提到 #!dep");
  require(contains(help.stdoutText, "run  --offline"), "--help 里应该有 run --offline 的示例");
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::printf("用法: script_tests <thesis 可执行文件路径>\n");
    return 2;
  }
  g_exe = argv[1];

  header_accepts_a_minimal_dependency();
  header_accepts_a_crlf_file_and_a_bom();
  header_accepts_comments_and_blank_lines_around_it();
  header_accepts_two_dependencies_and_an_alias();
  header_rejects_every_broken_shape();
  header_rejects_a_dep_after_the_header();
  header_does_not_confuse_similar_words();
  header_key_is_derived_like_thesis_add();

  one_command_runs_a_script_with_a_declared_dependency();
  scripts_lists_dependencies_without_fetching();
  a_broken_header_is_a_diagnostic_not_a_crash();
  offline_without_a_cache_reports_the_right_code();
  a_dependency_that_is_not_a_package_reports_t0474();
  add_resolves_the_highest_matching_tag();
  a_plain_file_still_works_unchanged();
  help_mentions_the_script_path();

  if (g_failures) {
    std::printf("%d 个失败 / %d 个用例\n", g_failures, g_cases);
    return 1;
  }
  std::printf("script 自证：%d 个用例全部通过\n", g_cases);
  return 0;
}
