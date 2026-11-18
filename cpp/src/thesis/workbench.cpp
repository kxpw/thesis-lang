#include "thesis/workbench.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

#include "thesis/emit.h"
#include "thesis/error.h"
#include "thesis/format.h"
#include "thesis/jit.h"
#include "thesis/types.h"

namespace thesis {
namespace {

namespace fs = std::filesystem;

double elapsedMs(std::chrono::steady_clock::time_point start) {
  const auto now = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::milli>(now - start).count();
}

/* ---------- 摘要（FNV-1a 64） ---------- */

uint64_t fnv1a(const std::string &text) {
  uint64_t hash = 1469598103934665603ull;
  for (unsigned char byte : text) {
    hash ^= byte;
    hash *= 1099511628211ull;
  }
  return hash;
}

/// 分隔符取 ASCII 的单元分隔符：它不可能出现在源码文本里，所以两段相邻的
/// 摘要不会因为拼接而撞成同一个串。
constexpr char kSep = '\x1f';

void appendTypeRef(const TypeRef &type, std::string &out) {
  out += type.name;
  if (!type.args.empty()) {
    out += '<';
    for (const TypeRef &arg : type.args) {
      appendTypeRef(arg, out);
      out += ',';
    }
    out += '>';
  }
  if (!type.ret.empty()) {
    out += "->";
    for (const TypeRef &part : type.ret) {
      appendTypeRef(part, out);
      out += ',';
    }
  }
  out += kSep;
}

/// 每个节点的**具体类型**。文本靠 `formatExpr` 一次渲染（它会递归进子节点），
/// 这里只补类型：改了函数体但文本恰好一样（例如把一个 `Int` 变量换成同形的
/// 泛型调用）时，类型不同仍然算改了。
void appendTypes(const Expr &e, std::string &out) {
  out += e.hasTy ? e.ty.displayName() : "?";
  out += ',';
  for (const Expr &child : e.children) appendTypes(child, out);
}

/// 一个表达式：规范拼写（递归覆盖子节点）+ 整棵树的类型串。
void appendExprSummary(const Expr &e, std::string &out) {
  out += formatExpr(e);
  out += kSep;
  appendTypes(e, out);
  out += kSep;
}

/// 一个函数的三份摘要：签名 / 函数体 / example 列表。
///
/// **行号不进摘要** —— 上面加几行空行不能让所有函数都算「改了」。
uint64_t digestFunction(const FnDecl &fn) {
  std::string text;
  // 签名：名字 + 类型参数 + 形参 + 返回类型。intent 不进摘要（只改说明不算改了）。
  text += fn.name;
  text += kSep;
  text += fn.canonicalIdentity;
  text += kSep;
  for (const TypeParameter &parameter : fn.typeParams) {
    text += parameter.name;
    for (const TypeRef &constraint : parameter.constraints) appendTypeRef(constraint, text);
    text += kSep;
  }
  for (const Param &param : fn.params) {
    text += param.name;
    text += ':';
    appendTypeRef(param.ty, text);
    text += param.hasDefault ? '=' : ';';
  }
  text += fn.hasRet ? 'R' : 'U';
  appendTypeRef(fn.ret, text);
  // 函数体：prelude 与 clause 的源码拼写 + 具体类型。
  text += kSep;
  for (const Stmt &stmt : fn.prelude) {
    text += static_cast<int>(stmt.kind);
    text += stmt.name;
    appendExprSummary(stmt.expr, text);
    text += kSep;
  }
  for (const Clause &clause : fn.clauses) {
    text += clause.kindName();
    text += '?';
    appendExprSummary(clause.cond, text);
    text += "->";
    appendExprSummary(clause.body, text);
    text += kSep;
  }
  // example 列表：加了、删了、改了一个期望值，这个函数的例子都要重跑。
  text += kSep;
  for (const Example &example : fn.examples) {
    appendExprSummary(example.call, text);
    text += "=>";
    appendExprSummary(example.expected, text);
    text += kSep;
  }
  return fnv1a(text);
}

/// 函数自己 AST 节点里的最大行号。它和 `fn.line` 一起圈出「这个函数占的行」，
/// 区间之外的字节算「顶层常量 / 枚举 / 导入」那一类变化。
size_t contentEndOf(const FnDecl &fn) {
  size_t end = fn.line;
  if (fn.hasIntent) end = std::max(end, fn.intent.line);
  for (const Example &example : fn.examples) end = std::max(end, example.line);
  for (const Stmt &stmt : fn.prelude) end = std::max(end, stmt.line);
  for (const Clause &clause : fn.clauses) end = std::max(end, clause.line);
  return end;
}

/// 正文里出现的名字（`Ident` 的解析名与源码拼写都收）。调用者关系靠它算。
void collectIdents(const Expr &e, std::set<std::string> &out) {
  if (e.kind == ExprKind::Ident) {
    if (!e.text.empty()) out.insert(e.text);
    if (!e.sourceText.empty()) out.insert(e.sourceText);
  }
  for (const Expr &child : e.children) collectIdents(child, out);
}

std::set<std::string> identsOf(const FnDecl &fn) {
  std::set<std::string> out;
  for (const Stmt &stmt : fn.prelude) collectIdents(stmt.expr, out);
  for (const Clause &clause : fn.clauses) {
    collectIdents(clause.cond, out);
    collectIdents(clause.body, out);
  }
  return out;
}

/// 顶层函数 + `impl` 里的方法（按 `decls` 顺序）。泛型特化出来的声明不算。
void forEachFunction(const Program &program, const std::function<void(const FnDecl &)> &visit) {
  for (const Decl &declaration : program.decls) {
    if (declaration.kind == Decl::Fn && declaration.fn.genericOrigin.empty()) visit(declaration.fn);
    if (declaration.kind == Decl::Implementation) {
      for (const FnDecl &method : declaration.implementation.methods) visit(method);
    }
  }
}

std::string functionSpelling(const FnDecl &fn) {
  return fn.sourceName.empty() ? fn.name : fn.sourceName;
}

/// 源码里**不属于任何函数行区间**的字节。变了就是「全局变了」，重跑全部。
std::string outsideFunctionText(const std::string &source,
                                const std::vector<WorkbenchFunction> &functions) {
  const std::vector<std::string> lines = splitLines(source);
  std::vector<bool> inside(lines.size() + 1, false);
  for (const WorkbenchFunction &function : functions) {
    const size_t from = std::max<size_t>(function.line, 1);
    const size_t to = std::min(function.contentEnd, lines.size());
    for (size_t line = from; line <= to; ++line) inside[line] = true;
  }
  std::string out;
  for (size_t line = 1; line <= lines.size(); ++line) {
    if (!inside[line]) {
      out += lines[line - 1];
      out += '\n';
    }
  }
  return out;
}

std::string joinedSource(const Compiled &compiled) {
  std::string text;
  for (size_t i = 0; i < compiled.lines.size(); ++i) {
    if (i != 0) text += '\n';
    text += compiled.lines[i];
  }
  return text;
}

const FnDecl *findFunction(const Program &program, const std::string &name) {
  const FnDecl *found = nullptr;
  forEachFunction(program, [&](const FnDecl &fn) {
    if (found != nullptr) return;
    if (functionSpelling(fn) == name || fn.name == name || fn.canonicalIdentity == name)
      found = &fn;
  });
  return found;
}

/// 目标函数名下的第一条 example（`insertExample` 插在 intent 之后，所以
/// 探针永远是第一条；顺序固定为 intent → example* → prelude → clause+）。
const ExampleSpec *firstExampleOf(const std::vector<ExampleSpec> &specs,
                                  const std::string &functionName) {
  for (const ExampleSpec &spec : specs)
    if (functionSpelling(*spec.owner) == functionName) return &spec;
  return nullptr;
}

/// 按具体类型现造一个同型常量。造不出来（记录、闭包、能力……）就报清楚。
std::string constantFor(const Ty &type) {
  switch (type.kind) {
    case Ty::Unit: return "()";
    case Ty::Int: return "0";
    case Ty::Bool: return "false";
    case Ty::Float: return "0.0";
    case Ty::Text: return "\"\"";
    case Ty::List: return "[]";
    case Ty::Option: return "None";
    case Ty::Result:
      if (type.ok != nullptr) return "Ok(" + constantFor(*type.ok) + ")";
      break;
    case Ty::Variant: return type.enumName + "." + type.variantName;
    default: break;
  }
  throw ThesisError("造不出这个类型的占位期望值：" + type.displayName())
      .withHint("直接给出期望值：thesis example add <文件> <函数> \"<调用>\" \"<期望值>\"");
}

/// 「这条调用 + 一个占位期望值」跑一次进程内 JIT，取真实返回值的显示文本。
struct ProbeOutcome {
  std::string display;
  std::string typeName;
};

ProbeOutcome runProbe(const std::string &source, const std::string &file,
                      const std::string &functionName, const std::string &callText,
                      const std::string &placeholder) {
  // 探针就是「真的插一条 example」：语言要求 example 调用它所属的函数，
  // 所以它只能长在目标函数身上，不能挂在合成函数上。
  Compiled base = compileFrontend(source, file);
  const std::string instrumented = insertExample(source, base, functionName, callText, placeholder);
  Compiled probe = compileFrontend(instrumented, file);
  std::vector<ExampleSpec> specs = collectExampleSpecs(probe.program);
  const ExampleSpec *match = firstExampleOf(specs, functionName);
  if (match == nullptr) throw ThesisError("探针 example 没有进到程序里");
  const ExampleSpec only = *match;
  const InProcessRun run = runExamplesInProcess(probe, {only});
  if (run.results.size() != 1) throw ThesisError("探针没有报告结果");
  ProbeOutcome outcome;
  // 比较通过与否不影响这里要的东西：`actual` 永远是真实返回值的显示文本。
  outcome.display = run.results.front().actual;
  outcome.typeName = only.call->hasTy ? only.call->ty.displayName() : std::string("?");
  return outcome;
}

/* ---------- 临时目录 ---------- */

/// 进程内 JIT 也要一个报告文件：`thesis_test_open` 的契约就是写文件。
class TempDir {
 public:
  TempDir() {
    for (int attempt = 0; attempt < 32; ++attempt) {
      path_ = fs::temp_directory_path() /
          ("thesis-workbench-" + std::to_string(std::random_device{}()) + "-" +
           std::to_string(std::random_device{}()));
      std::error_code ec;
      if (fs::create_directory(path_, ec)) return;
      if (ec && ec != std::errc::file_exists)
        throw ThesisError("无法创建临时目录: " + ec.message());
    }
    throw ThesisError("无法创建独占临时目录");
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  TempDir(const TempDir &) = delete;
  TempDir &operator=(const TempDir &) = delete;
  const fs::path &path() const { return path_; }

 private:
  fs::path path_;
};

/* ---------- 按行插入（保留原文件的行尾风格） ---------- */

struct RawLine {
  std::string text;
  std::string eol;
};

std::vector<RawLine> splitRaw(const std::string &source) {
  std::vector<RawLine> lines;
  size_t begin = 0;
  while (begin < source.size()) {
    const size_t newline = source.find('\n', begin);
    if (newline == std::string::npos) {
      lines.push_back({source.substr(begin), ""});
      break;
    }
    std::string text = source.substr(begin, newline - begin);
    std::string eol = "\n";
    if (!text.empty() && text.back() == '\r') {
      text.pop_back();
      eol = "\r\n";
    }
    lines.push_back({std::move(text), std::move(eol)});
    begin = newline + 1;
  }
  return lines;
}

std::string dominantEol(const std::vector<RawLine> &lines) {
  for (const RawLine &line : lines)
    if (!line.eol.empty()) return line.eol;
  return "\n";
}

std::string leadingWhitespace(const std::string &text) {
  size_t end = 0;
  while (end < text.size() && (text[end] == ' ' || text[end] == '\t')) ++end;
  return text.substr(0, end);
}

}  // namespace

/* ==================================================================== */
/* 函数形状                                                             */
/* ==================================================================== */

std::vector<WorkbenchFunction> workbenchFunctions(Compiled &compiled) {
  std::vector<WorkbenchFunction> functions;
  forEachFunction(compiled.program, [&](const FnDecl &fn) {
    WorkbenchFunction entry;
    entry.name = functionSpelling(fn);
    entry.key = fn.canonicalIdentity.empty() ? fn.name : fn.canonicalIdentity;
    entry.digest = digestFunction(fn);
    entry.line = fn.line;
    entry.contentEnd = contentEndOf(fn);
    entry.exampleCount = fn.examples.size();
    const std::set<std::string> idents = identsOf(fn);
    entry.refers.assign(idents.begin(), idents.end());
    functions.push_back(std::move(entry));
  });
  return functions;
}

/* ==================================================================== */
/* 受影响的 example                                                     */
/* ==================================================================== */

bool AffectedPlan::reruns(const std::string &fn) const {
  if (all) return true;
  return std::find(functions.begin(), functions.end(), fn) != functions.end();
}

AffectedPlan affectedExamples(const std::vector<WorkbenchFunction> &before,
                              const std::vector<WorkbenchFunction> &after,
                              const std::string &beforeSource,
                              const std::string &afterSource) {
  AffectedPlan plan;
  if (before.empty()) {
    // 第一次编译：文件里没有「上一次」，全部都要跑。
    plan.first = true;
    plan.all = true;
    for (const WorkbenchFunction &fn : after) plan.functions.push_back(fn.name);
    return plan;
  }

  // 1. 摘要变了的函数（新增、删除也算）。
  std::map<std::string, uint64_t> previous;
  for (const WorkbenchFunction &fn : before) previous[fn.key] = fn.digest;
  std::set<std::string> changed;
  for (const WorkbenchFunction &fn : after) {
    const auto found = previous.find(fn.key);
    if (found == previous.end() || found->second != fn.digest) changed.insert(fn.name);
  }
  for (const WorkbenchFunction &fn : before) {
    const bool stillThere = std::any_of(after.begin(), after.end(), [&](const WorkbenchFunction &now) {
      return now.key == fn.key;
    });
    if (!stillThere) changed.insert(fn.name);
  }

  // 2. 函数行区间之外的字节（顶层 const / enum / import / extern / trait）。
  //    变了就保守地重跑全部：这些东西任何一个都可能影响任何函数。
  if (outsideFunctionText(beforeSource, before) != outsideFunctionText(afterSource, after)) {
    plan.globalChanged = true;
    plan.all = true;
    for (const WorkbenchFunction &fn : after) plan.functions.push_back(fn.name);
    return plan;
  }
  if (changed.empty()) return plan;

  // 3. 沿「调用者」关系做传递闭包：被调函数改了，调用它的函数的例子也要刷新，
  //    因为它们的期望值可能一起错。按名字拼写认，宁可多算不漏算。
  std::set<std::string> affected = changed;
  bool grew = true;
  while (grew) {
    grew = false;
    for (const WorkbenchFunction &fn : after) {
      if (affected.count(fn.name) != 0) continue;
      for (const std::string &refers : fn.refers) {
        if (affected.count(refers) == 0) continue;
        affected.insert(fn.name);
        grew = true;
        break;
      }
    }
  }
  for (const std::string &name : changed)
    if (affected.count(name) != 0) plan.changed.push_back(name);
  for (const WorkbenchFunction &fn : after)
    if (affected.count(fn.name) != 0) plan.functions.push_back(fn.name);
  return plan;
}

/* ==================================================================== */
/* 进程内跑 example：不写 .obj、不起链接器                              */
/* ==================================================================== */

InProcessRun runExamplesInProcess(Compiled &compiled, const std::vector<ExampleSpec> &examples) {
  const auto start = std::chrono::steady_clock::now();
  InProcessRun run;
  if (examples.empty()) {
    // 没有 example 也要能编译：和 `test` 的约定一致。
    checkBackend(compiled, examples);
    run.totalMs = elapsedMs(start);
    return run;
  }

  TempDir temp;
  const fs::path reportPath = temp.path() / "results.bin";
  std::unique_ptr<llvm::LLVMContext> context = std::make_unique<llvm::LLVMContext>();
  std::unique_ptr<llvm::Module> module = std::make_unique<llvm::Module>("thesis-workbench", *context);
  try {
    const Source src(compiled.file, compiled.lines);
    Typed typed = inferTypes(compiled.program, /*requireExhaustive=*/true, {}, &src);
    // 推断期收集的提示并进这份编译的警告清单（和 `run.cpp` 的 buildModule 一样）。
    compiled.warnings.insert(compiled.warnings.end(), typed.warnings.begin(), typed.warnings.end());
    emitProgram(compiled.program, typed, examples, *module, reportPath.u8string(), /*leakCheck=*/false);
  } catch (ThesisError &error) {
    if (error.file == "<input>") error.file = compiled.file;
    throw;
  }

  // 7.1 的 JIT 路径：这里一次 clang 都不调。陷阱会让进程退出（退出码 70），
  // 那是运行期契约（见 specs/example-workbench-design.md §6）——宿主进程自己
  // 就是被跑的程序。
  JitSession session;
  session.runModule(std::move(context), std::move(module));

  std::ifstream input(reportPath, std::ios::binary);
  if (!input) throw ThesisError("读不了进程内的 example 结果文件").withHint(reportPath.u8string());
  try {
    run.results = readExampleReport(input, examples.size(), /*requireLeakCheck=*/false);
  } catch (ThesisError &error) {
    error.hint += "；结果文件: " + reportPath.u8string();
    throw;
  }
  run.totalMs = elapsedMs(start);
  return run;
}

/* ==================================================================== */
/* 试一条调用                                                           */
/* ==================================================================== */

ProbeResult probeCall(Compiled &compiled, const std::string &functionName,
                      const std::string &callText) {
  const FnDecl *owner = findFunction(compiled.program, functionName);
  if (owner == nullptr)
    throw ThesisError("找不到函数 " + functionName).withHint("先确认函数名拼写；函数在实现里（impl）也算");
  const std::string source = joinedSource(compiled);

  ProbeOutcome outcome;
  if (!owner->examples.empty()) {
    // 同一个函数的 example 返回类型相同，所以随便借一条期望值当占位，
    // 任何类型都通用 —— 枚举、记录、递归都不需要专门造常量。
    outcome = runProbe(source, compiled.file, functionName, callText,
                       formatExpr(owner->examples.front().expected));
  } else {
    // 一条 example 都没有：先让推断把调用定型，再按具体类型现造一个同型常量。
    //
    // 右边放 `()` 是故意错型：`checkExample` 先给左边（调用）定型、再判右边，
    // 所以抛出来的错误之前调用节点的 `ty` 已经是具体类型。不从诊断**文本**里
    // 抠类型名 —— 文本会变，类型不会。
    Compiled base = compileFrontend(source, compiled.file);
    const std::string instrumented = insertExample(source, base, functionName, callText, "()");
    Compiled classify = compileFrontend(instrumented, compiled.file);
    {
      const Source src(classify.file, classify.lines);
      try {
        inferTypes(classify.program, true, {}, &src);
      } catch (const ThesisError &) {
        // 占位值 `()` 错型是预期内的；调用节点在判右边之前就已经定型了。
      }
    }
    bool typed = false;
    std::string constantText;
    for (const ExampleSpec &spec : collectExampleSpecs(classify.program)) {
      if (functionSpelling(*spec.owner) != functionName) continue;
      if (!spec.call->hasTy) break;
      constantText = constantFor(spec.call->ty);
      typed = true;
      break;
    }
    if (!typed)
      throw ThesisError("拿不到这个调用的具体返回类型")
          .withHint("直接给出期望值：thesis example add <文件> <函数> \"<调用>\" \"<期望值>\"");
    outcome = runProbe(source, compiled.file, functionName, callText, constantText);
  }

  ProbeResult result;
  result.display = outcome.display;
  result.typeName = outcome.typeName;
  return result;
}

/* ==================================================================== */
/* 一键存成 example：插到 intent 之后                                   */
/* ==================================================================== */

std::string insertExample(const std::string &source, const Compiled &compiled,
                          const std::string &functionName, const std::string &callText,
                          const std::string &expectedText, size_t *insertedLine) {
  const FnDecl *owner = findFunction(compiled.program, functionName);
  if (owner == nullptr)
    throw ThesisError("找不到函数 " + functionName)
        .withHint("thesis example add <文件> <函数> \"<调用>\" —— 函数名照源码里的拼写写");

  // 插入位置：`intent` 的下一行（顺序是 intent → example* → prelude → clause+）。
  // 没有 intent 时插在函数体第一行之前。两种情况都在 example 块里。
  size_t beforeLine = 0;  // 1 起：插在这一行之前
  size_t indentLine = 0;  // 1 起：照这一行的缩进
  if (owner->hasIntent) {
    beforeLine = owner->intent.line + 1;
    indentLine = owner->intent.line;
  } else {
    size_t body = 0;
    for (const Example &example : owner->examples)
      body = body == 0 ? example.line : std::min(body, example.line);
    for (const Stmt &stmt : owner->prelude) body = body == 0 ? stmt.line : std::min(body, stmt.line);
    for (const Clause &clause : owner->clauses)
      body = body == 0 ? clause.line : std::min(body, clause.line);
    if (body == 0)
      throw ThesisError("函数 " + functionName + " 没有函数体，放不下 example");
    beforeLine = body;
    indentLine = body;
  }

  std::vector<RawLine> lines = splitRaw(source);
  const size_t limit = lines.size() + 1;
  beforeLine = std::min(std::max<size_t>(beforeLine, 1), limit);
  const size_t indentIndex = std::min(std::max<size_t>(indentLine, 1), lines.size());
  const std::string indent = indentIndex == 0 ? std::string("  ") : leadingWhitespace(lines[indentIndex - 1].text);
  const std::string eol = dominantEol(lines);

  RawLine inserted;
  inserted.text = indent + "example " + callText + " => " + expectedText;
  inserted.eol = eol;
  if (beforeLine > lines.size()) {
    // 追加到文件末尾：上一行必须先有行尾（否则两行会粘成一行）。
    if (!lines.empty() && lines.back().eol.empty()) lines.back().eol = eol;
    inserted.eol.clear();
  }
  lines.insert(lines.begin() + static_cast<long long>(beforeLine - 1), std::move(inserted));
  if (insertedLine != nullptr) *insertedLine = beforeLine;

  std::string out;
  for (const RawLine &line : lines) {
    out += line.text;
    out += line.eol;
  }
  return out;
}

}  // namespace thesis
