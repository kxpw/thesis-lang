// 包相关的三条命令：`api-diff` / `docs` / `audit`。
//
// 从 `cli.cpp` 搬出来的（那个文件顶到行数上限了）。这里只放和后端无关的部分：
// 读包图、比公开签名、由 `intent`/`example` 生成页面、按签名审计能力。
// `ErrorFormat` / `Style` / `render` 在 `cli_internal.h` 里，和 `cli.cpp` 共用一份。
#include <algorithm>
#include <filesystem>
#include <map>
#include <ostream>
#include <set>
#include <string>
#include <vector>

#include "cli_internal.h"
#include "error.h"
#include "format.h"
#include "imports.h"
#include "package.h"
#include "examples.h"
#include "run.h"
#include "supply.h"
#include "toolchain.h"
#include "types.h"

namespace thesis {
namespace fs = std::filesystem;

namespace {
/// `api-diff` 把旧 example 挂到新实现上跑之前要先过一遍后端检查
/// （和 `cli.cpp` 的 `checkProgram` 同一条：先看例子能不能编，再谈结果）。
void checkProgram(Compiled &compiled) {
  checkBackend(compiled, collectExampleSpecs(compiled.program));
}
}  // namespace

struct PublicApi {
  std::map<std::string, std::string> functions;
  std::vector<std::string> order;  ///< 源码顺序，只给输出用
};

/// 读一份包入口的公开面。`pub` 一个都没有时，按旧模块的约定**全部导出**
/// （LANGUAGE.md §3.5「可见性按文件确定」）。

PublicApi readPublicApi(const Program &program) {
  PublicApi api;
  const bool anyPub = hasAnyPublic(program);
  for (const Decl &d : program.decls) {
    const bool exported = (d.kind == Decl::Fn || d.kind == Decl::Enum || d.kind == Decl::Const) &&
                          (anyPub ? d.isPublic : true);
    if (!exported) continue;
    std::string signature;
    if (d.kind == Decl::Fn) {
      if (!d.fn.genericOrigin.empty()) continue;  // 特化出来的副本不是声明
      signature = functionSignature(d.fn, d.isPublic);
      api.functions[d.fn.name] = signature;
    } else if (d.kind == Decl::Enum) {
      signature = "enum " + d.en.name + " { ";
      for (size_t i = 0; i < d.en.variants.size(); ++i) {
        if (i) signature += ", ";
        signature += d.en.variants[i].name;
        if (!d.en.variants[i].params.empty()) {
          signature += "(";
          for (size_t k = 0; k < d.en.variants[i].params.size(); ++k) {
            if (k) signature += ", ";
            signature += typeRefText(d.en.variants[i].params[k].ty);
          }
          signature += ")";
        }
      }
      signature += " }";
      api.functions["enum " + d.en.name] = signature;
    } else {
      signature = "const " + d.co.name;
      if (d.co.hasAnno) signature += ": " + typeRefText(d.co.anno);
      api.functions["const " + d.co.name] = signature;
    }
    api.order.push_back(signature);
  }
  return api;
}

/// 一条要重跑的旧 example。
struct DiffExample {
  std::string function;
  std::string call;
  std::string expected;
  std::string intent;
  bool compiled = true;
  bool passed = false;
  std::string actual;
};

/// 一条结论（设计稿 §6.4）。人读和机器读都从它渲染，两边不可能对不上。
struct DiffFinding {
  enum Kind { Added, Removed, Changed, ExampleFailed } kind = Added;
  std::string name;
  std::string before;
  std::string after;
  DiffExample example;
};

const char *findingKindName(DiffFinding::Kind kind) {
  switch (kind) {
    case DiffFinding::Added: return "added";
    case DiffFinding::Removed: return "removed";
    case DiffFinding::Changed: return "changed";
    case DiffFinding::ExampleFailed: return "example";
  }
  return "added";
}

/// 旧版本的 example 在新版本上的判定（设计稿 §6.3）。
///
/// **怎么跑**：`example` 的语法规定它必须调用**它所在的那个函数**
/// （`T0207` ExampleWrongCallee），所以不能另写一个壳函数挂上去。这里走的路是：
///
///   1. 取新版本入口的源码文本；
///   2. 对旧版本里**每一条** example，如果它调用的函数在新版本里还在，就把
///      「那一行 `example … => …`」按名字挂到新版本里同名函数的 `intent` 后面
///      —— 也就是**扩展**那个函数自己的例子清单，而不是伪造调用；
///   3. 合成一份临时 `.ths`，`loadImports` + `runExamples` 跑它，只读回来
///      属于旧例子那些行的结果。
///
/// 为什么改文本而不是改 AST：新版本入口是**依赖的源码**，只能读；而
/// `package.cpp` 的依赖边界不允许把文件写到包目录里。临时文件放在包目录**之外**，
/// 由 `loadImports` 之外的入口表带进来，是唯一一条不动任何边界的手续。
///
/// 已知局限（写进 PHASE-4.2）：函数被删、或者签名变得让旧调用的实参类型对不上时，
/// 旧 example 根本编译不过。那种情况归到「删函数 / 改签名」那一类结论里，
/// 不在这里重复报一次。
void runOldExamplesOnNew(const fs::path &newEntry, const std::vector<DiffExample> &examplesIn,
                         std::vector<DiffExample> &examplesOut) {
  examplesOut = examplesIn;
  if (examplesOut.empty()) return;
  const std::string text = readTextFile(newEntry);
  std::vector<std::string> lines;
  {
    size_t row = 0;
    while (row <= text.size()) {
      const size_t nl = text.find('\n', row);
      const size_t end = nl == std::string::npos ? text.size() : nl;
      std::string line = text.substr(row, end - row);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      lines.push_back(line);
      if (nl == std::string::npos) break;
      row = nl + 1;
    }
  }

  // 每一行属于哪个函数：一个函数从它的 `fn` 行开始，到下一个**顶格**的非空行结束。
  std::vector<std::string> owner(lines.size());
  std::string current;
  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string &line = lines[i];
    if (line.empty() || line[0] == ' ' || line[0] == '\t' || line[0] == '#') {
      owner[i] = current;
      continue;
    }
    current.clear();
    const size_t fnAt = line.rfind("fn ", 0) == 0 ? 0 : (line.rfind("pub fn ", 0) == 0 ? 4 : std::string::npos);
    if (fnAt != std::string::npos) {
      size_t at = fnAt + 3;
      while (at < line.size() && line[at] == ' ') ++at;
      const size_t begin = at;
      while (at < line.size() && ((line[at] >= 'a' && line[at] <= 'z') || (line[at] >= 'A' && line[at] <= 'Z') ||
                                  (line[at] >= '0' && line[at] <= '9') || line[at] == '_'))
        ++at;
      current = line.substr(begin, at - begin);
    }
    owner[i] = current;
  }

