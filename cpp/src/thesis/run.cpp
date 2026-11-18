#include "thesis/run.h"

#include <algorithm>
#include <cstdio>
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
#include <string>
#include <utility>

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

#include "thesis/checker.h"
#include "thesis/codegen.h"
#include "thesis/emit.h"
#include "thesis/host.h"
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

  Checked checked = check(c.program, src);
  c.warnings = std::move(checked.warnings);
  return c;
}

/* ---------- LLVM ---------- */

namespace {

/// 上下文和模块必须一起活到出码结束:模块借上下文,先析构上下文就是野指针。
struct Unit {
  llvm::LLVMContext ctx;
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
    unit->mod = std::make_unique<llvm::Module>("thesis", unit->ctx);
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
                  std::filesystem::path &exeOut) {
  Toolchain tc = Toolchain::find();

  const std::filesystem::path objPath = dir / (stem + ".obj");
  const std::filesystem::path irPath = dir / (stem + ".ll");
  exeOut = exePathFor(dir, stem);

    try {
    emitObjectFile(*unit.mod, objPath.string());
    tc.link(objPath.string(), exeOut.string(), unit.libraries);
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

std::string buildExecutable(Compiled &compiled) {
  static const std::vector<ExampleSpec> noCalls;
  std::unique_ptr<Unit> unit = buildModule(compiled, noCalls);

  std::string stem = std::filesystem::path(compiled.file).stem().string();
  if (stem.empty()) stem = "out";
  // `build` 的产物要交给用户跑,目录从不自动删:成功时由调用方在跑完之后调
  // `discardBuild` 决定,失败时 toExecutable 已经把 `.ll` 落进去了,那是现场。
  const std::filesystem::path dir = makeBuildDir("thesis-build-");

  std::filesystem::path exe;
  toExecutable(*unit, dir, stem, exe);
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
  const std::filesystem::path dir = makeBuildDir("thesis-test-");
  BuildDirGuard cleanup(dir);
  const auto reportPath = dir / "results.bin";
  std::unique_ptr<Unit> unit = buildModule(compiled, examples, reportPath.u8string(), leakCheck);
  std::filesystem::path exe;
  try {
    toExecutable(*unit, dir, "prog", exe);
  } catch (...) {
    if (std::filesystem::exists(dir / "prog.ll")) cleanup.keep();
    throw;
  }

  const auto readRows = [&](size_t count) {
    std::ifstream report(reportPath, std::ios::binary);
    if (!report) {
      cleanup.keep();
      throw ThesisError("读不了独立的 example 结果文件").withHint(reportPath.u8string());
    }
    try {
      return readExampleReport(report, count, leakCheck);
    } catch (ThesisError &error) {
      cleanup.keep();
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
    cleanup.keep();
    throw ThesisError("程序运行时异常退出（退出码 " + describeExitCode(process.code) + "）")
        .withHint("stderr: " + trimmed(process.stderrText) + "；现场: " + dir.u8string());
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
  cleanup.keep();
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

int runInJit(Compiled &compiled, const std::string &arg0) {
  static const std::vector<ExampleSpec> noCalls;
  // 不需要 Toolchain::find():这条路上没有 clang、没有链接器、没有 CRT。
  std::unique_ptr<Unit> unit = buildModule(compiled, noCalls);

  JitRunResult r = runInHost(arg0, *unit->mod);
  if (!r.error.empty()) {
    throw ThesisError(r.error);
  }
  // 宿主的 stdout 已经抓回来了:原样写出去。先 flush 自己的缓冲,顺序才对。
  stdoutText().flush();
  stdoutText().write(r.stdoutText);
  if (!r.stderrText.empty()) {
    std::fwrite(r.stderrText.data(), 1, r.stderrText.size(), stderr);
    std::fflush(stderr);
  }
  return r.code;
}

}  // namespace thesis
