// 5.5 供应链：公开签名 → 能力集合、path 包图，以及 `thesis audit` /
// `thesis add` 升级提示的端到端行为。
//
// 分两层，和 `package_tests` 一个形状：
//   1. **进程内**：`collectCapabilities` 只看公开 `fn` 的顶层形参；
//      `resolveAuditGraph` 走 path 依赖、去重、越界。不需要 git。
//   2. **起真可执行文件**：path 依赖的 audit 不需要 git；git 升级用例用本地
//      `git init` 的临时仓库（v1 只有 `Fs`，v2 新增 `Net`）。git 不在 PATH 上时
//      跳过 —— 环境问题不该让测试失败。
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "thesis/error.h"
#include "thesis/package.h"
#include "thesis/run.h"
#include "thesis/supply.h"
#include "thesis/toolchain.h"

namespace fs = std::filesystem;

namespace {

int g_failures = 0;
int g_cases = 0;
std::string g_case;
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

Run runThesis(const std::vector<std::string> &args) {
  Run out;
  const thesis::ProcResult r = thesis::captureProcess(g_exe, args);
  out.stdoutText = normalize(r.stdoutText);
  out.stderrText = normalize(r.stderrText);
  out.code = r.code;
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

struct Scratch {
  fs::path path;
  Scratch() {
    std::error_code ec;
    for (int attempt = 0; attempt < 64; ++attempt) {
      path = fs::temp_directory_path(ec) /
             ("thesis-supplytest-" + std::to_string(std::random_device{}()) + "-" +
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

const thesis::CapabilityUse *findUse(const thesis::CapabilitySet &caps, const std::string &capability,
                                     const std::string &symbol) {
  for (const thesis::CapabilityUse &use : caps.uses) {
    if (use.capability == capability && use.symbol == symbol) return &use;
  }
  return nullptr;
}

/* ---------- 1. 进程内：公开签名 → 能力 ---------- */

void only_public_functions_count() {
  g_case = "capabilities: only public signature parameters";
  ++g_cases;
  const std::string source =
      "pub fn read_all(fs: Fs) -> Unit\n"
      "  intent \"读一个文件\"\n"
      "  otherwise → ()\n"
      "\n"
      "pub fn ping(net: Net) -> Unit\n"
      "  intent \"抓一次网络\"\n"
      "  otherwise → ()\n"
      "\n"
      "pub fn pure(n: Int) -> Int\n"
      "  intent \"原样返回\"\n"
      "  otherwise → n\n"
      "\n"
      "fn hidden(fs: Fs) -> Unit\n"
      "  intent \"私有函数\"\n"
      "  otherwise → ()\n";
  thesis::Compiled compiled = thesis::compileFrontend(source, "cap.ths");
  const thesis::CapabilitySet caps = thesis::collectCapabilities(compiled.program);
  const std::vector<std::string> names = thesis::capabilityNames(caps);
  require(names == std::vector<std::string>({"Fs", "Net"}),
          "能力集合不对（公开函数里应当只有 Fs、Net）");
  require(findUse(caps, "Fs", "read_all") != nullptr, "Fs 的证据里没有 read_all");
  require(findUse(caps, "Net", "ping") != nullptr, "Net 的证据里没有 ping");
  require(findUse(caps, "Fs", "hidden") == nullptr, "私有函数 hidden 不该进公开能力");
  const thesis::CapabilityUse *use = findUse(caps, "Fs", "read_all");
  require(use != nullptr && use->signature == "pub fn read_all(fs: Fs) -> Unit",
          "证据签名不对: " + (use == nullptr ? std::string("<missing>") : use->signature));
}

void old_convention_exports_everything() {
  g_case = "capabilities: no pub means everything is exported";
  ++g_cases;
  const std::string source =
      "fn main(out: Console) -> Unit\n"
      "  intent \"入口\"\n"
      "  otherwise → ()\n";
  thesis::Compiled compiled = thesis::compileFrontend(source, "main.ths");
  const thesis::CapabilitySet caps = thesis::collectCapabilities(compiled.program);
  require(thesis::capabilityNames(caps) == std::vector<std::string>({"Console"}),
          "没有 pub 时 main 的 Console 应该被导出");
  const thesis::CapabilityUse *use = findUse(caps, "Console", "main");
  require(use != nullptr && use->signature == "fn main(out: Console) -> Unit",
          "旧约定的签名文本不对");
}

void duplicate_capability_parameter_is_one_evidence() {
  g_case = "capabilities: duplicate capability params dedupe";
  ++g_cases;
  const std::string source =
      "pub fn two(a: Fs, b: Fs) -> Unit\n"
      "  intent \"两个 Fs 形参\"\n"
      "  otherwise → ()\n";
  thesis::Compiled compiled = thesis::compileFrontend(source, "two.ths");
  const thesis::CapabilitySet caps = thesis::collectCapabilities(compiled.program);
  require(caps.uses.size() == 1, "同一个函数的同一个能力应当只留一条证据");
}

/* ---------- 2. 进程内：path 包图 ---------- */

void audit_graph_walks_path_dependencies() {
  g_case = "graph: path dependencies, direct + transitive, dedupe";
  ++g_cases;
  Scratch scratch;
  const fs::path app = scratch.path / "app";
  const fs::path shared = scratch.path / "shared";
  const fs::path nested = shared / "vendor" / "nested";
  writeFile(app / "thesis.toml",
            "[package]\nname = \"github.com/test/app\"\nedition = \"2027\"\n\n"
            "[dependencies]\nshared = \"../shared\"\nnested_direct = \"../shared/vendor/nested\"\n");
  writeFile(app / "src/main.ths", "fn main() -> Unit\n  otherwise → ()\n");
  writeFile(shared / "thesis.toml",
            "[package]\nname = \"github.com/test/shared\"\nedition = \"2027\"\n\n"
            "[dependencies]\nnested = \"vendor/nested\"\n");
  writeFile(shared / "src/main.ths", "fn main() -> Unit\n  otherwise → ()\n");
  writeFile(nested / "thesis.toml", "[package]\nname = \"github.com/test/nested\"\nedition = \"2027\"\n");
  writeFile(nested / "src/main.ths", "fn main() -> Unit\n  otherwise → ()\n");

  const std::vector<thesis::AuditNode> nodes = thesis::resolveAuditGraph(app, app);
  require(nodes.size() == 3, "包图应当有 3 个包（root + shared + nested），实际 " +
                                 std::to_string(nodes.size()));
  if (nodes.size() != 3) return;
  require(nodes[0].isRoot && nodes[0].location == ".", "根包节点不对");
  require(nodes[1].key == "shared" && nodes[1].source == "path" && nodes[1].direct,
          "shared 应当是直接 path 依赖");
  require(nodes[1].location == "../shared", "shared 的 location 不对: " + nodes[1].location);
  // nested 先作为 shared 的传递依赖被发现，随后 nested_direct 把它标记为直接。
  const auto found = std::find_if(nodes.begin(), nodes.end(),
                                  [](const thesis::AuditNode &n) { return n.key == "nested"; });
  require(found != nodes.end(), "nested 没进包图");
  require(found != nodes.end() && found->direct, "既直接又传递的包应当标记为直接");
  require(!nodes[1].rev.size(), "path 依赖不该有 rev");
}

void audit_graph_rejects_escaping_path() {
  g_case = "graph: path dependency outside the workspace is rejected";
  ++g_cases;
  Scratch scratch;
  const fs::path app = scratch.path / "app";
  writeFile(app / "thesis.toml",
            "[package]\nname = \"github.com/test/app\"\nedition = \"2027\"\n\n"
            "[dependencies]\nout = \"../../outside\"\n");
  writeFile(app / "src/main.ths", "fn main() -> Unit\n  otherwise → ()\n");
  bool rejected = false;
  try {
    thesis::resolveAuditGraph(app, app);
  } catch (const thesis::ThesisError &e) {
    rejected = contains(e.message, "越界");
  }
  require(rejected, "越界的 path 依赖应当被拒绝");
}

/* ---------- 3. 端到端：path 依赖的 audit（不需要 git） ---------- */

void audit_lists_path_dependency_capabilities() {
  g_case = "commands: audit path dependency (human + json)";
  ++g_cases;
  Scratch scratch;
  const fs::path app = scratch.path / "app";
  const fs::path lib = scratch.path / "lib";
  writeFile(app / "thesis.toml",
            "[package]\nname = \"github.com/test/app\"\nedition = \"2027\"\n\n"
            "[dependencies]\nlib = \"../lib\"\n");
  writeFile(app / "src/main.ths",
            "fn main() -> Unit\n"
            "  intent \"入口\"\n"
            "  otherwise → ()\n");
  writeFile(lib / "thesis.toml", "[package]\nname = \"github.com/test/lib\"\nedition = \"2027\"\n");
  writeFile(lib / "src/main.ths",
            "pub fn read_all(fs: Fs) -> Option<Text>\n"
            "  intent \"读一个文件\"\n"
            "  otherwise → None()\n");

  const Run human = runThesis({"audit", app.string()});
  if (human.code != 0) fail("audit 失败:\n" + human.stdoutText + human.stderrText);
  require(contains(human.stdoutText, "root"), "人读输出里没有 root");
  require(contains(human.stdoutText, "直接依赖"), "人读输出里没有直接依赖");
  require(contains(human.stdoutText, "Fs"), "人读输出里没有 Fs");
  require(contains(human.stdoutText, "read_all"), "人读输出里没有证据函数 read_all");
  require(!contains(human.stdoutText, "Net"), "还没有 Net，却列出了 Net");
  require(contains(human.stdoutText, "合计 1 项能力：Fs"), "合计不对:\n" + human.stdoutText);

  const Run machine = runThesis({"audit", app.string(), "--format=json"});
  if (machine.code != 0) fail("audit --format=json 失败:\n" + machine.stderrText);
  require(contains(machine.stdoutText, "\"schema_version\":1"), "JSON 里没有 schema_version");
  require(contains(machine.stdoutText, "\"root\":{\"name\":\"github.com/test/app\""),
          "JSON 的 root 不对:\n" + machine.stdoutText);
  require(contains(machine.stdoutText, "\"key\":\"lib\""), "JSON 里没有依赖键 lib");
  require(contains(machine.stdoutText, "\"source\":\"path\""), "JSON 里的 source 不是 path");
  require(contains(machine.stdoutText, "\"direct\":true"), "JSON 里 direct 不是 true");
  require(contains(machine.stdoutText,
                   "\"capabilities\":[{\"name\":\"Fs\",\"required_by\":[{\"symbol\":\"read_all\","
                   "\"signature\":\"pub fn read_all(fs: Fs) -> Option<Text>\"}]}]"),
          "JSON 的能力证据不对:\n" + machine.stdoutText);
  require(contains(machine.stdoutText, "\"total_capabilities\":[\"Fs\"]"),
          "JSON 的 total_capabilities 不对:\n" + machine.stdoutText);
}

/* ---------- 4. 端到端：git 升级提示 ---------- */

bool initGitRepo(const fs::path &dir) {
  const auto git = [&](const std::vector<std::string> &args) {
    std::vector<std::string> full = {"-C", dir.string()};
    for (const std::string &a : args) full.push_back(a);
    const thesis::ProcResult r = thesis::captureProcess("git", full);
    if (r.code != 0)
      std::printf("  git %s -> %lld\n    %s\n", args.empty() ? "" : args[0].c_str(),
                  static_cast<long long>(r.code), r.stderrText.c_str());
    return r.code == 0;
  };
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) return false;
  if (!git({"init", "--quiet"})) return false;
  if (!git({"config", "user.email", "supply@thesis.invalid"})) return false;
  if (!git({"config", "user.name", "thesis-test"})) return false;
  git({"config", "commit.gpgsign", "false"});
  return true;
}

bool commitAll(const fs::path &dir, const std::string &message) {
  const auto git = [&](const std::vector<std::string> &args) {
    std::vector<std::string> full = {"-C", dir.string()};
    for (const std::string &a : args) full.push_back(a);
    const thesis::ProcResult r = thesis::captureProcess("git", full);
    if (r.code != 0)
      std::printf("  git %s -> %lld\n    %s\n", args.empty() ? "" : args[0].c_str(),
                  static_cast<long long>(r.code), r.stderrText.c_str());
    return r.code == 0;
  };
  return git({"add", "-A"}) && git({"commit", "--quiet", "--no-verify", "-m", message});
}

std::string headOf(const fs::path &dir) {
  const thesis::ProcResult r = thesis::captureProcess("git", {"-C", dir.string(), "rev-parse", "HEAD"});
  std::string text = normalize(r.stdoutText);
  while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.pop_back();
  return r.code == 0 ? text : std::string();
}

void writeLibV1(const fs::path &dir) {
  writeFile(dir / "thesis.toml", "[package]\nname = \"github.com/test/lib\"\nedition = \"2027\"\n");
  writeFile(dir / "src/main.ths",
            "pub fn read_all(fs: Fs) -> Unit\n"
            "  intent \"读一个文件\"\n"
            "  otherwise → ()\n");
}

void writeLibV2(const fs::path &dir) {
  writeLibV1(dir);
  writeFile(dir / "src/main.ths",
            "pub fn read_all(fs: Fs) -> Unit\n"
            "  intent \"读一个文件\"\n"
            "  otherwise → ()\n"
            "\n"
            "pub fn fetch(net: Net) -> Unit\n"
            "  intent \"抓一次网络\"\n"
            "  otherwise → ()\n");
}

void writeLibV3(const fs::path &dir) {
  writeLibV2(dir);
  writeFile(dir / "src/main.ths",
            "pub fn read_all(fs: Fs) -> Unit\n"
            "  intent \"读一个文件\"\n"
            "  otherwise → ()\n"
            "\n"
            "pub fn fetch(net: Net) -> Unit\n"
            "  intent \"抓一次网络\"\n"
            "  otherwise → ()\n"
            "\n"
            "pub fn write_all(fs: Fs, path: Text) -> Unit\n"
            "  intent \"写一个文件\"\n"
            "  otherwise → ()\n");
}

void writeApp(const fs::path &dir) {
  writeFile(dir / "thesis.toml", "[package]\nname = \"github.com/test/app\"\nedition = \"2027\"\n");
  writeFile(dir / "src/main.ths", "fn main() -> Unit\n  intent \"入口\"\n  otherwise → ()\n");
}

/// `thesis add` 用当前目录的项目；`captureProcess` 不接工作目录，所以换本进程的
/// 当前目录再换回来（和 `package_tests` 同一手法）。
struct CwdRun {
  fs::path exe;
  fs::path saved;
  bool ok = false;

  CwdRun() {
    std::error_code ec;
    exe = fs::absolute(g_exe, ec).lexically_normal();
    saved = fs::current_path(ec);
    ok = !ec;
  }
  ~CwdRun() {
    std::error_code ec;
    fs::current_path(saved, ec);
  }
  Run in(const fs::path &cwd, const std::vector<std::string> &args) {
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
    fs::current_path(saved, ec);
    return out;
  }
};

void git_upgrade_reports_only_new_capabilities() {
  g_case = "commands: add upgrade reports added Net, not a false positive";
  ++g_cases;
  if (!haveProgram("git")) {
    std::printf("  跳过:没找到 git\n");
    return;
  }
  Scratch scratch;
  const fs::path repo = scratch.path / "dep";
  if (!initGitRepo(repo)) {
    std::printf("  跳过:无法建立临时 git 仓库\n");
    return;
  }
  writeLibV1(repo);
  if (!commitAll(repo, "v1")) return;
  const std::string v1 = headOf(repo);
  writeLibV2(repo);
  if (!commitAll(repo, "v2")) return;
  const std::string v2 = headOf(repo);
  writeLibV3(repo);
  if (!commitAll(repo, "v3")) return;
  const std::string v3 = headOf(repo);
  if (v1.empty() || v2.empty() || v3.empty()) {
    fail("读不到提交号");
    return;
  }

  const fs::path app = scratch.path / "app";
  writeApp(app);
  const std::string url = fs::absolute(repo).generic_string();
  CwdRun cwd;

  const Run first = cwd.in(app, {"add", url, "--rev=" + v1});
  if (first.code != 0) {
    fail("首次 add 失败:\n" + first.stdoutText + first.stderrText);
    return;
  }

  // audit：v1 只有 Fs。
  const Run audit1 = runThesis({"audit", app.string()});
  require(audit1.code == 0, "audit v1 失败:\n" + audit1.stderrText);
  require(contains(audit1.stdoutText, "Fs") && contains(audit1.stdoutText, "read_all"),
          "audit v1 没有列出 Fs ← read_all:\n" + audit1.stdoutText);
  require(!contains(audit1.stdoutText, "Net"), "audit v1 列出了 Net");

  const Run json1 = runThesis({"audit", app.string(), "--format=json"});
  require(contains(json1.stdoutText, "\"total_capabilities\":[\"Fs\"]"),
          "audit v1 的 JSON 能力集合不对:\n" + json1.stdoutText);
  require(contains(json1.stdoutText, "\"key\":\"dep\"") && contains(json1.stdoutText, "\"source\":\"git\""),
          "audit v1 的 JSON 依赖字段不对:\n" + json1.stdoutText);

  // 升级到 v2：新增 Net，明确提示，但不阻断。
  const Run second = cwd.in(app, {"add", url, "--rev=" + v2});
  require(second.code == 0, "升级到 v2 失败:\n" + second.stdoutText + second.stderrText);
  require(contains(second.stdoutText, "新增能力"), "升级到 v2 没有「新增能力」:\n" + second.stdoutText);
  require(contains(second.stdoutText, "Net"), "升级到 v2 没有提到 Net:\n" + second.stdoutText);
  require(contains(second.stdoutText, "fetch"), "升级到 v2 没有证据函数 fetch:\n" + second.stdoutText);
  require(contains(second.stdoutText, "不阻断"), "升级提示没有说不阻断:\n" + second.stdoutText);
  require(!contains(second.stdoutText, "Fs  ←"), "v1 已有的 Fs 被当成新增了:\n" + second.stdoutText);

  const Run audit2 = runThesis({"audit", app.string()});
  require(contains(audit2.stdoutText, "Net"), "audit v2 没有列出 Net:\n" + audit2.stdoutText);

  // 升级到 v3：只多了另一个 Fs 函数，能力集合没有新增 —— 不应误报。
  const Run third = cwd.in(app, {"add", url, "--rev=" + v3});
  require(third.code == 0, "升级到 v3 失败:\n" + third.stdoutText + third.stderrText);
  require(!contains(third.stdoutText, "新增能力"), "v3 没有新增能力，却报了「新增能力」:\n" + third.stdoutText);
  require(contains(third.stdoutText, "没有新增"), "v3 没有说明「没有新增」:\n" + third.stdoutText);
}

void git_upgrade_without_old_cache_says_it_cannot_compare() {
  g_case = "commands: add upgrade with missing old cache says it cannot compare";
  ++g_cases;
  if (!haveProgram("git")) {
    std::printf("  跳过:没找到 git\n");
    return;
  }
  Scratch scratch;
  const fs::path repo = scratch.path / "dep";
  if (!initGitRepo(repo)) {
    std::printf("  跳过:无法建立临时 git 仓库\n");
    return;
  }
  writeLibV1(repo);
  if (!commitAll(repo, "v1")) return;
  const std::string v1 = headOf(repo);
  writeLibV2(repo);
  if (!commitAll(repo, "v2")) return;
  const std::string v2 = headOf(repo);
  if (v1.empty() || v2.empty()) {
    fail("读不到提交号");
    return;
  }

  const fs::path app = scratch.path / "app";
  writeApp(app);
  const std::string url = fs::absolute(repo).generic_string();
  CwdRun cwd;
  const Run first = cwd.in(app, {"add", url, "--rev=" + v1});
  if (first.code != 0) {
    fail("首次 add 失败:\n" + first.stdoutText + first.stderrText);
    return;
  }

  // 删掉旧版本的缓存目录：新版本还能取，但旧能力无从比较。
  const thesis::Manifest manifest = thesis::parseManifest(app / "thesis.toml");
  require(manifest.deps.size() == 1, "add 之后 manifest 里没有依赖");
  if (manifest.deps.empty()) return;
  const std::string oldHash = manifest.deps[0].second.hash;
  std::error_code ec;
  fs::remove_all(app / ".thesis" / "packages" / thesis::stripHashPrefix(oldHash), ec);
  require(!fs::is_directory(app / ".thesis" / "packages" / thesis::stripHashPrefix(oldHash), ec),
          "没能删掉旧版本的缓存");

  const Run second = cwd.in(app, {"add", url, "--rev=" + v2});
  require(second.code == 0, "旧缓存缺失时 add 被阻断了:\n" + second.stdoutText + second.stderrText);
  require(contains(second.stdoutText, "无法比较旧版本能力"),
          "旧缓存缺失时没有明确说无法比较:\n" + second.stdoutText);
}

void usage_lists_audit() {
  g_case = "commands: usage lists audit";
  ++g_cases;
  const Run help = runThesis({"--help"});
  require(help.code == 0, "--help 的退出码不是 0");
  require(contains(help.stdoutText, "audit"), "--help 里没有 audit");
  require(contains(help.stdoutText, "--format=json"), "--help 里没有 audit 的 JSON 形态");
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::printf("用法: supply_tests <thesis 可执行文件路径>\n");
    return 2;
  }
  g_exe = argv[1];

  try {
    only_public_functions_count();
    old_convention_exports_everything();
    duplicate_capability_parameter_is_one_evidence();
    audit_graph_walks_path_dependencies();
    audit_graph_rejects_escaping_path();
    audit_lists_path_dependency_capabilities();
    git_upgrade_reports_only_new_capabilities();
    git_upgrade_without_old_cache_says_it_cannot_compare();
    usage_lists_audit();
  } catch (const thesis::ThesisError &e) {
    std::fprintf(stderr, "ThesisError: %s\n", e.message.c_str());
    return 2;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "std::exception: %s\n", e.what());
    return 2;
  }

  if (g_failures == 0) {
    std::printf("供应链测试通过（%d 组）\n", g_cases);
    return 0;
  }
  std::printf("%d 处失败\n", g_failures);
  return 1;
}