  // 每个函数「最后一条 example（或 intent）所在行」—— 插在它后面，格式不变。
  std::map<std::string, size_t> insertAfter;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (owner[i].empty()) continue;
    const std::string &line = lines[i];
    const size_t at = line.find_first_not_of(" \t");
    if (at == std::string::npos) continue;
    if (line.compare(at, 7, "example") == 0 || line.compare(at, 6, "intent") == 0) insertAfter[owner[i]] = i;
  }

  std::vector<size_t> slots;  // 哪些旧例子真的挂上去了，以及挂在哪一步
  std::vector<std::string> appended(lines.size(), std::string());
  // 每个函数追加了几条 —— 结果要靠它把「新版本自己的例子」跳过去。
  std::map<std::string, size_t> appendedPerOwner;
  size_t slot = 0;
  for (const DiffExample &example : examplesIn) {
    const size_t paren = example.call.find('(');
    const std::string callee = paren == std::string::npos ? example.call : example.call.substr(0, paren);
    auto where = insertAfter.find(callee);
    if (where == insertAfter.end()) {
      examplesOut[slot].compiled = false;  // 函数没了 —— 归到「删函数」那一类
      ++slot;
      continue;
    }
    appended[where->second] += "  example " + example.call + " => " + example.expected + "\n";
    ++appendedPerOwner[callee];
    slots.push_back(slot);
    ++slot;
  }
  if (slots.empty()) return;

  std::string source;
  for (size_t i = 0; i < lines.size(); ++i) {
    source += lines[i];
    source += "\n";
    if (!appended[i].empty()) source += appended[i];
  }

  std::error_code ec;
  const fs::path beside = newEntry.parent_path() / ".thesis-api-diff.ths";
  // **只把合成的这一份当入口**：它已经含有新版本入口的全部源码（我们只是往几个
  // 函数体里插了几行 example）。再加上原来的入口会让每个声明出现两次
  // （T0301「名字重复定义」）。它放在新版本入口**同级**，`import` 的相对路径
  // 才和原文件一致；用完立刻删掉，失败也删。
  writeTextFile(beside, source);
  // 先**单独**把文本过一遍前端：`check` 那一层（词法 / 语法 / 规则）的报错在
  // 这里就能拿到，「旧例子在新版本上编译不过」是它的一个正常结论，不是异常。
  //
  // 为什么不在 `loadImports` 外面包一层 try：`loadImports` 在 `imports.cpp`
  // 里跨了多层调用，MSVC `/MT` 下把它的诊断接出来意味着一个跨模块的异常边界，
  // 而这里要的只是一个布尔结论。`compileFrontend` 是同一套前端，报的错也一模一样。
  bool loaded = false;
  Compiled compiled;
  // `compileFrontend` 只做词法 / 语法 / 规则；**example 的实参类型**要等类型推断
  // 才查出来，而那一步在 `loadImports` 之后。所以这里照 `check` 的做法把后半段
  // 也跑一遍：`checkProgram` 就是「这份程序能编译吗」的答案。
  try {
    Compiled probe = compileFrontend(source, beside.generic_string());
    checkProgram(probe);
    loaded = true;
  } catch (const ThesisError &) {
    loaded = false;
  }
  if (loaded) {
    try {
      compiled = loadImports({beside}, beside);
    } catch (const ThesisError &) {
      loaded = false;
    }
  }
  fs::remove(beside, ec);
  if (!loaded) {
    for (DiffExample &entry : examplesOut) entry.compiled = false;
    return;
  }
  const auto specs = collectExampleSpecs(compiled.program);
  ExampleRun run = runExamples(compiled, specs, false);
  // 按「第几条 example 属于哪个函数」把结果对回去：specs 的顺序就是
  // `collectExampleSpecs` 的顺序（按 decl 顺序、每个 owner 的 examples 顺序），
  // 和我们在文本里追加的顺序一致。
  std::map<std::string, std::vector<size_t>> byOwner;
  for (size_t i = 0; i < specs.size(); ++i) byOwner[specs[i].owner->name].push_back(i);
  std::map<std::string, size_t> used;
  for (const size_t s : slots) {
    const DiffExample &example = examplesIn[s];
    const size_t paren = example.call.find('(');
    const std::string callee = paren == std::string::npos ? example.call : example.call.substr(0, paren);
    const auto found = byOwner.find(callee);
    if (found == byOwner.end()) continue;
    const std::vector<size_t> &list = found->second;
    // 新版本自己的例子排在前，旧例子是追加在后面的 —— 跳过前者。
    const size_t added = appendedPerOwner[callee];
    const size_t skip = list.size() > added ? list.size() - added : 0;
    const size_t index = skip + used[callee]++;
    if (index >= list.size()) continue;
    const ExampleResult &result = run.results.at(list[index]);
    examplesOut[s].passed = result.passed;
    examplesOut[s].actual = result.actual;
  }
}

