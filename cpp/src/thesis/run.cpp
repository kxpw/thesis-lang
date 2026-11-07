#include "thesis/run.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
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
};

std::unique_ptr<Unit> buildModule(Compiled &compiled, const std::vector<const Expr *> &calls) {
  Typed typed = inferTypes(compiled.program);
  auto unit = std::make_unique<Unit>();
  unit->mod = std::make_unique<llvm::Module>("thesis", unit->ctx);
  emitProgram(compiled.program, typed, calls, *unit->mod);
  return unit;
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
  static const std::vector<const Expr *> noCalls;

  Toolchain tc = Toolchain::find();

  const std::filesystem::path objPath = dir / (stem + ".obj");
  const std::filesystem::path irPath = dir / (stem + ".ll");
  exeOut = exePathFor(dir, stem);

    try {
    emitObjectFile(*unit.mod, objPath.string());
    tc.link(objPath.string(), exeOut.string());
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

/// 空字符串切出来的行,和 Rust 的 `"".lines()` 一样是**零行**。
std::vector<std::string> outputLines(std::string text) {
  size_t pos = 0;
  std::string normalized;
  while (pos < text.size()) {
    if (text[pos] == '\r' && pos + 1 < text.size() && text[pos + 1] == '\n') {
      normalized.push_back('\n');
      pos += 2;
      continue;
    }
    normalized.push_back(text[pos++]);
  }
  while (!normalized.empty() && normalized.back() == '\n') normalized.pop_back();

  std::vector<std::string> lines;
  if (normalized.empty()) return lines;
  size_t row = 0;
  while (true) {
    size_t nl = normalized.find('\n', row);
    if (nl == std::string::npos) {
      lines.push_back(normalized.substr(row));
      return lines;
    }
    lines.push_back(normalized.substr(row, nl - row));
    row = nl + 1;
  }
}

}  // namespace

std::string compileIR(Compiled &compiled) {
  static const std::vector<const Expr *> noCalls;
  std::unique_ptr<Unit> unit = buildModule(compiled, noCalls);
  return moduleToIR(*unit->mod);
}

std::string buildExecutable(Compiled &compiled) {
  static const std::vector<const Expr *> noCalls;
  std::unique_ptr<Unit> unit = buildModule(compiled, noCalls);

  std::string stem = std::filesystem::path(compiled.file).stem().string();
  if (stem.empty()) stem = "out";
  const std::filesystem::path dir = makeBuildDir("thesis-build-");

  std::filesystem::path exe;
  toExecutable(*unit, dir, stem, exe);
  return exe.string();
}

std::vector<std::string> runExamples(Compiled &compiled,
                                     const std::vector<const Expr *> &calls) {
  std::unique_ptr<Unit> unit = buildModule(compiled, calls);

  const std::filesystem::path dir = makeBuildDir("thesis-test-");

  std::filesystem::path exe;
  toExecutable(*unit, dir, "prog", exe);

  ProcResult r = captureProcess(exe.string(), {});
  if (r.code != 0) {
    throw ThesisError("程序运行时异常退出（退出码 " + std::to_string(r.code) + "）")
        .withHint("stderr: " + trimmed(r.stderrText));
  }
  discardBuildDir(dir);
  return outputLines(r.stdoutText);
}

void discardBuild(const std::string &exePath, int exitCode) {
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
  static const std::vector<const Expr *> noCalls;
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
