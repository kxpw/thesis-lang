#include "thesis/run.h"

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <set>
#include <sstream>
#include <string>
#include <utility>

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Config/llvm-config.h"

#include "thesis/checker.h"
#include "thesis/codegen.h"
#include "thesis/emit.h"
#include "thesis/host.h"
#include "thesis/jit.h"
#include "thesis/last_use.h"
#include "thesis/out.h"
#include "thesis/parser.h"
#include "thesis/toolchain.h"
#include "thesis/types.h"

namespace thesis {

/* ---------- 前端 ---------- */

Compiled compileFrontend(const std::string &source, const std::string &file) {
  Compiled c;
  c.file = file;
  c.lines = splitLines(source);
  Source src(file, c.lines);
  c.tokens = tokenize(source, src);

  // Parser 按值拿走 token,`tokens` 命令还要用原来那份。
  std::vector<Token> forParser = c.tokens;
  Parser parser(std::move(forParser), src);
  c.program = parser.parseProgram();
  c.program.file = file;
  c.program.emitFile = file;

  Checked checked = check(c.program, src);
  c.warnings = std::move(checked.warnings);
  return c;
}

/* ---------- LLVM ---------- */

namespace {

/// 上下文和模块必须一起活到出码结束:模块借上下文,先析构上下文就是野指针。
///
/// 上下文用 `unique_ptr` 而不是值成员：JIT 路径要把整对交出去（`JitSession`
/// 接管它们），值成员没法移走。
struct Unit {
  std::unique_ptr<llvm::LLVMContext> ctx;
  std::unique_ptr<llvm::Module> mod;
  /// `extern fn` 的 `library` 子句汇总出来的链接库名（4.1），已去重。
  std::vector<std::string> libraries;
};

/// 从程序里收集所有 `extern fn` 的 `library` 子句，去重后返回。
std::vector<std::string> collectLibraries(const Program &program) {
  std::vector<std::string> out;
  for (const Decl &d : program.decls) {
    if (d.kind != Decl::External || d.ext.library.empty()) continue;
    if (std::find(out.begin(), out.end(), d.ext.library) == out.end())
      out.push_back(d.ext.library);
  }
  return out;
}

std::unique_ptr<Unit> buildModule(Compiled &compiled, const std::vector<ExampleSpec> &examples,
                                  const std::string &testResultPath = {}, bool leakCheck = false) {
  try {
    // 穷尽性检查常开：`check`、`test`、`run`、`build` 拒绝的是同一批程序。
    const Source src(compiled.file, compiled.lines);
    Typed typed = inferTypes(compiled.program, /*requireExhaustive=*/true, {}, &src);
    // 推断期收集的提示（多余标注、遮蔽）并进这份编译的警告清单；
    // `check` / `test` / `run` 都从 `Compiled::warnings` 读出它们。
    compiled.warnings.insert(compiled.warnings.end(), typed.warnings.begin(),
                             typed.warnings.end());
    auto unit = std::make_unique<Unit>();
    unit->ctx = std::make_unique<llvm::LLVMContext>();
    unit->mod = std::make_unique<llvm::Module>("thesis", *unit->ctx);
    unit->libraries = collectLibraries(compiled.program);
    emitProgram(compiled.program, typed, examples, *unit->mod, testResultPath, leakCheck);
    return unit;
  } catch (ThesisError &e) {
    // 有几处诊断(泛型实例化)抛的时候手里没有文件名;至少说清是哪一份文件。
    if (e.file == "<input>") e.file = compiled.file;
    throw;
  }
}

std::string trimmed(const std::string &s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return std::string();
  size_t e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}

std::filesystem::path exePathFor(const std::filesystem::path &dir, const std::string &stem) {
#ifdef _WIN32
  return dir / (stem + ".exe");
#else
  return dir / stem;
#endif
}

/// 优化 + 出 `.obj` + 链接。
///
/// 出错时把 IR 落到临时目录,并把路径写进 hint:IR 文本现在是排查后端问题的
/// 第一手证据,能直接喂给 `opt` / `llc` 复现,不该跟着模块一起析构掉。
void toExecutable(Unit &unit, const std::filesystem::path &dir, const std::string &stem,
                  std::filesystem::path &exeOut, LinkMode mode = LinkMode::Dynamic) {
  Toolchain tc = Toolchain::find();

  const std::filesystem::path objPath = dir / (stem + ".obj");
  const std::filesystem::path irPath = dir / (stem + ".ll");
  exeOut = exePathFor(dir, stem);

    try {
    emitObjectFile(*unit.mod, objPath.string());
    tc.link(objPath.string(), exeOut.string(), unit.libraries, mode);
  } catch (ThesisError &e) {
    const std::string irText = moduleToIR(*unit.mod);
    std::ofstream out(irPath, std::ios::binary);
    out << irText;
    if (out.good()) e.hint = "生成的 IR 留在 " + irPath.string();
    throw;
  }
}

/// 用完就删。临时目录里躺着 `.obj`、可执行文件，出错时还有一份 `.ll`。
///
/// 只在**成功**时删：编译或运行失败留下的那个目录是现场——里面能直接重新跑
/// 那个 exe，或者把 `.ll` 喂给 `opt` / `llc` 复现。这条和 `toExecutable`
/// 出错时把 IR 落到磁盘是同一个立场。
std::mutex buildDirsMutex;
std::set<std::filesystem::path> buildDirs;

std::filesystem::path makeBuildDir(const std::string &prefix) {
  // ponytail: Windows inherits the user's TEMP ACL; explicit ACLs are required before supporting shared writable temp roots.
  std::random_device random;
  for (int attempt = 0; attempt < 32; ++attempt) {
    const auto dir = std::filesystem::temp_directory_path() /
        (prefix + std::to_string(random()) + "-" + std::to_string(random()));
    std::error_code ec;
    if (!std::filesystem::create_directory(dir, ec)) {
      if (ec && ec != std::errc::file_exists)
        throw ThesisError("无法创建临时目录: " + ec.message());
      continue;
    }
#ifndef _WIN32
    std::filesystem::permissions(dir, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, ec);
    if (ec) {
      std::filesystem::remove(dir);
      throw ThesisError("无法设置临时目录权限: " + ec.message());
    }
#endif
    const std::lock_guard<std::mutex> lock(buildDirsMutex);
    buildDirs.insert(dir);
    return dir;
  }
  throw ThesisError("无法创建独占临时目录");
}

void discardBuildDir(const std::filesystem::path &dir) {
  const std::lock_guard<std::mutex> lock(buildDirsMutex);
  if (!buildDirs.count(dir)) return;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  if (!ec) buildDirs.erase(dir);
}

}  // namespace

namespace {

/// 临时目录的 RAII 看守。析构时默认清掉,`keep()` 之后才留着。
///
/// 规约是「只在失败时留现场」,但那条规约只对**写了 `.ll` 的失败**成立。
/// `Toolchain::find()` 找不到 clang 时抛在 try 块之外,目录里什么都没有,
/// 没有留下的价值 —— 原来那种「手动调用 discardBuildDir」的写法正好漏了这一路,
/// 也漏了以后任何新增的异常点。把默认值改成「删」,想留就显式声明。
class BuildDirGuard {
 public:
  explicit BuildDirGuard(std::filesystem::path dir) : dir_(std::move(dir)) {}
  ~BuildDirGuard() {
    if (!kept_) discardBuildDir(dir_);
  }
  BuildDirGuard(const BuildDirGuard &) = delete;
  BuildDirGuard &operator=(const BuildDirGuard &) = delete;