int cmdApiDiff(const std::vector<std::string> &args, const Style &st, std::ostream &out,
               ErrorFormat format) {
  if (args.size() != 2)
    throw ThesisError("用法: thesis api-diff <旧> <新>").withHint("两个参数都是包的目录或 thesis.toml");
  const bool machine = format == ErrorFormat::Json;
  const auto loadEntry = [](const std::string &target) {
    PackageGraph graph = resolvePackage(target);
    return graph.entry;
  };
  const fs::path oldEntry = loadEntry(args[0]);
  const fs::path newEntry = loadEntry(args[1]);
  const auto readApi = [](const fs::path &entry) {
    const std::string text = readTextFile(entry);
    Compiled compiled = compileFrontend(text, entry.generic_string());
    return compiled.program;
  };
  const Program oldProgram = readApi(oldEntry);
  const Program newProgram = readApi(newEntry);
  const PublicApi before = readPublicApi(oldProgram);
  const PublicApi after = readPublicApi(newProgram);

  std::vector<DiffFinding> findings;
  for (const auto &pair : before.functions) {
    auto it = after.functions.find(pair.first);
    if (it == after.functions.end()) {
      DiffFinding f;
      f.kind = DiffFinding::Removed;
      f.name = pair.first;
      f.before = pair.second;
      findings.push_back(f);
      continue;
    }
    if (it->second != pair.second) {
      DiffFinding f;
      f.kind = DiffFinding::Changed;
      f.name = pair.first;
      f.before = pair.second;
      f.after = it->second;
      findings.push_back(f);
    }
  }
  for (const auto &pair : after.functions) {
    if (before.functions.count(pair.first) != 0) continue;
    DiffFinding f;
    f.kind = DiffFinding::Added;
    f.name = pair.first;
    f.after = pair.second;
    findings.push_back(f);
  }

  // 旧版本的 example：用新版本的实现跑。
  std::vector<DiffExample> oldExamples;
  for (const Decl &d : oldProgram.decls) {
    if (d.kind != Decl::Fn || !d.fn.genericOrigin.empty()) continue;
    for (const Example &example : d.fn.examples) {
      DiffExample e;
      e.function = d.fn.name;
      e.call = formatExpr(example.call);
      e.expected = formatExpr(example.expected);
      e.intent = d.fn.intent.text;
      oldExamples.push_back(e);
    }
  }
  std::vector<DiffExample> results;
  bool examplesRan = false;
  if (!oldExamples.empty()) {
    // 「旧 example 在新版本上跑」要真的**执行**，所以需要 clang。没有的话
    // 不要假装判过：输出里明说跳过了，退出码按签名结论算。
    bool haveClang = false;
    try {
      Toolchain::find();
      haveClang = true;
    } catch (const ThesisError &) {
      haveClang = false;
    }
    if (haveClang) {
      std::vector<DiffExample> evaluated;
      runOldExamplesOnNew(newEntry, oldExamples, evaluated);
      examplesRan = true;
      for (DiffExample &e : evaluated) {
        if (e.compiled && !e.passed) {
          DiffFinding f;
          f.kind = DiffFinding::ExampleFailed;
          f.name = e.function;
          f.example = e;
          findings.push_back(f);
        }
      }
      results = evaluated;
    }
  }

  size_t breaking = 0, compatible = 0;
  for (const DiffFinding &f : findings) {
    if (f.kind == DiffFinding::Added) ++compatible;
    else ++breaking;
  }

  if (machine) {
    for (const DiffFinding &f : findings) {
      switch (f.kind) {
        case DiffFinding::Added:
        case DiffFinding::Removed:
        case DiffFinding::Changed:
          // `jsonQuote` 自己带引号，所以拼接时不要再补一层。
          out << "{\"schema_version\":1,\"kind\":\"change\",\"change\":\"" << findingKindName(f.kind)
              << "\",\"symbol\":" << jsonQuote(f.name) << ",\"signature\":"
              << jsonQuote(f.kind == DiffFinding::Removed ? f.before : f.after);
          if (f.kind == DiffFinding::Changed) out << ",\"previous\":" << jsonQuote(f.before);
          out << "}\n";
          break;
        case DiffFinding::ExampleFailed:
          out << "{\"schema_version\":1,\"kind\":\"example\",\"function\":" << jsonQuote(f.name)
              << ",\"call\":" << jsonQuote(f.example.call) << ",\"expected\":"
              << jsonQuote(f.example.expected) << ",\"actual\":" << jsonQuote(f.example.actual)
              << ",\"status\":\"fail\",\"intent\":" << jsonQuote(f.example.intent) << "}\n";
          break;
      }
    }
    out << "{\"schema_version\":1,\"kind\":\"summary\",\"breaking\":" << breaking
        << ",\"compatible\":" << compatible << ",\"examples_rerun\":" << (examplesRan ? results.size() : 0)
        << "}\n";
  } else {
    for (const DiffFinding &f : findings) {
      switch (f.kind) {
        case DiffFinding::Added:
          out << st.green("added") << "     " << f.after << "\n";
          break;
        case DiffFinding::Removed:
          out << st.red("removed") << "   " << f.before << "\n";
          break;
        case DiffFinding::Changed:
          out << st.red("changed") << "   " << f.after << "\n";
          out << "          " << st.dim("旧") << "  " << f.before << "\n";
          break;
        case DiffFinding::ExampleFailed:
          out << st.red("example") << "   旧版本的一条例子在新版本上不通过：" << f.example.call << " => "
              << f.example.expected << "\n";
          out << "          " << st.dim("实际") << " " << f.example.actual << "\n";
          out << "          " << st.dim("intent") << " " << f.example.intent << "\n";
          break;
      }
    }
    if (!examplesRan && !oldExamples.empty())
      out << st.dim("（没找到 clang：跳过了旧 example 的重跑，行为变更没有判定）") << "\n";
    if (breaking == 0)
      out << "\n" << st.green("没有破坏性变更") << "（非破坏性 " << compatible << " 处）\n";
    else
      out << "\n" << st.red("破坏性 " + std::to_string(breaking) + " 处") << "，非破坏性 " << compatible
          << " 处\n";
  }
  return breaking == 0 ? 0 : 1;
}

