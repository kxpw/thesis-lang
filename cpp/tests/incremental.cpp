// ROADMAP 6.8 增量编译：按包构建的端到端验收。
//
// 夹具是自己写的两包项目（`app` 依赖 `lib`），放在临时目录里 —— 测试会改源码，
// 不能碰仓库里的 fixtures。每个用例一个独立临时目录 + 独立缓存目录，
// 互不影响，也不往用户的 `%LOCALAPPDATA%\thesis\cache` 里写东西。
//
// 断言分三层：
//   1. `build --stats` 的命中/未命中行 —— 这是「哪个包重编了」的可观测面；
//   2. 可执行文件的输出 —— 增量产物必须和新源码一致，不能是旧结论；
//   3. 目标文件字节 —— 热缓存复用下来的 `.obj` 和全量构建产出的同名 `.obj`
//      逐字节相同。exe 不比较字节：COFF 头里有时间戳，链接器的输出本来就不是
//      「内容寻址」的；比较中间产物是这里写清的口径。
//
// 没装 clang 时整组跳过（和 package_tests 一个规矩：环境问题不该看起来像代码错了）。
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "thesis/toolchain.h"

namespace fs = std::filesystem;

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

std::string readFile(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void writeFile(const fs::path &path, const std::string &bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

void setEnv(const char *name, const std::string &value) {
#ifdef _WIN32
  SetEnvironmentVariableA(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

void unsetEnv(const char *name) {
#ifdef _WIN32
  SetEnvironmentVariableA(name, nullptr);
#else
  unsetenv(name);
#endif
}

/// 一个用完就删的临时目录。
struct Scratch {
  fs::path path;
  Scratch() {
    std::error_code ec;
    for (int attempt = 0; attempt < 64; ++attempt) {
      path = fs::temp_directory_path(ec) /
             ("thesis-incr-" + std::to_string(std::random_device{}()) + "-" +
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

struct Run {
  std::string stdoutText;
  std::string stderrText;
  int64_t code = -1;
};

Run runThesis(const std::vector<std::string> &args) {
  std::vector<std::string> full = {g_exe};
  for (const std::string &a : args) full.push_back(a);
  const thesis::ProcResult r =
      thesis::captureProcess(full[0], std::vector<std::string>(full.begin() + 1, full.end()));
  Run out;
  out.stdoutText = r.stdoutText;
  out.stderrText = r.stderrText;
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

bool haveClang() {
  if (const char *env = std::getenv("THESIS_LLVM_BIN")) {
    std::string name = std::string(env) + "/clang";
#ifdef _WIN32
    name += ".exe";
#endif
    FILE *probe = std::fopen(name.c_str(), "rb");
    if (probe != nullptr) {
      std::fclose(probe);
      return true;
    }
  }
  return haveProgram("clang");
}

/// 缓存目录的 RAII：用例里切换、退出时恢复，避免影响同一进程里的下一个用例。
struct CacheEnv {
  bool hadCacheDir = false;
  std::string previousDir;
  bool hadCacheSwitch = false;
  std::string previousSwitch;

  explicit CacheEnv(const fs::path &dir) {
    if (const char *value = std::getenv("THESIS_CACHE_DIR")) {
      hadCacheDir = true;
      previousDir = value;
    }
    if (const char *value = std::getenv("THESIS_CACHE")) {
      hadCacheSwitch = true;
      previousSwitch = value;
    }
    setEnv("THESIS_CACHE_DIR", dir.string());
    unsetEnv("THESIS_CACHE");
  }
  ~CacheEnv() {
    if (hadCacheDir) setEnv("THESIS_CACHE_DIR", previousDir);
    else unsetEnv("THESIS_CACHE_DIR");
    if (hadCacheSwitch) setEnv("THESIS_CACHE", previousSwitch);
    else unsetEnv("THESIS_CACHE");
  }
};

/* ---------- 夹具 ---------- */

const char *kLibManifest = "[package]\nname = \"lib\"\n";
const char *kAppManifest = "[package]\nname = \"app\"\n\n[dependencies]\nlib = \"../lib\"\n";
const char *kMainSource =
    "fn main(out: Console) -> Unit\n"
    "  intent \"入口：打印 bump(41)。\"\n"
    "  otherwise → println(out, bump(41))\n";

std::string libSource(const std::string &body, const std::string &signature = "fn bump(x: Int) -> Int") {
  return signature + "\n  intent \"加一。\"\n  otherwise → " + body + "\n";
}

struct Project {
  fs::path root;
  fs::path app;
  fs::path lib;
  fs::path cache;

  explicit Project(const fs::path &scratch)
      : root(scratch), app(scratch / "app"), lib(scratch / "lib"), cache(scratch / "cache") {
    writeFile(lib / "thesis.toml", kLibManifest);
    writeFile(lib / "src/main.ths", libSource("x + 1"));
    writeFile(app / "thesis.toml", kAppManifest);
    writeFile(app / "src/main.ths", kMainSource);
  }

  fs::path executable() const {
    fs::path out = app / "build" / "app";
#ifdef _WIN32
    out += ".exe";
#endif
    return out;
  }
};

/// `build --stats` 的一行：`包   <名字>   命中/未命中`。返回 false 表示没找到。
bool statsLine(const std::string &text, const std::string &package, bool &hit) {
  const std::string needle = "包   " + package;
  size_t at = text.find(needle);
  if (at == std::string::npos) return false;
  const size_t end = text.find('\n', at);
  const std::string line =
      text.substr(at, end == std::string::npos ? std::string::npos : end - at);
  hit = contains(line, "命中") && !contains(line, "未命中");
  return true;
}

struct BuildOutput {
  Run run;
  bool statsLine(const std::string &package, bool &hit) const {
    return ::statsLine(run.stdoutText, package, hit);
  }
};

BuildOutput build(const Project &project) {
  BuildOutput out;
  out.run = runThesis({"build", project.app.string(), "--stats"});
  return out;
}

/// 单包项目没有 `Project` 结构（它是多包夹具的），这里直接跑一条 build。
BuildOutput buildRoot(const fs::path &root) {
  BuildOutput out;
  out.run = runThesis({"build", root.string(), "--stats"});
  return out;
}

void requireHit(const BuildOutput &output, const std::string &package, bool expected) {
  bool hit = false;
  const bool found = output.statsLine(package, hit);
  require(found, "build --stats 里没有包 " + package + " 的行：\n" + output.run.stdoutText +
                     output.run.stderrText);
  if (found) require(hit == expected, "包 " + package + " 的命中状态不对（期望" +
                                          (expected ? "命中" : "未命中") + "）");
}

std::string runExecutable(const Project &project) {
  const thesis::ProcResult r = thesis::captureProcess(project.executable().string(), {});
  if (r.code != 0) {
    fail("可执行文件退出码 " + std::to_string(r.code) + "：" + r.stderrText);
    return {};
  }
  // 程序的标准输出走 Windows 文本模式，`\n` 会变成 `\r\n`。这里归一化，
  // 断言只关心日志内容本身（和 4.2 清单哈希对换行的处理一个道理）。
  std::string text = r.stdoutText;
  std::string normalized;
  normalized.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
    normalized += text[i];
  }
  return normalized;
}

/// 缓存目录里的目标文件：名字 → 字节。名字是 `pkg-<key>.obj`，键就是包缓存键。
std::map<std::string, std::string> cachedObjects(const fs::path &cache) {
  std::map<std::string, std::string> out;
  std::error_code ec;
  if (!fs::is_directory(cache, ec)) return out;
  for (const fs::directory_entry &entry : fs::directory_iterator(cache, ec)) {
    if (entry.path().extension() != ".obj") continue;
    out.emplace(entry.path().filename().string(), readFile(entry.path()));
  }
  return out;
}

/* ---------- 用例 ---------- */

void full_then_incremental_hits() {
  g_case = "增量：第一次全建，第二次全命中";
  ++g_cases;
  Scratch scratch;
  Project project(scratch.path);
  CacheEnv cache(project.cache);

  BuildOutput first = build(project);
  require(first.run.code == 0, "第一次 build 失败：" + first.run.stderrText);
  requireHit(first, "lib", false);
  requireHit(first, "app", false);
  require(runExecutable(project) == "42\n", "第一次构建的程序输出不对");

  BuildOutput second = build(project);
  require(second.run.code == 0, "第二次 build 失败：" + second.run.stderrText);
  requireHit(second, "lib", true);
  requireHit(second, "app", true);
  require(contains(second.run.stdoutText, "2/2 个包"), "没有报出 2/2 命中");
}

void body_change_rebuilds_only_that_package() {
  g_case = "增量：改 lib 的函数体只重编 lib";
  ++g_cases;
  Scratch scratch;
  Project project(scratch.path);
  CacheEnv cache(project.cache);

  require(build(project).run.code == 0, "首次 build 失败");
  // 只改函数体：签名、符号、接口都不变。
  writeFile(project.lib / "src/main.ths", libSource("x + 2"));

  BuildOutput after = build(project);
  require(after.run.code == 0, "改函数体后 build 失败：" + after.run.stderrText);
  requireHit(after, "lib", false);
  requireHit(after, "app", true);
  require(runExecutable(project) == "43\n", "改函数体后程序输出不对（用的是旧的 lib？）");
}

void signature_change_propagates() {
  g_case = "增量：改 lib 的接口（默认值）连带重编 app";
  ++g_cases;
  Scratch scratch;
  Project project(scratch.path);
  CacheEnv cache(project.cache);

  // app 调用 `bump(41)` 时省略第二个实参，默认值在调用点展开 —— 它属于接口。
  writeFile(project.lib / "src/main.ths", libSource("x + step", "fn bump(x: Int, step: Int = 1) -> Int"));
  require(build(project).run.code == 0, "首次 build 失败");
  require(runExecutable(project) == "42\n", "首次构建的程序输出不对");

  writeFile(project.lib / "src/main.ths", libSource("x + step", "fn bump(x: Int, step: Int = 2) -> Int"));
  BuildOutput after = build(project);
  require(after.run.code == 0, "改默认值后 build 失败：" + after.run.stderrText);
  requireHit(after, "lib", false);
  requireHit(after, "app", false);
  require(runExecutable(project) == "43\n", "改默认值后程序输出不对（app 用了旧默认值？）");
}

void incremental_objects_match_full_build() {
  g_case = "一致性：热缓存的目标文件与全量构建逐字节相同";
  ++g_cases;
  Scratch scratch;
  Project project(scratch.path);
  CacheEnv warm(project.cache);

  require(build(project).run.code == 0, "首次 build 失败");
  require(build(project).run.code == 0, "第二次 build 失败");
  writeFile(project.lib / "src/main.ths", libSource("x + 2"));
  BuildOutput incremental = build(project);
  require(incremental.run.code == 0, "增量 build 失败：" + incremental.run.stderrText);
  requireHit(incremental, "lib", false);
  requireHit(incremental, "app", true);
  require(runExecutable(project) == "43\n", "增量构建的程序输出不对");
  const auto warmObjects = cachedObjects(project.cache);

  // 全量：换一个空缓存目录，所有包重新出码。
  const fs::path freshCache = scratch.path / "cache-full";
  {
    CacheEnv fresh(freshCache);
    BuildOutput freshBuild = build(project);
    require(freshBuild.run.code == 0, "全量 build 失败：" + freshBuild.run.stderrText);
    requireHit(freshBuild, "lib", false);
    requireHit(freshBuild, "app", false);
    require(contains(freshBuild.run.stdoutText, "0/2") , "全量构建不该命中");
    require(runExecutable(project) == "43\n", "全量构建的程序输出不对");
  }
  const auto fullObjects = cachedObjects(freshCache);

  // 同名 = 同一个包键 = 同一个目标文件。热缓存里被复用的 app 目标文件必须和
  // 全量构建出的那份逐字节相同；lib 换了内容，键不同，文件名也不同。
  size_t common = 0;
  for (const auto &entry : warmObjects) {
    auto found = fullObjects.find(entry.first);
    if (found == fullObjects.end()) continue;
    ++common;
    require(found->second == entry.second,
            "目标文件 " + entry.first + " 在增量和全量构建之间字节不同");
  }
  require(common >= 1, "热缓存和全量构建没有共用的目标文件，比较没有意义");
  require(warmObjects.size() > common, "增量缓存里少了旧版本的 lib 目标文件，键没有变化？");
}

void cache_off_rebuilds_everything() {
  g_case = "缓存关闭：THESIS_CACHE=off 每次都全量";
  ++g_cases;
  Scratch scratch;
  Project project(scratch.path);
  CacheEnv cache(project.cache);
  setEnv("THESIS_CACHE", "off");

  BuildOutput first = build(project);
  require(first.run.code == 0, "缓存关闭时 build 失败：" + first.run.stderrText);
  requireHit(first, "lib", false);
  requireHit(first, "app", false);
  require(contains(first.run.stdoutText, "THESIS_CACHE=off"), "没有说明缓存处于关闭状态");
  const auto objects = cachedObjects(project.cache);
  require(objects.empty(), "THESIS_CACHE=off 时还往缓存目录写了目标文件");

  BuildOutput second = build(project);
  require(second.run.code == 0, "缓存关闭时第二次 build 失败：" + second.run.stderrText);
  require(contains(second.run.stdoutText, "0/2 个包"), "缓存关闭时第二次构建不该命中");
  require(runExecutable(project) == "42\n", "缓存关闭时程序输出不对");
}

void single_package_keeps_whole_program_cache() {
  g_case = "单包项目仍走整程序单模块，build --stats 报一个包";
  ++g_cases;
  Scratch scratch;
  const fs::path root = scratch.path / "solo";
  writeFile(root / "thesis.toml", "[package]\nname = \"solo\"\n");
  writeFile(root / "src/main.ths",
            "fn main(out: Console) -> Unit\n"
            "  intent \"入口：打印 7。\"\n"
            "  otherwise → println(out, 7)\n");
  CacheEnv cache(scratch.path / "cache");

  BuildOutput first = buildRoot(root);
  require(first.run.code == 0, "单包 build 失败：" + first.run.stderrText);
  requireHit(first, "solo", false);
  BuildOutput second = buildRoot(root);
  require(second.run.code == 0, "单包第二次 build 失败：" + second.run.stderrText);
  requireHit(second, "solo", true);
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::printf("用法: incremental_tests <thesis 可执行文件>\n");
    return 2;
  }
  g_exe = argv[1];
  if (!haveClang()) {
    std::printf("incremental: 没有 clang，跳过（环境问题，不是代码错了）\n");
    return 0;
  }

  full_then_incremental_hits();
  body_change_rebuilds_only_that_package();
  signature_change_propagates();
  incremental_objects_match_full_build();
  cache_off_rebuilds_everything();
  single_package_keeps_whole_program_cache();

  if (g_failures != 0) {
    std::printf("incremental: %d/%d 个用例失败\n", g_failures, g_cases);
    return 1;
  }
  std::printf("incremental: %d 个用例通过\n", g_cases);
  return 0;
}
