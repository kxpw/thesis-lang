#include "thesis/checker.h"

#include <cstdint>
#include <set>
#include <utility>

#include "thesis/utf8.h"

namespace thesis {

namespace {

ThesisError err(DiagCode code, const std::string &message, const std::string &hint, size_t line,
                const Source &src) {
  return ThesisError(message).withCode(code).withFile(src.file).at(line, 1).withHint(hint)
      .withSourceLine(src.lineText(line));
}

/// Rust 的 `str::trim`:按 Unicode White_Space 判空。thesis 的 intent 只会用到
/// 空格 / tab / 换行,这里按码点覆盖这几类就够。
bool isBlank(const std::string &text) {
  for (uint32_t cp : decode(text)) {
    switch (cp) {
      case ' ':
      case '\t':
      case '\n':
      case '\r':
      case 0x0B:
      case 0x0C:
      case 0x85:
      case 0xA0:
      case 0x1680:
      case 0x2028:
      case 0x2029:
      case 0x202F:
      case 0x205F:
      case 0x3000:
        continue;
      default:
        if (cp >= 0x2000 && cp <= 0x200A) continue;
        return false;
    }
  }
  return true;
}

/// example 左边是不是 `名字(...)`;是的话返回那个名字。
/// example 左边**最内层**的那次调用：`adder(1)(2)` 取 `adder(1)`。
///
/// 例子必须从被测函数的一次调用开始，但后面可以接着用它的返回值 —— 返回闭包的
/// 函数只有这样才写得出例子（`adder(1)(2)`），否则 `example adder(1) => …`
/// 的期望值会是一个无法比较的闭包（`T0411`）。
const Expr *exampleRootCall(const Expr &call) {
  const Expr *at = &call;
  while (at->kind == ExprKind::Call && at->callee().kind == ExprKind::Call)
    at = &at->callee();
  return at;
}

const std::string *exampleCalleeName(const Expr &root) {
  if (root.kind != ExprKind::Call) return nullptr;
  if (root.callee().kind != ExprKind::Ident) return nullptr;
  return &root.callee().text;
}

/// 「——」:诊断文本的一部分,用字节写出来,免得源码编码把它换掉。
const char *const kEmDash2 = "\xE2\x80\x94\xE2\x80\x94";

}  // namespace

Checked check(const Program &program, const Source &src) {
  Checked out;
  for (const auto &d : program.decls) {
    if (d.kind != Decl::Implementation) continue;
    // 泛型 impl 的方法体里出现 `T`，没法当成独立程序检查；它按泛型函数的规矩
    // 走「模板只验不依赖类型变量的部分」（types.cpp），实例化时再展开。
    if (!d.implementation.typeParams.empty()) continue;
    Program methods;
    for (const auto &method : d.implementation.methods) {
      Decl f; f.fn = method; methods.decls.push_back(std::move(f));
    }
    auto checked = check(methods, src);
    out.warnings.insert(out.warnings.end(), checked.warnings.begin(), checked.warnings.end());
  }

  /* ---- 1. 名字唯一 ---- */
  std::set<std::string> seen;
  for (const Decl &d : program.decls) {
    if (d.kind == Decl::Import) continue;
    if (!seen.insert(d.name()).second) {
      throw err(DiagCode::DuplicateName, "名字 " + d.name() + " 重复定义", "一个文件里只能声明一次",
                d.line(), src);
    }
  }

  /* ---- 2. 函数 ---- */
  for (size_t idx = 0; idx < program.decls.size(); ++idx) {
    const Decl &d = program.decls[idx];
    if (d.kind != Decl::Fn) continue;
    const FnDecl &f = d.fn;
    if (f.typeParams.empty()) out.fns.push_back(idx);

    if (!f.hasIntent || isBlank(f.intent.text)) {
      throw err(DiagCode::MissingIntent, "函数 " + f.name + " 没有 intent",
                "每个函数都必须先用一句话说清它要做什么，写在函数体第一行", f.line, src);
    }
    const size_t intentLine = f.intent.line;

    if (f.clauses.empty()) {
      throw err(DiagCode::MissingClause, "函数 " + f.name + " 没有分支", "至少要有一个 otherwise",
                intentLine, src);
    }

    const Clause &last = f.clauses.back();
    if (last.kind != Clause::Otherwise) {
      throw err(DiagCode::MissingOtherwise, "函数 " + f.name + " 的最后一个分支不是 otherwise",
                "条件链必须用 otherwise 收尾，编译器不推断「还有没有别的可能」", last.line, src);
    }

    /* example 必须是对自己的调用,参数个数要合法 */
    size_t required = 0;
    for (const Param &p : f.params) {
      if (!p.hasDefault) ++required;
    }
    const size_t total = f.params.size();
    for (const Example &ex : f.examples) {
      const Expr &root = *exampleRootCall(ex.call);
      const std::string *calleeName = exampleCalleeName(root);
      if (calleeName == nullptr) {
        throw err(DiagCode::ExampleNotCall, "example 左边必须是一次函数调用",
                  "例如 " + f.name + "(…)", ex.call.line, src);
      }
      if (*calleeName != f.name) {
        throw err(DiagCode::ExampleWrongCallee, "example 必须调用 " + f.name,
                  "例子的作用就是固定这个函数的输入输出", ex.call.line, src);
      }
      const size_t n = root.argCount();
      if (n < required || n > total) {
        // 参数个数区间的连接号是 en dash(U+2013),写成字节以免源码编码改动它。
        const std::string dash = "\xE2\x80\x93";
        throw err(DiagCode::ExampleArity,
                  f.name + " 需要 " + std::to_string(required) + dash + std::to_string(total) +
                      " 个参数，例子给了 " + std::to_string(n) + " 个",
                  "检查一下参数个数", ex.call.line, src);
      }
    }

    if (f.examples.empty()) {
      Warning w;
      w.message = "fn " + f.name + " 没有 example " + kEmDash2 + " 例子就是这个函数的规格";
      w.file = src.file;
      w.line = f.line;
      w.col = 1;
      out.warnings.push_back(std::move(w));
    }
  }

  /* ---- 3. 枚举 ---- */
  for (size_t idx = 0; idx < program.decls.size(); ++idx) {
    const Decl &d = program.decls[idx];
    if (d.kind != Decl::Enum) continue;
    const EnumDecl &e = d.en;
    out.enums.push_back(idx);
    std::set<std::string> vars;
    for (const VariantDecl &v : e.variants) {
      if (!vars.insert(v.name).second) {
        throw err(DiagCode::DuplicateVariant, "枚举 " + e.name + " 里的 " + v.name + " 重复了",
                  "同一个枚举里变体名必须唯一", v.line, src);
      }
    }
  }

  return out;
}

}  // namespace thesis