/* ---------- 包页面 ---------- */

std::string escapeHtml(const std::string &text) {
  std::string out;
  for (const char c : text) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out.push_back(c);
    }
  }
  return out;
}

/// `thesis docs [<包路径>] [--output-format=markdown|html] [--out <文件>]`
///
/// 页面的每一段都来自源码（设计稿 §7）：公开 `fn` 的 `intent` 是正文，
/// 它的 `example` 是代码块；公开 `enum` / `const` 各占一行。**不需要另写文档。**
///
/// 为什么是 `--output-format` 而不是更顺手的 `--format`：`--format` 已经是
/// **诊断**的渲染格式（`--format=human|short|json`，ROADMAP 3.1 的机器接口），
/// 而 `stripFlags` 在分派到子命令**之前**就把它摘走了。两个不同的东西共用一个
/// 选项名，读的人迟早会写出 `thesis docs --format=json`。
int cmdDocs(const std::vector<std::string> &argvIn, const Style &st, std::ostream &out) {
  std::vector<std::string> args = argvIn;
  std::string formatName = "markdown";
  std::string outPath;
  for (size_t i = 0; i < args.size();) {
    const std::string &a = args[i];
    if (a.rfind("--output-format=", 0) == 0) {
      formatName = a.substr(16);
      args.erase(args.begin() + i);
      continue;
    }
    if (a == "--output-format") {
      if (i + 1 >= args.size()) throw ThesisError("--output-format 后面要跟 markdown 或 html");
      formatName = args[i + 1];
      args.erase(args.begin() + i, args.begin() + i + 2);
      continue;
    }
    if (a.rfind("--out=", 0) == 0) {
      outPath = a.substr(6);
      args.erase(args.begin() + i);
      continue;
    }
    if (a == "--out") {
      if (i + 1 >= args.size()) throw ThesisError("--out 后面要跟一个文件路径");
      outPath = args[i + 1];
      args.erase(args.begin() + i, args.begin() + i + 2);
      continue;
    }
    ++i;
  }
  if (args.size() > 1)
    throw ThesisError("用法: thesis docs [<包路径>] [--output-format=markdown|html] [--out <文件>]");
  if (formatName != "markdown" && formatName != "md" && formatName != "html")
    throw ThesisError("docs 只认 --output-format=markdown 或 --output-format=html，给的是 " + formatName);
  const bool html = formatName == "html";

  const fs::path root = projectRoot(args.empty() ? "" : args[0]);
  const Manifest manifest = parseManifest(root / "thesis.toml");
  PackageGraph graph = resolvePackage(root);
  const std::string text = readTextFile(graph.entry);
  Compiled compiled = compileFrontend(text, graph.entry.generic_string());
  const PublicApi api = readPublicApi(compiled.program);

  std::string page;
  if (html) {
    page += "<!doctype html>\n<html lang=\"zh\">\n<head>\n<meta charset=\"utf-8\">\n<title>";
    page += escapeHtml(manifest.name);
    page += "</title>\n</head>\n<body>\n<h1>" + escapeHtml(manifest.name) + "</h1>\n";
    page += "<p>edition " + escapeHtml(manifest.edition);
    if (!manifest.version.empty()) page += " · version " + escapeHtml(manifest.version);
    page += "</p>\n";
  } else {
    page += "# " + manifest.name + "\n\n";
    page += "edition " + manifest.edition;
    if (!manifest.version.empty()) page += " · version " + manifest.version;
    page += "\n";
  }

  // 顺序按源码出现顺序：作者已经排过版了，生成器不重排（设计稿 §7）。
  const bool anyPub = hasAnyPublic(compiled.program);
  for (const Decl &d : compiled.program.decls) {
    const bool exported = (d.kind == Decl::Fn || d.kind == Decl::Enum || d.kind == Decl::Const) &&
                          (anyPub ? d.isPublic : true);
    if (!exported) continue;
    if (d.kind == Decl::Fn) {
      if (!d.fn.genericOrigin.empty()) continue;
      const std::string signature = functionSignature(d.fn, d.isPublic);
      if (html) {
        page += "<h2><code>" + escapeHtml(signature) + "</code></h2>\n";
        page += "<p>" + escapeHtml(d.fn.hasIntent ? d.fn.intent.text : "（没有 intent）") + "</p>\n";
        if (!d.fn.examples.empty()) {
          page += "<pre><code>";
          for (const Example &example : d.fn.examples)
            page += escapeHtml("example " + formatExpr(example.call) + " => " + formatExpr(example.expected) + "\n");
          page += "</code></pre>\n";
        }
      } else {
        page += "\n## " + signature + "\n\n";
        page += (d.fn.hasIntent ? d.fn.intent.text : "（没有 intent）") + "\n\n";
        if (!d.fn.examples.empty()) {
          page += "```thesis\n";
          for (const Example &example : d.fn.examples)
            page += "example " + formatExpr(example.call) + " => " + formatExpr(example.expected) + "\n";
          page += "```\n\n";
        }
      }
    } else if (d.kind == Decl::Enum) {
      std::string variants;
      for (size_t i = 0; i < d.en.variants.size(); ++i) {
        if (i) variants += ", ";
        variants += d.en.variants[i].name;
        if (!d.en.variants[i].params.empty()) {
          variants += "(";
          for (size_t k = 0; k < d.en.variants[i].params.size(); ++k) {
            if (k) variants += ", ";
            variants += typeRefText(d.en.variants[i].params[k].ty);
          }
          variants += ")";
        }
      }
      if (html)
        page += "<h2><code>enum " + escapeHtml(d.en.name) + "</code></h2>\n<p>" + escapeHtml(variants) +
                "</p>\n";
      else
        page += "\n## enum " + d.en.name + "\n\n" + variants + "\n";
    } else if (d.kind == Decl::Const) {
      std::string line = "const " + d.co.name;
      if (d.co.hasAnno) line += ": " + typeRefText(d.co.anno);
      if (html) page += "<p><code>" + escapeHtml(line) + "</code></p>\n";
      else page += "\n" + line + "\n";
    }
  }
  if (html) page += "</body>\n</html>\n";

  if (outPath.empty()) {
    out << page;
    return 0;
  }
  writeTextFile(fs::path(outPath), page);
  out << st.green("生成") << "  " << outPath << "  （" << page.size() << " 字节）\n";
  return 0;
}