  /// 留下这个目录(里面已经有给用户看的现场)。
  void keep() { kept_ = true; }
  const std::filesystem::path &dir() const { return dir_; }

 private:
  std::filesystem::path dir_;
  bool kept_ = false;
};

}  // namespace

void checkBackend(Compiled &compiled, const std::vector<ExampleSpec> &examples) {
  std::unique_ptr<Unit> unit = buildModule(compiled, examples);
  verifyIR(*unit->mod);
}

std::string compileIR(Compiled &compiled) {
  static const std::vector<ExampleSpec> noCalls;
  std::unique_ptr<Unit> unit = buildModule(compiled, noCalls);
  return moduleToIR(*unit->mod);
}

std::string buildExecutable(Compiled &compiled, bool staticLink) {
  // 缓存命中就跳过 IR 生成 + 出码 + 链接，直接用上次的 exe。
  //
  // `run` 和 `build` 产物是同一个（同一份 IR 链出来的 exe），所以共用 `exe` 模式；
  // `--static` 是另一条链接参数，键里单列（`exe-static`），否则会拿到动态 CRT 的旧产物。
  // `THESIS_CACHE=off` 时一次键都不算——关掉之后和没有这套东西完全一样。
  const char *cacheMode = staticLink ? "exe-static" : "exe";
  std::string key;
  if (cacheEnabled()) {
    key = cacheKeyFor(compiled, cacheMode, false);
    const std::string hit = cacheLookup(key);
    if (!hit.empty()) return hit;
  }

  static const std::vector<ExampleSpec> noCalls;
  std::unique_ptr<Unit> unit = buildModule(compiled, noCalls);

  std::string stem = std::filesystem::path(compiled.file).stem().string();
  if (stem.empty()) stem = "out";
  // `build` 的产物要交给用户跑,目录从不自动删:成功时由调用方在跑完之后调
  // `discardBuild` 决定,失败时 toExecutable 已经把 `.ll` 落进去了,那是现场。
  const std::filesystem::path dir = makeBuildDir("thesis-build-");

  std::filesystem::path exe;
  toExecutable(*unit, dir, stem, exe,
               staticLink ? LinkMode::Static : LinkMode::Dynamic);
  if (cacheEnabled()) cacheStore(key, exe);
  return exe.string();
}

namespace {

/// 逐例重跑时用环境变量选中一个 example（陷阱后仍然让其余 example 报告）。
void selectExample(long long index) {
#ifdef _WIN32
  // _putenv_s 只改 CRT 的副本；子进程继承的是 OS 的环境块。
  SetEnvironmentVariableA("THESIS_EXAMPLE_INDEX", index < 0 ? nullptr : std::to_string(index).c_str());
#else
  if (index < 0) unsetenv("THESIS_EXAMPLE_INDEX");
  else setenv("THESIS_EXAMPLE_INDEX", std::to_string(index).c_str(), 1);
#endif
}

}  // namespace

ExampleRun runExamples(Compiled &compiled, const std::vector<ExampleSpec> &examples,
                       bool leakCheck) {
  if (examples.empty()) {
    checkBackend(compiled, examples);
    return {};  // Never execute user main merely because a file has no examples.
  }

  // 缓存（7.1）：命中的是上一次链出来的 exe，跳过 IR 生成和链接。
  //
  // `test` 的 exe 把报告路径烘焙进了 IR，所以**报告路径必须按 key 固定**
  // （放进缓存目录），缓存下来的 exe 才写得对地方。这也是 `cacheKeyFor` 在
  // `test` 模式下把缓存目录算进键的原因。
  //
  // 已知限制：同一个 key 的报告文件只有一个，所以**同一个缓存目录里并发**跑
  // 同一个文件不受支持（顺序跑、以及 ctest 的默认串行都正常）。
  const bool useCache = cacheEnabled();
  const std::string key = useCache ? cacheKeyFor(compiled, "test", leakCheck) : std::string();
  const std::string cached = useCache ? cacheLookup(key) : std::string();

  std::filesystem::path dir;
  std::unique_ptr<BuildDirGuard> cleanup;
  std::filesystem::path reportPath;
  std::filesystem::path exe;
  if (!cached.empty()) {
    exe = cached;
    reportPath = cacheDirectory() / (key + ".bin");
    std::error_code ec;
    std::filesystem::create_directories(reportPath.parent_path(), ec);
  } else {
    dir = makeBuildDir("thesis-test-");
    cleanup = std::make_unique<BuildDirGuard>(dir);
    reportPath = useCache ? (cacheDirectory() / (key + ".bin")) : (dir / "results.bin");
    std::unique_ptr<Unit> unit = buildModule(compiled, examples, reportPath.u8string(), leakCheck);
    try {
      toExecutable(*unit, dir, "prog", exe);
    } catch (...) {
      if (std::filesystem::exists(dir / "prog.ll")) cleanup->keep();
      throw;
    }
    if (useCache) cacheStore(key, exe);
  }
  const auto keepScene = [&]() {
    if (cleanup) cleanup->keep();
  };

  const auto readRows = [&](size_t count) {
    std::ifstream report(reportPath, std::ios::binary);
    if (!report) {
      keepScene();
      throw ThesisError("读不了独立的 example 结果文件").withHint(reportPath.u8string());
    }
    try {
      return readExampleReport(report, count, leakCheck);
    } catch (ThesisError &error) {
      keepScene();
      error.hint += "；结果文件: " + reportPath.u8string();
      throw;
    }
  };

  ProcResult process = captureProcess(exe.string(), {});
  ExampleRun result;
  if (process.code == 0) {
    result.results = readRows(examples.size());
    result.stdoutText = std::move(process.stdoutText);
    result.stderrText = std::move(process.stderrText);
    return result;
  }
  if (process.code != 70) {
    keepScene();
    throw ThesisError("程序运行时异常退出（退出码 " + describeExitCode(process.code) + "）")
        .withHint("stderr: " + trimmed(process.stderrText) + "；现场: " +
                  (dir.empty() ? exe.string() : dir.u8string()));
  }

  // 陷阱会让整个进程退出（退出码 70）。逐例重跑：撞上的那一例显示为失败并
  // 带上陷阱消息，其余 example 照常报告（ROADMAP 1.12 测试标准②）。
  result.results.reserve(examples.size());
  for (size_t i = 0; i < examples.size(); ++i) {
    selectExample(static_cast<long long>(i));
    ProcResult one = captureProcess(exe.string(), {});
    if (one.code == 0) {
      auto rows = readRows(1);
      result.results.push_back(rows.empty() ? ExampleResult{} : rows[0]);
    } else {
      ExampleResult trapped;
      trapped.passed = false;
      trapped.expected = "<未求值>";
      trapped.actual = trimmed(one.stderrText);
      result.results.push_back(trapped);
    }
    result.stdoutText += one.stdoutText;
    result.stderrText += one.stderrText;
  }
  selectExample(-1);
  keepScene();
  return result;
}

void discardBuild(const std::string &exePath, int64_t exitCode) {
  // 用户程序非 0 退出时留着目录：那个 exe 还能重新跑，也可能已经落了 `.ll`。
  if (exitCode != 0) return;
  std::filesystem::path dir = std::filesystem::path(exePath).parent_path();
  // 只删自己建的那两个前缀，别的什么都不碰。
  const std::string name = dir.filename().string();
  if (name.rfind("thesis-build-", 0) != 0 && name.rfind("thesis-test-", 0) != 0) return;
  discardBuildDir(dir);
}

void requireToolchain() { Toolchain::find(); }

/* ---------- 编译缓存（ROADMAP 7.1 / 2.9） ---------- */

namespace {

/// 缓存格式版本。改缓存布局 / 键的算法时手动加一，旧条目自然失效。
constexpr const char *kCacheVersion = "thesis-cache-v1";

/// FNV-1a 64 位。缓存键只要稳定、抗碰撞，不需要密码学强度。
std::uint64_t fnv1a(const std::string &s, std::uint64_t h = 1469598103934665603ull) {
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ull;
  }
  return h;
}

std::string hex64(std::uint64_t h) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
  return std::string(buf);
}

