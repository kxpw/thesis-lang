#include "thesis/cli.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

#include "thesis/ast_json.h"
#include "thesis/codes.h"
#include "thesis/format.h"
#include "thesis/host.h"
#include "thesis/out.h"
#include "thesis/package.h"
#include "thesis/run.h"
#include "thesis/source_format.h"
#include "thesis/toolchain.h"
#include "thesis/types.h"
#include "thesis/utf8.h"

namespace fs = std::filesystem;

namespace thesis {

namespace {

fs::path normalizedPath(fs::path path) { return path.lexically_normal(); }

/// 诊断的三种渲染形状。放在最前面是因为 `check` 也要按它选输出 ——
/// 它的失败发生在 `mainCli` 的 catch 之外(逐文件继续),得自己 render。
enum class ErrorFormat { Human, Short, Json };

/// 同一个 `ThesisError` 的三种渲染(定义在下面,`check` 先用)。
std::string render(const ThesisError &err, ErrorFormat format);

/* ---------- 颜色 ---------- */

struct Style {
  bool on = false;

  static Style detect() {
    Style s;
    if (std::getenv("NO_COLOR") != nullptr) return s;
#ifdef _WIN32
    s.on = _isatty(_fileno(stdout)) != 0;
#else
    s.on = isatty(fileno(stdout)) != 0;
#endif
    return s;
  }