/* ---------- 供应链（5.5） ---------- */

/// 一个能力集合的 JSON 数组：`[{"name":"Fs","required_by":[{…}]}]`。
/// 顺序走 `capabilityNames`（固定能力顺序），证据按源码出现顺序。
std::string capabilitySetJson(const CapabilitySet &caps) {
  std::string out = "[";
  bool firstCap = true;
  for (const std::string &name : capabilityNames(caps)) {
    if (!firstCap) out += ",";
    firstCap = false;
    out += "{\"name\":" + jsonQuote(name) + ",\"required_by\":[";
    bool firstUse = true;
    for (const CapabilityUse &use : caps.uses) {
      if (use.capability != name) continue;
      if (!firstUse) out += ",";
      firstUse = false;
      out += "{\"symbol\":" + jsonQuote(use.symbol) + ",\"signature\":" + jsonQuote(use.signature) + "}";
    }
    out += "]}";
  }
  out += "]";
  return out;
}

/// 人读的能力块：每个能力一行，同一能力的后续证据对齐在下面。
void printCapabilityBlock(const CapabilitySet &caps, const Style &st, std::ostream &out) {
  if (caps.empty()) {
    out << "  " << st.dim("（没有公开能力）") << "\n";
    return;
  }
  for (const std::string &name : capabilityNames(caps)) {
    bool first = true;
    for (const CapabilityUse &use : caps.uses) {
      if (use.capability != name) continue;
      out << "  " << (first ? st.bold(name) : std::string(name.size(), ' ')) << "  ← " << use.signature
          << "\n";
      first = false;
    }
  }
}