std::string readAllBytes(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::ostringstream buf;
  buf << in.rdbuf();
  return buf.str();
}

/// 链接参数里影响产物的部分：栈预算和运行时归档。
///
/// 它们变了产物就不同，所以必须进键；`clang` 自己找到的路径不进键——
/// 同一份 LLVM 换个安装位置不该让缓存失效。
std::string linkFingerprint() {
  std::string s;
#ifdef _WIN32
  s += "/STACK:16777216;";
#endif
#ifdef THESIS_COLLECTIONS_RUNTIME
  s += THESIS_COLLECTIONS_RUNTIME;
#endif
  // P0-4：开/关调试信息是两种不同的产物，缓存键必须分开，否则 `THESIS_DEBUG_INFO=1`
  // 会命中之前那份没有 `.debug_line` 的旧 exe。
  s += debugInfoEnabled() ? ";dbg:1" : ";dbg:0";
  return s;
}

/// 编译器自己的身份：版本号 + 可执行文件的大小和修改时间。
///
/// 只用 LLVM 版本不够：thesis 自己的发射器改了、LLVM 没变，旧缓存就是错的。
/// 大小 + mtime 在开发时每次重建都会变，正好把这种情况挡住。
std::string selfIdentity() {
  std::string out = "thesis-cache-v1;";
  out += kCacheVersion;
  out += ";llvm:";
#ifdef LLVM_VERSION_STRING
  out += LLVM_VERSION_STRING;
#else
  out += "unknown";
#endif
  std::error_code ec;
#ifdef _WIN32
  char buf[MAX_PATH];
  const DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
  const std::filesystem::path self =
      (n > 0 && n < MAX_PATH) ? std::filesystem::path(std::string(buf, n)) : std::filesystem::path();
#else
  const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
  if (!self.empty()) {
    const auto size = std::filesystem::file_size(self, ec);
    if (!ec) out += ";exe:" + std::to_string(size);
    ec.clear();
    const auto stamp = std::filesystem::last_write_time(self, ec);
    if (!ec)
      out += ":" + std::to_string(
                       static_cast<long long>(stamp.time_since_epoch().count()));
    ec.clear();
  }
  return out;
}

