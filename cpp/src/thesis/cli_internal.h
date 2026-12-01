// CLI 内部共享：错误渲染格式、终端着色，以及跨翻译单元的命令入口。
//
// 为什么需要这个头：`cli.cpp` 已经顶到行数上限（见 `.github/check-source-size.py`），
// 包相关的命令（`api-diff` / `docs` / `audit`）搬到了 `cmd_docs.cpp`。搬出去的部分
// 需要和 `cli.cpp` 用**同一套** `ErrorFormat` / `Style`，否则两边各定义一份，
// 「人看到的」和「工具看到的」就有了两个来源。
#pragma once

#include <cstdio>
#include <cstdlib>
#include <ostream>
#include <string>
#include <vector>

#include "error.h"  // `error.h` 带进 `codes.h`（DiagnosticCode）
#include "thesis/imports.h"  // `ScriptHeader`（`ResolvedScript` 的字段）
#include "thesis/run.h"        // `Compiled`
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace thesis {

/// 诊断的三种渲染方式。命令行 `--error-format=` / `--format=` 选的就是它。
enum class ErrorFormat { Human, Short, Json };

/// 同一个 `ThesisError` 的三种渲染（实现在 `cli.cpp`）。
std::string render(const ThesisError &err, ErrorFormat format);

/// 终端着色。只在真 TTY 上打开；`NO_COLOR` 一票否决。
struct Style {
  bool on = false;

  static Style detect() {
    Style result;
    if (std::getenv("NO_COLOR") != nullptr) return result;
#ifdef _WIN32
    result.on = _isatty(_fileno(stdout)) != 0;
#else
    result.on = isatty(fileno(stdout)) != 0;
#endif
    return result;
  }

  std::string paint(const char *code, const std::string &text) const {
    if (!on) return text;
    return "\x1b[" + std::string(code) + "m" + text + "\x1b[0m";
  }
  std::string red(const std::string &text) const { return paint("31", text); }
  std::string green(const std::string &text) const { return paint("32", text); }
  std::string dim(const std::string &text) const { return paint("2", text); }
  std::string bold(const std::string &text) const { return paint("1", text); }
};

/* ---------- 脚本与依赖（`cli.cpp` / `cmd_package.cpp` 共用）---------- */

/// 脚本 + 它的依赖解析结果。
struct ResolvedScript {
  std::filesystem::path file;            ///< 脚本自己的绝对路径
  ScriptHeader header;                   ///< 头部里读出来的声明
  std::vector<std::filesystem::path> depEntries;  ///< 每个依赖的 src/main.ths（顺序同 header.deps）
  std::vector<std::string> depKeys;      ///< 对应的键名（= import 的别名）
};

std::filesystem::path scriptCacheRoot(const std::filesystem::path &file);
std::filesystem::path dependencyEntry(const std::filesystem::path &dir,
                                      const ScriptDependency &dep, const std::string &scriptFile);
std::vector<std::filesystem::path> fetchScriptDependencies(const ResolvedScript &script,
                                                           bool offline);
bool hasScriptDependencies(const std::filesystem::path &file);

/* ---------- 目标展开（`cli.cpp`）---------- */

std::vector<std::filesystem::path> filesFor(const std::vector<std::string> &targets);
std::string label(const std::filesystem::path &file);
std::filesystem::path normalizedPath(std::filesystem::path path);
bool isScript(const std::filesystem::path &file);
Compiled load(const std::filesystem::path &target);
Compiled loadTarget(const std::filesystem::path &file, bool offline);

/* ---------- 编译与例子命令（`cmd_test.cpp`）---------- */

int cmdCheck(const std::vector<std::string> &targets, bool offline, const Style &st,
             std::ostream &out, ErrorFormat format);
int cmdTest(const std::vector<std::string> &targets, const Style &st, std::ostream &out,
            ErrorFormat format, bool leakCheck);
int cmdWorkbench(const std::vector<std::string> &args, const Style &st, std::ostream &out);
int cmdExampleAdd(const std::vector<std::string> &args, const Style &st, std::ostream &out);

/* ---------- 包相关命令（`cmd_docs.cpp` / `cmd_package.cpp`）---------- */

int cmdAdd(const std::vector<std::string> &argvIn, const Style &st, std::ostream &out);
int cmdFetch(const std::vector<std::string> &argvIn, const Style &st, std::ostream &out);
int cmdScripts(const std::vector<std::string> &targets, const Style &st, std::ostream &out,
               ErrorFormat format);

int cmdApiDiff(const std::vector<std::string> &args, const Style &st, std::ostream &out,
               ErrorFormat format);
int cmdDocs(const std::vector<std::string> &argvIn, const Style &st, std::ostream &out);
int cmdAudit(const std::vector<std::string> &args, const Style &st, std::ostream &out,
             ErrorFormat format);

}  // namespace thesis