  std::string paint(const char *code, const std::string &s) const {
    if (!on) return s;
    return "\x1b[" + std::string(code) + "m" + s + "\x1b[0m";
  }
  std::string red(const std::string &s) const { return paint("31", s); }
  std::string green(const std::string &s) const { return paint("32", s); }
  std::string dim(const std::string &s) const { return paint("2", s); }
  std::string bold(const std::string &s) const { return paint("1", s); }
};

/* ---------- 工具 ---------- */

/// 递归收集 `.ths` 文件，目录内容按名字排序。
void filesIn(const fs::path &target, std::vector<fs::path> &out, size_t depth = 0) {
  if (depth >= 64 || out.size() >= 4096) throw ThesisError("目录扫描超过限制（深度 64，文件数 4096）");
#ifdef _WIN32
  const DWORD attributes = GetFileAttributesW(target.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
    throw ThesisError("目录扫描不接受重解析点: " + target.string());
#endif
  std::error_code ec;
  if (fs::is_symlink(target, ec)) throw ThesisError("目录扫描不接受符号链接: " + target.string());
  ec.clear();
  bool isDir = fs::is_directory(target, ec);
  if (ec) throw ThesisError("读不了 " + target.string() + ": " + ec.message()).withFile(target.string());
  if (isDir) {
    std::vector<std::string> names;
    for (const fs::directory_entry &e : fs::directory_iterator(target, ec)) {
      if (ec) break;
      if (names.size() >= 4096) throw ThesisError("目录条目超过限制 4096");
      names.push_back(e.path().filename().string());
    }
    if (ec) {
      throw ThesisError("读不了 " + target.string() + ": " + ec.message()).withFile(target.string());
    }
    std::sort(names.begin(), names.end());
    for (const std::string &name : names) filesIn(target / name, out, depth + 1);
  } else if (target.extension() == ".ths") {
    out.push_back(target);
  }
}

std::vector<fs::path> filesFor(const std::vector<std::string> &targets) {
  std::vector<fs::path> all;
  for (const std::string &t : targets) {
    const fs::path path = normalizedPath(fs::path(t));
    std::error_code ec;
    if (path.filename() == "thesis.toml" ||
        (fs::is_directory(path, ec) && fs::is_regular_file(path / "thesis.toml", ec)))
      all.push_back(path);
    else filesIn(path, all);
  }
  return all;
}

/// 打印时用的相对路径（和 `path.relative(process.cwd(), file)` 一样简短）。
///
/// 只有真的在当前目录下才剥前缀；`../examples/x.ths` 这种保持原样。
/// Windows 上按 `\` 连接，和旧版输出对齐。
std::string label(const fs::path &file) {
  fs::path shown = file;
  std::error_code ec;
  fs::path cwd = fs::current_path(ec);
  if (!ec) {
    auto base = cwd.begin();
    auto cur = file.begin();
    bool allMatched = true;
    for (; base != cwd.end(); ++base, ++cur) {
      if (cur == file.end() || *base != *cur) {
        allMatched = false;
        break;
      }
    }
    if (allMatched && cur != file.end()) {
      shown = fs::path();
      for (; cur != file.end(); ++cur) shown /= *cur;
    }
  }
  std::string text = shown.string();
#ifdef _WIN32
  std::replace(text.begin(), text.end(), '/', '\\');
#endif
  return text;
}

/// 读一个文件并展开它的 `import`。
///
/// 导入的展开方式是**扁平**的:被导入模块的 `fn` / `enum` / `const` 直接
/// 追加到同一个 `decls` 里,之后就当作同一个文件。理由写在 LANGUAGE.md:
/// thesis 不做重载也不做命名空间,一个名字在顶层只有一个含义 —— 这让
/// 「读这一行时有哪些名字」只取决于这一份展开后的声明表,而不取决于
/// 谁先被导入。
///
/// `seen` 是当前这条导入链上的文件(规范化过的绝对路径)。链上再遇到同一个
/// 文件就是环,报 `T0443`;而菱形导入(A 导入 B 和 C,B 和 C 都导入 D)
/// 是合法的 —— 那时 D 已经在 `loaded` 里,直接跳过,不会重复展开。
///
/// 导入列表留空表示「全部导入」;非空时只把点名的那些声明搬过来。
void expandImports(const fs::path &file, Program &out, std::vector<fs::path> &chain,
                   std::set<fs::path> &loaded, std::vector<std::string> &warnings) {
  std::error_code ec;
  fs::path canon = fs::weakly_canonical(file, ec);
  if (ec) throw ThesisError("无法解析导入路径: " + file.string());
  if (chain.size() > 64 || loaded.size() >= 256)
    throw ThesisError("模块导入超过限制（深度 64，模块数 256）");
  loaded.insert(canon);

  std::ifstream in(file, std::ios::binary);
  if (!in) {
    throw ThesisError("读不了文件:打开 " + file.string() + " 失败").withFile(file.generic_string());
  }
  std::ostringstream buf;
  buf << in.rdbuf();
  Compiled self = compileFrontend(buf.str(), file.generic_string());
  for (const std::string &w : self.warnings) warnings.push_back(w);

  // 先把本文件的声明抄下来(顺序就是书写顺序),再把导入的接在后面。
  std::vector<const Decl *> own;
  std::vector<const Decl *> imports;
  for (const Decl &d : self.program.decls) {
    (d.kind == Decl::Import ? imports : own).push_back(&d);
  }
  for (const Decl *d : own) out.decls.push_back(*d);

  for (const Decl *d : imports) {
    const ImportDecl &im = d->im;
    if (!im.alias.empty())
      throw ThesisError("import alias 尚未实现").at(im.line, 1).withFile(file.string());
    const fs::path importPath(im.path);
    if (importPath.has_root_path() || im.path.find(':') != std::string::npos ||
        std::any_of(importPath.begin(), importPath.end(), [](const fs::path &part) { return part == ".."; }))
      throw ThesisError("导入路径越界: " + im.path).at(im.line, 1).withFile(file.string());
    // 路径是字面量、相对当前文件:不做搜索路径。
    fs::path target = file.parent_path() / (im.path + ".ths");
    if (!fs::exists(target)) {
      throw ThesisError("导入的模块不存在:" + im.path)
          .withCode(DiagCode::ImportNotFound)
          .at(im.line, 1)
          .withFile(file.string())
          .withHint("`import build` 读的是同目录的 build.ths");
    }
    std::error_code e2;
    fs::path tcanon = fs::weakly_canonical(target, e2);
    if (e2) throw ThesisError("无法解析导入路径: " + target.string());
    const fs::path relative = tcanon.lexically_relative(canon.parent_path());
    if (relative.empty() || relative.has_root_path() || relative.begin()->string() == "..")
      throw ThesisError("导入路径越界: " + im.path).at(im.line, 1).withFile(file.string());

    if (std::find(chain.begin(), chain.end(), tcanon) != chain.end()) {
      throw ThesisError("模块循环导入:" + im.path)
          .withCode(DiagCode::ImportCycle)
          .at(im.line, 1)
          .withFile(file.string())
          .withHint("把两边共用的部分抽到第三个模块里，让它们都导入它");
    }
    // 已经展开过(菱形导入):跳过,不重复搬声明。
    if (loaded.count(tcanon)) continue;

    chain.push_back(tcanon);
    Program sub;
    expandImports(target, sub, chain, loaded, warnings);
    chain.pop_back();

    // 导入列表:空 = 全部。非空时只挑点名的,而名字必须在那个模块里存在。
    auto wanted = [&](const std::string &name) {
      if (im.names.empty()) return true;
      return std::find(im.names.begin(), im.names.end(), name) != im.names.end();
    };
    if (!im.names.empty()) {
      for (const std::string &n : im.names) {
        bool found = false;
        for (const Decl &d : sub.decls) {
          const std::string &dn =
              d.kind == Decl::Fn ? d.fn.name : (d.kind == Decl::Enum ? d.en.name : d.co.name);
          if (dn == n) {
            found = true;
            break;
          }
        }
        if (!found) {
          throw ThesisError("导入的名字不存在:" + n)
              .withCode(DiagCode::ImportUnknownName)
              .at(im.line, 1)
              .withFile(file.string())
              .withHint(im.path + ".ths 里没有声明 " + n);
        }
      }
    }
    for (const Decl &d : sub.decls) {
      const std::string &dn =
          d.kind == Decl::Fn ? d.fn.name : (d.kind == Decl::Enum ? d.en.name : d.co.name);
      if (!wanted(dn)) continue;
      out.decls.push_back(d);
    }
  }
}

Compiled loadSource(const fs::path &file) {
  Program program;
  std::vector<fs::path> chain;
  std::set<fs::path> loaded;
  std::vector<std::string> warnings;
  std::error_code ec;
  fs::path canon = fs::weakly_canonical(file, ec);
  chain.push_back(ec ? file : canon);
  expandImports(file, program, chain, loaded, warnings);
  program.file = file.string();

  Compiled result;
  result.program = std::move(program);
  result.warnings = std::move(warnings);
  result.file = file.string();

  // `tokens` 和 `ast` 只关心**命令行点名的那个文件**:导入进来的模块
  // 不该出现在这两个视图里 —— 那是另外几份文件的词法和语法,混进来
  // 就分不清「这一行是哪个文件写的」。
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    throw ThesisError("读不了文件:打开 " + file.string() + " 失败").withFile(file.generic_string());
  }
  std::ostringstream buf;
  buf << in.rdbuf();
  Compiled own = compileFrontend(buf.str(), file.string());
  result.lines = std::move(own.lines);
  result.tokens = std::move(own.tokens);
  return result;
}

Compiled load(const fs::path &target) {
  PackageGraph graph = resolvePackage(target);
  Program combined;
  std::vector<std::string> warnings;
  for (const fs::path &entry : graph.entries) {
    Compiled part = loadSource(entry);
    combined.decls.insert(combined.decls.end(), part.program.decls.begin(), part.program.decls.end());
    warnings.insert(warnings.end(), part.warnings.begin(), part.warnings.end());
  }
  combined.file = graph.entry.string();
  Compiled result;
  result.file = graph.entry.string();
  result.program = std::move(combined);
  result.warnings = std::move(warnings);
  std::ifstream in(graph.entry, std::ios::binary);
  std::ostringstream buf;
  buf << in.rdbuf();
  Compiled own = compileFrontend(buf.str(), graph.entry.string());
  result.lines = std::move(own.lines);
  result.tokens = std::move(own.tokens);
  std::set<std::string> names;
  for (const Decl &decl : result.program.decls) {
    if (!names.insert(decl.name()).second)
      throw ThesisError("名字 " + decl.name() + " 重复定义")
          .withCode(DiagCode::DuplicateName).withFile(result.file).at(decl.line(), 1)
          .withHint("函数、枚举和常量在包与导入展开后共用一个命名空间");
  }
  return result;
}

/* ---------- check ---------- */

int cmdCheck(const std::vector<std::string> &targets, const Style &st, std::ostream &out,
             ErrorFormat format) {
  size_t ok = 0;
  size_t warnings = 0;
  size_t failed = 0;

  for (const fs::path &file : filesFor(targets)) {
    Compiled compiled = load(file);
    // 类型推断也跑一遍:纯语义检查(比如 Result 的两支都有出路)只有在这一步
    // 才能做 —— 它需要信封上的签名,而规则检查那时还没有类型信息。
    // `check` 承诺的是「能编译的语义是过的」,所以这里和发射走同一条路径。
    try {
      inferTypes(compiled.program, /*requireExhaustive=*/true);
    } catch (ThesisError &e) {
      failed += 1;
      std::cerr << render(e, format) << "\n";
      continue;
    }
    ok += 1;
    warnings += compiled.warnings.size();
    std::string suffix;
    if (!compiled.warnings.empty()) {
      suffix = st.dim("  (" + std::to_string(compiled.warnings.size()) + " 条警告)");
    }
    out << st.green("ok") << "    " << label(file) << suffix << "\n";
    for (const std::string &msg : compiled.warnings) {
      out << "      " << st.dim("warning:") << " " << msg << "\n";
    }
  }

  out << "\n";
  std::string tail;
  if (warnings > 0) tail = "，" + std::to_string(warnings) + " 条警告";
  if (failed > 0) {
    out << st.red(std::to_string(failed) + " 个文件失败") << "，" << ok << " 个文件通过" << tail
        << "\n";
    return 1;
  }
  out << ok << " 个文件通过" << tail << "\n";
  return 0;
}

/* ---------- test ---------- */

struct ExampleCase {
  std::string fnName;
  std::string callText;
  /// 期望值的文本形式（编译期能算出来的部分）
  std::string expectedText;
  /// 期望值是否直接是 `Text`（决定比较时要不要补引号）
  bool isText = false;
  /// 指向 program 里原始 AST 节点
  const Expr *call = nullptr;
};

std::vector<ExampleCase> collectExamples(const Compiled &compiled, const Variants &variants) {
  std::vector<ExampleCase> out;
  for (const Decl &d : compiled.program.decls) {
    if (d.kind != Decl::Fn) continue;
    for (const Example &ex : d.fn.examples) {
      ExampleCase c;
      c.fnName = d.fn.name;
      c.callText = formatExpr(ex.call);
      c.expectedText = describeExpr(ex.expected, variants);
      c.isText = ex.expected.kind == ExprKind::Text;
      c.call = &ex.call;
      out.push_back(std::move(c));
    }
  }
  return out;
}

/// 跑 example 的方式：**整个文件编译成一个原生程序，一次跑完**。
///
/// 编译器没有「逐条求值」这回事，所以做法是：
///   1. 在同一个模块里发一个测试驱动，依次调用每条 example，按返回值类型选格式串，
///      打印一行「下标 tab 值」
///   2. 编译、运行、抓 stdout，把第 i 行的值和第 i 条 example 的期望对上
///
/// 期望值那一边不用跑：它的类型编译期就知道，`describeExpr` 直接算出文本形式
/// （`Text` 补引号、`Ok`/`Err` 抹掉标签、枚举变体换成编号），两边就能逐字比较。
int cmdTest(const std::vector<std::string> &targets, const Style &st, std::ostream &out) {
  // 先确认工具链在。没装的话下面每条 example 都会「失败」,
  // 那是把人往错的方向带——真正的问题和这份程序无关。
  requireToolchain();

  size_t passed = 0;
  size_t failed = 0;

  for (const fs::path &file : filesFor(targets)) {
    Compiled compiled = load(file);
    Variants variants = Variants::fromProgram(compiled.program);
    std::vector<ExampleCase> cases = collectExamples(compiled, variants);
    if (cases.empty()) continue;

    out << st.bold(label(file)) << "\n";

    std::vector<const Expr *> calls;
    calls.reserve(cases.size());
    for (const ExampleCase &c : cases) calls.push_back(c.call);

    std::vector<std::string> exec;
    try {
      exec = runExamples(compiled, calls);
    } catch (ThesisError &e) {
      // 编译不过：整个文件算失败，但要说清楚是哪个阶段出的问题
      for (const ExampleCase &c : cases) {
        failed += 1;
        out << "    " << st.red("FAIL") << "  " << c.callText << "\n";
      }
      out << "      " << st.red("错误") << " " << e.message << "\n";
      if (!e.hint.empty()) out << "      " << st.dim(e.hint) << "\n";
      out << "\n";
      continue;
    }

    std::string lastFn;
    bool hasLast = false;
    for (size_t i = 0; i < cases.size(); ++i) {
      const ExampleCase &c = cases[i];
      if (!hasLast || lastFn != c.fnName) {
        out << "  " << st.dim("fn") << " " << c.fnName << "\n";
        lastFn = c.fnName;
        hasLast = true;
      }

      // 驱动打印的是 `<下标>\t<值>`，剥掉前缀拿回值。
      // 值本身可能含换行（多行文本），所以按第一个 tab 切，不要整行比较。
      std::string raw = i < exec.size() ? exec[i] : std::string();
      std::string got;
      size_t tab = raw.find('\t');
      if (tab == std::string::npos) {
        got = raw;
      } else {
        got = raw.substr(tab + 1);
      }
      // `%s` 打印出来的字面内容不带引号，Text 要按类型补上。
      if (c.isText) got = quote(got);

      if (got == c.expectedText) {
        passed += 1;
        out << "    " << st.green("ok") << "    " << c.callText << " => " << c.expectedText << "\n";
      } else {
        failed += 1;
        out << "    " << st.red("FAIL") << "  " << c.callText << "\n";
        out << "          " << st.dim("期望") << " " << c.expectedText << "\n";
        out << "          " << st.dim("实际") << " " << got << "\n";
      }
    }
    out << "\n";
  }

  size_t total = passed + failed;
  if (failed == 0) {
    out << st.green(std::to_string(total) + " 个例子通过") << "\n";
    return 0;
  }
  out << st.red(std::to_string(failed) + " 个失败") << " / " << total << " 个例子\n";
  return 1;
}

int cmdBuild(const std::string &target, const Style &st, std::ostream &out) {
  PackageGraph graph = resolvePackage(fs::path(target));
  if (graph.entries.size() == 1 && fs::path(target).extension() == ".ths")
    throw ThesisError("build 需要 thesis.toml 项目");
  Compiled compiled = load(graph.root);
  std::filesystem::path built = buildExecutable(compiled);
  std::filesystem::path destination = graph.root / "build";
  std::error_code ec;
  fs::create_directories(destination, ec);
  if (ec) throw ThesisError("无法创建构建目录 " + destination.string() + ":" + ec.message());
  fs::path output = destination / graph.root.filename();
#ifdef _WIN32
  output += ".exe";
#endif
  fs::copy_file(built, output, fs::copy_options::overwrite_existing, ec);
  if (ec) throw ThesisError("无法写入构建产物 " + output.string() + ":" + ec.message());
  discardBuild(built.string(), 0);
  out << st.green("built") << "    " << output.string() << "\n";
  return 0;
}

/* ---------- run ---------- */

int cmdRun(const std::string &file, const Style &st, std::ostream &out, const std::string &arg0) {
  // IPC authentication and JIT stream handling are not release-ready.
  requireToolchain();
  Compiled compiled = load(fs::path(file));
  for (const std::string &w : compiled.warnings) {
    out << st.dim("warning:") << " " << w << "\n";
  }
  out.flush();
  const std::string exe = buildExecutable(compiled);
  const int code = inheritProcess(exe, {});
  discardBuild(exe, code);
  return code;
}

/* ---------- 调试 ---------- */

int cmdTokens(const std::string &file, const Style &st, std::ostream &out) {
  Compiled compiled = load(fs::path(file));
  for (const Token &t : compiled.tokens) {
    if (t.kind == TokenKind::Newline) {
      out << st.dim("NEWLINE") << "\n";
      continue;
    }
    std::string value;
    switch (t.vk) {
      case ValueKind::None: break;
      case ValueKind::Int: value = std::to_string(t.intValue); break;
      case ValueKind::Symbol: value = debugQuote(t.strValue); break;
      case ValueKind::Text: value = jsonQuote(t.strValue); break;
    }
    // 类型名和值之间固定 9 列宽（padEnd(8) + 1 个空格）。
    std::string padded(t.kindName());
    if (padded.size() < 8) padded += std::string(8 - padded.size(), ' ');
    out << padded << " " << value << "  " << st.dim("@" + std::to_string(t.line) + ":" +
                                                      std::to_string(t.col)) << "\n";
  }
  return 0;
}

int cmdAst(const std::string &file, std::ostream &out) {
  Compiled compiled = load(fs::path(file));
  out << programToJson(compiled.program) << "\n";
  return 0;
}

/// 打印前端生成的 LLVM IR。
///
/// 这是排查后端问题时最有用的命令——比看汇编近得多,又能看出所有类型和
/// 基本块是不是对的。不需要 clang 也能用:这一段只建模块,不落盘、不链接。
int cmdEmit(const std::string &file, std::ostream &out) {
  Compiled compiled = load(fs::path(file));
  out << compileIR(compiled);
  return 0;
}

/* ---------- 码表 ---------- */

/// 列出全部诊断码。发现不了的东西就没法用——`explain` 需要一个入口。
int cmdCodes(std::ostream &out) {
  for (size_t i = 0; i < diagCodeCount(); ++i) {
    DiagCode code = diagCodeAt(i);
    // 编号补足 8 列,标题从第 9 列开始;和 tokens 那种定宽对齐同一个路子。
    std::string id = codeId(code);
    id += std::string(8 - id.size(), ' ');
    out << id << codeTitle(code) << "\n";
  }
  out << "\n" << diagCodeCount() << " 条诊断码；thesis explain T0101 看某一条的说明\n";
  return 0;
}

int cmdExplain(const std::string &id, std::ostream &out) {
  DiagCode code = codeFromId(id);
  if (code == DiagCode::None) {
    throw ThesisError("没有 " + id + " 这个诊断码").withHint("thesis codes 列出全部码表");
  }
  out << id << "  " << codeTitle(code) << "\n\n" << stdoutText().displayable(codeExplain(code))
      << "\n";
  return 0;
}

/* ---------- format ---------- */

int cmdFormat(const std::vector<std::string> &args, std::ostream &out) {
  const bool check = !args.empty() && args[0] == "--check";
  if (args.size() != (check ? 2u : 1u) || args.back() == "--check")
    throw ThesisError("用法: thesis format [--check] <文件>");
  const std::string &file = args.back();
  std::error_code ec;
  if (!fs::is_regular_file(fs::path(file), ec))
    throw ThesisError("不是可读的普通文件: " + file).withFile(file);
  std::ifstream in(fs::path(file), std::ios::binary);
  if (!in) throw ThesisError("读不了 " + file).withFile(file);
  std::ostringstream buf;
  buf << in.rdbuf();
  if (in.bad()) throw ThesisError("读取失败: " + file).withFile(file);
  const std::string source = buf.str();
  const std::string formatted = formatSource(source, file);
  if (check) return formatted == source ? 0 : 1;
#ifdef _WIN32
  // Prevent CRT newline translation from changing CRLF inside raw literals.
  out.flush();
  const int mode = _setmode(_fileno(stdout), _O_BINARY);
  if (mode == -1) throw ThesisError("无法设置 formatter 输出模式");
#endif
  out.write(formatted.data(), static_cast<std::streamsize>(formatted.size()));
  out.flush();
#ifdef _WIN32
  _setmode(_fileno(stdout), mode);
#endif
  if (!out) throw ThesisError("formatter 输出失败");
  return 0;
}

/* ---------- 诊断输出格式 ---------- */

/// 从 argv 里摘掉选项，返回剩下的位置参数。
///
/// 只认 `--error-format=值` 这一种写法：给空格式再开一条解析路径，就要再管一遍
/// 「空格后面跟的是不是又一个选项」这类边界，而这里只有一个选项。
std::vector<std::string> stripFlags(const std::vector<std::string> &argv, ErrorFormat &format) {
  const std::string prefix = "--error-format=";
  std::vector<std::string> rest;
  for (const std::string &a : argv) {
    if (a.rfind(prefix, 0) == 0) {
      const std::string value = a.substr(prefix.size());
      if (value == "human") format = ErrorFormat::Human;
      else if (value == "short") format = ErrorFormat::Short;
      else if (value == "json") format = ErrorFormat::Json;
      else
        throw ThesisError("--error-format 只认 human / short / json，给的是 " + value)
            .withHint("例子：thesis check --error-format=json a.ths");
      continue;
    }
    // `--jit-host` 是命令本身,不是选项:它必须原样留着给 runCli 分派到宿主模式。
    if (a == kJitHostCommand) {
      rest.push_back(a);
      continue;
    }
    if (a.rfind("--", 0) == 0 && a != "--help" &&
        !(a == "--check" && !rest.empty() && rest[0] == "format")) {
      throw ThesisError("未知选项 " + a).withHint("thesis --help 看全部选项");
    }
    rest.push_back(a);
  }
  return rest;
}

/// 同一个 `ThesisError` 的三种渲染。
///
/// 三者读的是同一组字段，所以「人看到的」和「工具看到的」不可能对不上——
/// 这也是为什么错误码可以后加：加在结构上，而不是加在某一种文案里。
std::string render(const ThesisError &err, ErrorFormat format) {
  switch (format) {
    case ErrorFormat::Short: return err.formatShort();
    case ErrorFormat::Json: return err.formatJson();
    case ErrorFormat::Human: break;
  }
  return err.format();
}

const char *const kUsage =
    "用法: thesis <命令> [选项] <文件或目录>\n"
    "\n"
    "  check    只做检查（词法 / 语法 / 规则）\n"
    "  test     跑文件里所有的 example（需要 LLVM）\n"
    "  build    构建项目到 build/\n"
    "  run      编译并执行 main（需要 LLVM）\n"
    "  emit     打印生成的 LLVM IR\n"
    "  tokens   打印 token 流（调试）\n"
    "  ast      打印 AST（调试）\n"
    "  format   格式化单个文件到 stdout（--check 只检查）\n"
    "  codes    列出全部诊断码\n"
    "  explain  讲清一条诊断码（thesis explain T0101）\n"
    "\n"
    "选项:\n"
    "  --error-format=human|short|json   诊断怎么打印（默认 human）\n"
    "\n"
    "例子:\n"
    "  thesis test examples/\n"
    "  thesis run  examples/main.ths\n"
    "  thesis emit examples/greet.ths\n"
    "  thesis check --error-format=json examples/bad.ths";

int runCli(const std::vector<std::string> &argv, std::ostream &out, ErrorFormat errorFormat,
           const std::string &arg0) {
  Style st = Style::detect();

  if (argv.empty()) {
    out << kUsage << "\n";
    return 0;
  }
  const std::string &cmd = argv[0];
  // 宿主模式:同一个二进制,另一条入口。它不解析任何命令行选项。
  if (cmd == kJitHostCommand) throw ThesisError("JIT host disabled pending IPC authentication and stream fixes");
  if (cmd == "-h" || cmd == "--help") {
    out << kUsage << "\n";
    return 0;
  }
  if (cmd == "codes") return cmdCodes(out);

  std::vector<std::string> args(argv.begin() + 1, argv.end());
  if (args.empty()) {
    std::cerr << kUsage << "\n";
    return 1;
  }

  if (cmd == "format") return cmdFormat(args, out);
  if (cmd == "check") return cmdCheck(args, st, out, errorFormat);
  if (cmd == "test") return cmdTest(args, st, out);
  if (cmd == "build") return cmdBuild(args[0], st, out);
  if (cmd == "run") return cmdRun(args[0], st, out, arg0);
  if (cmd == "tokens") return cmdTokens(args[0], st, out);
  if (cmd == "ast") return cmdAst(args[0], out);
  if (cmd == "emit") return cmdEmit(args[0], out);
  if (cmd == "explain") return cmdExplain(args[0], out);

  std::cerr << "未知命令 " << cmd << "\n\n" << kUsage << "\n";
  return 1;
}

}  // namespace

/* ---------- 入口 ---------- */

int mainCli(const std::vector<std::string> &argv) {
  stdoutText().attach(std::cout);
  std::ostream &out = std::cout;
  ErrorFormat format = ErrorFormat::Human;
  try {
    int code = runCli(stripFlags(argv, format), out, format, argv.empty() ? "" : argv[0]);
    out.flush();
    stdoutText().flush();
    return code;
  } catch (ThesisError &err) {
    Style st = Style::detect();
    out.flush();
    // 机器读的格式不能带颜色：转义序列会混进 JSON 字符串里。
    std::string text = render(err, format);
    std::cerr << (format == ErrorFormat::Human ? st.red(text) : text) << "\n";
    return 1;
  } catch (std::exception &err) {
    // 走到这里说明是内部不一致（LLVM 抛的东西、越界……）。
    // 给一行诊断，不要甩一屏 backtrace 给使用者。
    out.flush();
    std::cerr << "内部错误：" << err.what() << "（这是 bug，不是你的程序的问题）\n";
    return 1;
  }
}

/// 主线程的栈在 Windows 上只有 1 MB，而语法分析和求值都是递归的：
/// 一轮深嵌套的表达式在 debug 构建里能吃掉好几 KB 一层。
///
/// 所以整个程序跑在显式指定栈大小的线程上，让「嵌套太深」这件事
/// 只由语言自己的深度上限决定，而不是由操作系统的默认值决定。
int cliExitCode(int argc, char **argv, unsigned stackBytes) {
  std::vector<std::string> args;
  args.reserve(static_cast<size_t>(argc > 0 ? argc - 1 : 0));
  for (int i = 1; i < argc; ++i) args.push_back(std::string(argv[i]));

#ifdef _WIN32
  struct Pack {
    std::vector<std::string> *argv;
    int code;
  } pack{&args, 1};

  uintptr_t handle = _beginthreadex(
      nullptr, stackBytes,
      [](void *p) -> unsigned {
        auto *pack = static_cast<Pack *>(p);
        pack->code = mainCli(*pack->argv);
        return static_cast<unsigned>(pack->code);
      },
      &pack, 0, nullptr);
  if (handle == 0) {
    std::cerr << "无法创建主线程\n";
    return 1;
  }
  WaitForSingleObject(reinterpret_cast<HANDLE>(handle), INFINITE);
  CloseHandle(reinterpret_cast<HANDLE>(handle));
  return pack.code;
#else
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, stackBytes);
  struct Pack {
    std::vector<std::string> *argv;
    int code;
  } pack{&args, 1};
  pthread_t thread;
  if (pthread_create(&thread, &attr,
                     [](void *p) -> void * {
                       auto *pack = static_cast<Pack *>(p);
                       pack->code = mainCli(*pack->argv);
                       return nullptr;
                     },
                     &pack) != 0) {
    std::cerr << "无法创建主线程\n";
    return 1;
  }
  pthread_attr_destroy(&attr);
  pthread_join(thread, nullptr);
  return pack.code;
#endif
}

}  // namespace thesis