std::string platformTag() {
#ifdef _WIN32
  return "windows";
#elif defined(__APPLE__)
  return "macos";
#else
  return "linux";
#endif
}

}  // namespace

bool cacheEnabled() {
  // P0-4：调试构建一律不走缓存。产物多一个 PDB，缓存只记 exe，命中时会得到
  // 「有 exe、没有 PDB」的半份产物；链接一次比留这个坑便宜。
  if (debugInfoEnabled()) return false;
  const char *value = std::getenv("THESIS_CACHE");
  return !(value != nullptr && std::string(value) == "off");
}

std::filesystem::path cacheDirectory() {
  if (const char *dir = std::getenv("THESIS_CACHE_DIR")) {
    if (*dir != '\0') return std::filesystem::path(dir);
  }
#ifdef _WIN32
  if (const char *local = std::getenv("LOCALAPPDATA")) {
    if (*local != '\0') return std::filesystem::path(local) / "thesis" / "cache";
  }
  return std::filesystem::path("thesis-cache");
#else
  if (const char *xdg = std::getenv("XDG_CACHE_HOME")) {
    if (*xdg != '\0') return std::filesystem::path(xdg) / "thesis";
  }
  if (const char *home = std::getenv("HOME")) {
    if (*home != '\0') return std::filesystem::path(home) / ".cache" / "thesis";
  }
  return std::filesystem::path(".thesis-cache");
#endif
}

void cacheClear() {
  std::error_code ec;
  std::filesystem::remove_all(cacheDirectory(), ec);
}

CacheStats cacheStats() {
  CacheStats stats;
  std::error_code ec;
  const auto dir = cacheDirectory();
  if (!std::filesystem::is_directory(dir, ec)) return stats;
  std::filesystem::directory_iterator it(dir, ec);
  const std::filesystem::directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    std::error_code entryError;
    const auto size = std::filesystem::file_size(it->path(), entryError);
    if (entryError) continue;
    stats.entries += 1;
    stats.bytes += static_cast<std::uint64_t>(size);
  }
  return stats;
}