/// `thesis audit [<包路径>] [--format=json]`
///
/// 只回答一个问题：**这张包图里的每个包，从公开签名上能拿到哪些能力。**
/// 能力是形参类型（specs/capability-design.md §1），所以公开签名里的能力形参
/// 就是「这个包能从外部拿到什么」；没有能力形参的函数由编译器保证是纯的。
int cmdAudit(const std::vector<std::string> &args, const Style &st, std::ostream &out,
             ErrorFormat format) {
  if (args.size() > 1)
    throw ThesisError("用法: thesis audit [<包路径>] [--format=json]")
        .withHint("例子：thesis audit . 或 thesis audit ../lib --format=json");
  const bool machine = format == ErrorFormat::Json;
  const fs::path root = projectRoot(args.empty() ? "" : args[0]);
  const std::vector<AuditNode> nodes = resolveAuditGraph(root, root);
  std::vector<CapabilitySet> capabilities;
  capabilities.reserve(nodes.size());
  for (const AuditNode &node : nodes) {
    const std::string text = readTextFile(node.entry);
    Compiled compiled = compileFrontend(text, node.entry.generic_string());
    capabilities.push_back(collectCapabilities(compiled.program));
  }

  // 整张图的并集：能力名走固定顺序，去重。
  CapabilitySet total;
  for (const CapabilitySet &caps : capabilities) {
    for (const CapabilityUse &use : caps.uses) {
      const bool seen = std::any_of(total.uses.begin(), total.uses.end(), [&](const CapabilityUse &u) {
        return u.capability == use.capability;
      });
      if (!seen) total.uses.push_back(use);
    }
  }
  const std::vector<std::string> totalNames = capabilityNames(total);

  if (machine) {
    const AuditNode &rootNode = nodes.front();
    out << "{\"schema_version\":1,\"root\":{\"name\":" << jsonQuote(rootNode.name)
        << ",\"edition\":" << jsonQuote(rootNode.edition)
        << ",\"entry\":"
        << jsonQuote(fs::relative(rootNode.entry, rootNode.rootPath).generic_string())
        << ",\"location\":" << jsonQuote(rootNode.location)
        << ",\"capabilities\":" << capabilitySetJson(capabilities.front()) << "},\"dependencies\":[";
    for (size_t i = 1; i < nodes.size(); ++i) {
      if (i > 1) out << ",";
      const AuditNode &node = nodes[i];
      out << "{\"key\":" << jsonQuote(node.key) << ",\"name\":" << jsonQuote(node.name)
          << ",\"source\":" << jsonQuote(node.source)
          << ",\"direct\":" << (node.direct ? "true" : "false")
          << ",\"location\":" << jsonQuote(node.location);
      if (node.source == "git")
        out << ",\"rev\":" << jsonQuote(node.rev) << ",\"hash\":" << jsonQuote(node.hash);
      out << ",\"capabilities\":" << capabilitySetJson(capabilities[i]) << "}";
    }
    out << "],\"total_capabilities\":[";
    for (size_t i = 0; i < totalNames.size(); ++i) {
      if (i) out << ",";
      out << jsonQuote(totalNames[i]);
    }
    out << "]}\n";
    return 0;
  }

  const AuditNode &rootNode = nodes.front();
  out << st.bold("root") << "  " << rootNode.name << "  " << st.dim(rootNode.location) << "\n";
  printCapabilityBlock(capabilities.front(), st, out);
  for (size_t i = 1; i < nodes.size(); ++i) {
    const AuditNode &node = nodes[i];
    std::string detail = node.name + " · " + node.source;
    if (node.source == "git") detail += " · rev " + node.rev.substr(0, 12) + "…";
    detail += " · " + node.location;
    out << "\n" << (node.direct ? "直接依赖" : "传递依赖") << "  " << node.key << "  ("
        << st.dim(detail) << ")\n";
    printCapabilityBlock(capabilities[i], st, out);
  }
  out << "\n合计 " << totalNames.size() << " 项能力：";
  if (totalNames.empty()) {
    out << "没有\n";
  } else {
    for (size_t i = 0; i < totalNames.size(); ++i) {
      if (i) out << ", ";
      out << totalNames[i];
    }
    out << "\n";
  }
  return 0;
}

}  // namespace thesis