std::vector<std::filesystem::path> collectInputFiles(const std::filesystem::path &entry) {
  std::vector<std::filesystem::path> out;
  std::set<std::filesystem::path> seen;
  std::vector<std::filesystem::path> pending{entry};
  while (!pending.empty()) {
    const std::filesystem::path file = pending.back();
    pending.pop_back();
    std::error_code ec;
    const auto canonical = std::filesystem::weakly_canonical(file, ec);
    if (ec || !seen.insert(canonical).second) continue;
    out.push_back(canonical);
    const std::string source = readAllBytes(canonical);
    if (source.empty()) continue;
    try {
      // 只要 import 那一层结构，不跑规则检查、不判类型：缓存键与这些结论无关，
      // 而这里每个文件都要过一遍，越便宜越好。
      Program program = parse(source, canonical.generic_string());
      for (const Decl &decl : program.decls) {
        if (decl.kind != Decl::Import) continue;
        pending.push_back(canonical.parent_path() / (decl.im.path + ".ths"));
      }
    } catch (const ThesisError &) {
      // 解析不了就不往下走：入口已经进了清单，真正的诊断由编译给出。
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::string cacheKeyFor(const Compiled &compiled, const std::string &mode, bool leakCheck) {
  // 入口可能是多个（包的依赖链）；每个入口都要展开它的传递 import。
  std::vector<std::filesystem::path> roots = compiled.inputFiles;
  if (roots.empty() && !compiled.file.empty()) roots.push_back(compiled.file);
  std::set<std::filesystem::path> merged;
  for (const auto &root : roots) {
    for (const auto &file : collectInputFiles(root)) merged.insert(file);
  }
  std::vector<std::filesystem::path> files(merged.begin(), merged.end());
  std::sort(files.begin(), files.end());
  std::uint64_t h = fnv1a(selfIdentity());
  h = fnv1a(";os:" + platformTag(), h);
  h = fnv1a(";link:" + linkFingerprint(), h);
  h = fnv1a(";mode:" + mode, h);
  // `test` 的产物把报告路径烘焙进了 IR，所以缓存目录本身也是产物的一部分：
  // 换 `THESIS_CACHE_DIR` 就必须换键，否则会读一个别的目录里的报告。
  if (mode == "test") {
    h = fnv1a(";dir:" + cacheDirectory().generic_string(), h);
    h = fnv1a(std::string(";leak:") + (leakCheck ? "1" : "0"), h);
  }
  for (const auto &file : files) {
    h = fnv1a(";file:" + file.generic_string(), h);
    h = fnv1a(readAllBytes(file), h);
  }
  return hex64(h);
}

std::string cacheLookup(const std::string &key) {
  if (!cacheEnabled() || key.empty()) return std::string();
  std::error_code ec;
  const auto path = cacheDirectory() / (key + ".exe");
  if (!std::filesystem::is_regular_file(path, ec) || ec) return std::string();
  return path.string();
}

bool cacheStore(const std::string &key, const std::filesystem::path &artifact) {
  if (!cacheEnabled() || key.empty()) return false;
  std::error_code ec;
  const auto dir = cacheDirectory();
  std::filesystem::create_directories(dir, ec);
  if (ec) return false;
  std::filesystem::copy_file(artifact, dir / (key + ".exe"),
                             std::filesystem::copy_options::overwrite_existing, ec);
  return !ec;
}

/* ---------- 按包增量构建（ROADMAP 6.8） ---------- */

namespace {

/// 路径比较用的最小规范化：`ownerFile` 是 `generic_string()`（正斜杠），
/// 包根来自 `weakly_canonical`（Windows 上是反斜杠）。逐段比较时统一成小写正斜杠。
std::string foldComponent(const std::filesystem::path &component) {
  std::string text = component.string();
  for (char &c : text) {
    if (c == '\\') c = '/';
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return text;
}

/// `file` 是否在 `root` 之下（逐段比较，和字符串前缀匹配不同：
/// `F:/a/bc` 不在 `F:/a/b` 之下）。
bool underRoot(const std::filesystem::path &file, const std::filesystem::path &root) {
  auto f = file.begin();
  for (auto r = root.begin(); r != root.end(); ++r, ++f) {
    if (f == file.end() || foldComponent(*f) != foldComponent(*r)) return false;
  }
  return true;
}

/// 类型引用（含泛型实参、函数返回列表）的稳定文本：`typeRefKey(A<List<Int>>)`。
std::string typeRefKey(const TypeRef &t) {
  std::string out = std::to_string(t.name.size()) + ":" + t.name + "<";
  for (const TypeRef &a : t.args) out += typeRefKey(a) + ",";
  out += ">(";
  for (const TypeRef &r : t.ret) out += typeRefKey(r) + ",";
  return out + ")";
}

/// 接口哈希只需要「值变了哈希就变」，不需要是合法源码：
/// 节点种类 + 字面量 + 已解析的名字，递归展开子节点。
std::string exprKey(const Expr &e) {
  std::string out = std::to_string(static_cast<int>(e.kind));
  switch (e.kind) {
    case ExprKind::Int: out += ":" + std::to_string(e.intValue); break;
    case ExprKind::Float: {
      char buf[64];
      std::snprintf(buf, sizeof buf, ":%.17g", e.floatValue);
      out += buf;
      break;
    }
    case ExprKind::Bool: out += e.boolValue ? ":1" : ":0"; break;
    default: out += ":" + e.text; break;
  }
  out += "(";
  for (const Expr &c : e.children) out += exprKey(c) + ",";
  return out + ")";
}

/// 一个函数对**别的包**可见的那部分：符号、形参/返回类型、默认值、泛型实例的
/// 类型实参、以及本函数哪些形参在调用点会被收养（最后一个决定调用方交不交出
/// 那一份引用）。函数体不进这里 —— 改函数体只重编自己那个包。
std::string fnInterfaceKey(const FnDecl &f,
                           const std::set<std::pair<std::string, size_t>> &adopted) {
  std::string out = f.name + ";";
  for (const Param &p : f.params) {
    out += typeRefKey(p.ty);
    if (p.hasDefault) out += "=" + exprKey(p.defaultExpr);
    out += ",";
  }
  out += "->" + (f.hasRet ? typeRefKey(f.ret) : std::string("Unit"));
  if (!f.typeArgs.empty()) {
    out += ";args:";
    for (const TypeRef &a : f.typeArgs) out += typeRefKey(a) + ",";
  }
  out += ";adopt:";
  for (auto it = adopted.lower_bound({f.name, 0});
       it != adopted.end() && it->first == f.name; ++it) {
    out += std::to_string(it->second) + ",";
  }
  return out;
}

std::string declInterfaceKey(const Decl &d,
                             const std::set<std::pair<std::string, size_t>> &adopted) {
  switch (d.kind) {
    case Decl::Fn:
      return "fn:" + fnInterfaceKey(d.fn, adopted);
    case Decl::Enum: {
      std::string out = "enum:" + d.en.name + ";";
      for (const VariantDecl &v : d.en.variants) {
        out += v.name + "(";
        for (const Param &p : v.params) {
          out += typeRefKey(p.ty);
          if (p.hasDefault) out += "=" + exprKey(p.defaultExpr);
          out += ",";
        }
        out += ");";
      }
      return out;
    }
    case Decl::Const:
      return "const:" + d.co.name + ":" + (d.co.hasAnno ? typeRefKey(d.co.anno) : "?") +
             "=" + exprKey(d.co.value);
    case Decl::Trait: {
      std::string out = "trait:" + d.tr.name + ";";
      for (const FnDecl &m : d.tr.methods) out += fnInterfaceKey(m, {}) + ";";
      return out;
    }
    case Decl::External:
      return "extern:" + d.ext.fn.name + ":" + d.ext.library + ":" + d.ext.symbol + ";" +
             fnInterfaceKey(d.ext.fn, adopted);
    case Decl::Implementation:
      return "impl:" + d.implementation.trait.name + "->" + typeRefKey(d.implementation.target);
    case Decl::Import:
      return {};
  }
  return {};
}

/// 一个包的构建计划。字段都在 `buildExecutablePackages` 里一次算好，
/// 后面的「查缓存 / 出码 / 链接」只看它。
struct PackagePlan {
  std::filesystem::path root;
  std::filesystem::path entry;
  std::string name;
  /// 本包定义的函数（只有这些会发出函数体；其余用户函数只留声明）。
  std::set<std::string> functions;
  std::string contentKey;
  std::string interfaceKey;
  std::string key;
  bool hit = false;
  std::filesystem::path object;
};

std::filesystem::path packageCacheFile(const std::string &name) {
  return cacheDirectory() / name;
}

bool packageCacheHit(const std::filesystem::path &path) {
  std::error_code ec;
  return std::filesystem::is_regular_file(path, ec) && !ec;
}

/// 把临时目标文件复制进缓存。缓存是优化，不是正确性依赖：失败不抛。
void packageCacheStore(const std::filesystem::path &key, const std::filesystem::path &obj) {
  if (!cacheEnabled()) return;
  std::error_code ec;
  const auto dir = cacheDirectory();
  std::filesystem::create_directories(dir, ec);
  if (ec) return;
  std::filesystem::copy_file(obj, packageCacheFile(key.string()),
                             std::filesystem::copy_options::overwrite_existing, ec);
}

}  // namespace

PackageBuildResult buildExecutablePackages(Compiled &compiled, const PackageGraph &graph,
                                           bool staticLink) {
  if (graph.entries.size() < 2 || graph.entries.size() != graph.roots.size())
    throw ThesisError("按包构建只用于多包项目")
        .withHint("单个包继续走整程序单模块的构建路径（`thesis build` 会自动选）");
  Program &program = compiled.program;

  // 1. 类型推断整程序跑一次：泛型特化、trait 降级、形参收养都是全程序性质，
  //    拆包之后它们仍然是同一份结论（`specs/verifications/PHASE-6.8.md`）。
  const Source src(compiled.file, compiled.lines);
  Typed typed = inferTypes(program, /*requireExhaustive=*/true, {}, &src);
  compiled.warnings.insert(compiled.warnings.end(), typed.warnings.begin(), typed.warnings.end());

  const size_t count = graph.entries.size();
  const size_t entryIndex = count - 1;
  std::vector<PackagePlan> plans(count);
  for (size_t i = 0; i < count; ++i) {
    plans[i].root = graph.roots[i];
    plans[i].entry = graph.entries[i];
    plans[i].name = graph.roots[i].filename().string();
    if (plans[i].name.empty()) plans[i].name = "pkg" + std::to_string(i);
  }

  // 2. 声明 → 包。`ownerFile` 是 `imports.cpp` 记下的源文件；泛型特化复制源声明
  //    的字段，trait 降级出来的方法继承 impl 的归属（`types_generics.cpp`）。
  //    真没有归属的（理论上只剩合成声明）算入口包。
  std::vector<size_t> owner(program.decls.size(), entryIndex);
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const Decl &d = program.decls[i];
    if (d.kind == Decl::Import || d.ownerFile.empty()) continue;
    const std::filesystem::path file(d.ownerFile);
    for (size_t p = 0; p < count; ++p) {
      if (!underRoot(file, plans[p].root)) continue;
      owner[i] = p;
      break;
    }
  }

  // 3. 本包函数集合 + 接口摘要。接口摘要按包累积，函数体完全不进去。
  const auto adopted = ownedParams(program);
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const Decl &d = program.decls[i];
    const size_t p = owner[i];
    if (d.kind == Decl::Fn && d.fn.typeParams.empty()) plans[p].functions.insert(d.fn.name);
    plans[p].interfaceKey += declInterfaceKey(d, adopted) + "\n";
  }
  for (PackagePlan &plan : plans) plan.interfaceKey = hex64(fnv1a(plan.interfaceKey));

  // 顶层常量的发射范围：自己的和更早的包（函数体只会引用这些）。
  std::vector<std::set<std::string>> constsUpTo(count);
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const Decl &d = program.decls[i];
    if (d.kind != Decl::Const) continue;
    for (size_t p = owner[i]; p < count; ++p) constsUpTo[p].insert(d.co.name);
  }

  // 4. 包内容哈希：和 4.2 的内容寻址同一个口径（整棵包根目录的规范化清单）。
  for (PackagePlan &plan : plans) plan.contentKey = contentHashOfTree(plan.root);

  // 5. 全局符号集合。每个包模块都会给全部声明留一个声明位（只有自己那份有
  //    函数体）；声明本身出不了目标文件数据，但把它进键可以让「别的包新增了
  //    一个符号」也保守地触发重编，代价小、不会漏。
  std::string symbols;
  for (const Decl &d : program.decls) {
    if (d.kind == Decl::Import) continue;
    symbols += d.name() + ";";
  }
  const std::string symbolKey = hex64(fnv1a(symbols));

  // 6. 缓存键 = 包内容 + 拓扑序里不晚于自己的包接口 + 全局符号集 +
  //    编译器自检 / 平台 / 链接参数。`THESIS_CACHE=off` 时下面会全部当未命中。
  for (size_t i = 0; i < count; ++i) {
    std::uint64_t h = fnv1a(selfIdentity());
    h = fnv1a(";os:" + platformTag(), h);
    h = fnv1a(";link:" + linkFingerprint(), h);
    h = fnv1a(std::string(";mode:pkg-exe-v1;static:") + (staticLink ? "1" : "0"), h);
    h = fnv1a(";content:" + plans[i].contentKey, h);
    for (size_t j = 0; j <= i; ++j) h = fnv1a(";iface:" + plans[j].interfaceKey, h);
    h = fnv1a(";symbols:" + symbolKey, h);
    std::string own;
    for (const std::string &name : plans[i].functions) own += name + ";";
    h = fnv1a(";own:" + own, h);
    plans[i].key = hex64(h);
  }

  // 7. 整个可执行文件的键：全部包键 + 链接参数。全部命中时不重链。
  const std::string exeKey = [&] {
    std::uint64_t h = fnv1a("thesis-pkg-exe-v1");
    for (const PackagePlan &plan : plans) h = fnv1a(";" + plan.key, h);
    h = fnv1a(";link:" + linkFingerprint(), h);
    h = fnv1a(";static:" + std::string(staticLink ? "1" : "0"), h);
    return hex64(h);
  }();
  const std::filesystem::path cachedExe = packageCacheFile("pkg-" + exeKey + ".exe");

  PackageBuildResult result;
  result.packages.resize(count);
  for (size_t i = 0; i < count; ++i) {
    PackageBuildInfo &info = result.packages[i];
    info.root = plans[i].root;
    info.entry = plans[i].entry.string();
    info.key = plans[i].key;
  }

  // 目标文件按包缓存。命中的包直接复用缓存里的 `.obj`。
  for (PackagePlan &plan : plans) {
    plan.object = packageCacheFile("pkg-" + plan.key + ".obj");
    plan.hit = cacheEnabled() && packageCacheHit(plan.object);
  }
  for (size_t i = 0; i < count; ++i) result.packages[i].hit = plans[i].hit;

  if (cacheEnabled() && packageCacheHit(cachedExe)) {
    result.exe = cachedExe.string();
    return result;
  }

  std::unique_ptr<BuildDirGuard> cleanup;
  std::filesystem::path dir = makeBuildDir("thesis-build-");
  cleanup = std::make_unique<BuildDirGuard>(dir);

  // 8. 未命中的包：单独发一个模块、出一个目标文件。
  static const std::vector<ExampleSpec> noExamples;
  std::vector<std::string> objects;
  objects.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    PackagePlan &plan = plans[i];
    if (plan.hit) {
      objects.push_back(plan.object.string());
      continue;
    }
    llvm::LLVMContext ctx;
    llvm::Module mod("thesis", ctx);
    EmitScope scope;
    scope.packageMode = true;
    scope.entry = i == entryIndex;
    scope.index = static_cast<unsigned>(i);
    scope.heapBase = 256 + static_cast<unsigned>(i) * scope.heapStride;
    scope.ownedFunctions = plan.functions;
    scope.consts = constsUpTo[i];
    for (size_t j = 0; j < count; ++j) {
      scope.tables.push_back({256 + static_cast<unsigned>(j) * scope.heapStride,
                              "__thesis_heap_table_" + std::to_string(j)});
    }
    emitProgram(program, typed, noExamples, mod, {}, false, &scope);
    const std::filesystem::path obj = dir / (plan.name + "-" + std::to_string(i) + ".obj");
    try {
      emitObjectFile(mod, obj.string());
    } catch (ThesisError &e) {
      const std::filesystem::path irPath = dir / (plan.name + "-" + std::to_string(i) + ".ll");
      std::ofstream out(irPath, std::ios::binary);
      out << moduleToIR(mod);
      // 留现场：目标文件出不来时 IR 是唯一的第一手证据（和整程序路径一致）。
      cleanup->keep();
      e.hint += "；生成的 IR 留在 " + irPath.string();
      throw;
    }
    objects.push_back(obj.string());
    packageCacheStore(std::filesystem::path("pkg-" + plan.key + ".obj"), obj);
  }

  // 9. 链接。顺序按拓扑序（依赖在前），对常见链接器没有影响，但保持确定性。
  const std::filesystem::path exe = exePathFor(dir, "prog");
  try {
    Toolchain::find().linkObjects(objects, exe.string(), collectLibraries(program),
                                  staticLink ? LinkMode::Static : LinkMode::Dynamic);
  } catch (ThesisError &e) {
    cleanup->keep();
    e.hint += "；目标文件留在 " + dir.string();
    throw;
  }
  if (cacheEnabled()) {
    std::error_code ec;
    std::filesystem::create_directories(cacheDirectory(), ec);
    if (!ec)
      std::filesystem::copy_file(exe, cachedExe,
                                 std::filesystem::copy_options::overwrite_existing, ec);
  }
  // 成功路径把目录留给调用方：`cmdBuild` 要把 exe 拷到 `build/`，拷完才
  // `discardBuild`。这里提前析构会把刚链接好的 exe 一起删掉。
  cleanup->keep();
  result.exe = exe.string();
  return result;
}

int runInJit(Compiled &compiled, const std::vector<std::string> &programArgs) {
  static const std::vector<ExampleSpec> noCalls;
  // 不需要 Toolchain::find():这条路上没有 clang、没有链接器、没有 CRT。
  std::unique_ptr<Unit> unit = buildModule(compiled, noCalls);

  // JIT 不起子进程，没有 argv[0] 可以继承；拿程序文件当代替品（运行期
  // `thesis_args_list` 跳过 argv[0]，所以它不会落进程序的 `args`）。
  std::vector<const char *> argv;
  argv.reserve(programArgs.size() + 1);
  argv.push_back(compiled.file.c_str());
  for (const std::string &arg : programArgs) argv.push_back(arg.c_str());
  argv.push_back(nullptr);

  // 程序在同一个进程里 printf，直接写 stdout。先把自己这边的缓冲推出去，
  // 顺序才和「起子进程」那条路一致；跑完再推一次，程序的最后一行不会留在缓冲里。
  stdoutText().flush();
  std::fflush(stdout);
  std::fflush(stderr);

  JitSession session;
  const int code = session.runModule(std::move(unit->ctx), std::move(unit->mod),
                                     static_cast<int32_t>(programArgs.size() + 1),
                                     argv.data(), /*strictMemory=*/false);

  stdoutText().flush();
  std::fflush(stdout);
  std::fflush(stderr);
  return code;
}

}  // namespace thesis
