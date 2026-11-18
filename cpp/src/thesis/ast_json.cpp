#include "thesis/ast_json.h"
#include "thesis/float.h"

#include <vector>

#include "thesis/format.h"

namespace thesis {

namespace {

class Out {
 public:
  void indent() {
    for (size_t i = 0; i < depth_; ++i) buf_ += "  ";
  }
  void newlineIndent() {
    buf_ += '\n';
    indent();
  }
  void key(const char *k) {
    buf_ += jsonQuote(k);
    buf_ += ": ";
  }
  void raw(const std::string &s) { buf_ += s; }
  void text(const std::string &s) { buf_ += jsonQuote(s); }

  template <typename F>
  void obj(F f) {
    buf_ += '{';
    ++depth_;
    newlineIndent();
    f(*this);
    --depth_;
    newlineIndent();
    buf_ += '}';
  }

  template <typename T, typename F>
  void arr(const T &items, F f) {
    if (items.empty()) {
      buf_ += "[]";
      return;
    }
    buf_ += '[';
    ++depth_;
    for (size_t i = 0; i < items.size(); ++i) {
      if (i > 0) buf_ += ',';
      newlineIndent();
      f(*this, items[i]);
    }
    --depth_;
    newlineIndent();
    buf_ += ']';
  }

  void field(bool *first, const char *name) {
    if (*first) {
      *first = false;
    } else {
      buf_ += ',';
      newlineIndent();
    }
    key(name);
  }

  const std::string &str() const { return buf_; }

 private:
  std::string buf_;
  size_t depth_ = 0;
};

void lineField(Out &o, bool *first, size_t line) {
  o.field(first, "line");
  o.raw(std::to_string(line));
}

/// 闭包参数表要序列化类型,而 `typeRef` 定义在 `expr` 后面 —— 先声明一下。
void typeRef(Out &o, const TypeRef &t);

void expr(Out &o, const Expr &e) {
  o.obj([&](Out &o) {
    bool first = true;
    auto kind = [&](const char *k) {
      o.field(&first, "kind");
      o.text(k);
    };
    switch (e.kind) {
      case ExprKind::Int:
        kind("int");
        o.field(&first, "value");
        o.raw(std::to_string(e.intValue));
        break;
      case ExprKind::Float:
        kind("float");
        o.field(&first, "value");
        o.raw(formatFloatLiteral(e.floatValue));
        break;
      case ExprKind::Text:
        kind("text");
        o.field(&first, "value");
        o.text(e.text);
        break;
      case ExprKind::Bool:
        kind("bool");
        o.field(&first, "value");
        o.raw(e.boolValue ? "true" : "false");
        break;
      case ExprKind::Unit:
        kind("unit");
        break;
      case ExprKind::List:
        kind("list");
        o.field(&first, "items");
        o.arr(e.children, [](Out &o, const Expr &item) { expr(o, item); });
        break;
      case ExprKind::Ident:
        kind("ident");
        o.field(&first, "name");
        o.text(e.text);
        break;
      case ExprKind::Unary:
        kind("unary");
        o.field(&first, "op");
        o.text(e.text);
        o.field(&first, "expr");
        expr(o, e.childAt(0));
        break;
      case ExprKind::Binary:
        kind("binary");
        o.field(&first, "op");
        o.text(e.text);
        o.field(&first, "left");
        expr(o, e.childAt(0));
        o.field(&first, "right");
        expr(o, e.childAt(1));
        break;
      case ExprKind::Call:
        kind("call");
        o.field(&first, "callee");
        expr(o, e.callee());
        o.field(&first, "args");
        o.arr(std::vector<Expr>(e.children.begin() + 1, e.children.end()),
              [](Out &o, const Expr &a) { expr(o, a); });
        break;
      case ExprKind::Field:
        kind("field");
        o.field(&first, "target");
        expr(o, e.childAt(0));
        o.field(&first, "name");
        o.text(e.text);
        break;
      case ExprKind::Closure:
        kind("closure");
        o.field(&first, "params");
        o.arr(std::vector<ParamLite>(e.closureParams.begin(), e.closureParams.end()),
              [](Out &o, const ParamLite &p) {
                o.obj([&](Out &o) {
                  bool fp = true;
                  o.field(&fp, "name");
                  o.text(p.name);
                  o.field(&fp, "type");
                  typeRef(o, p.ty);
                  lineField(o, &fp, p.line);
                });
              });
        o.field(&first, "body");
        expr(o, e.childAt(0));
        break;
      case ExprKind::Assign:
        kind("assign");
        o.field(&first, "name");
        o.text(e.text);
        o.field(&first, "value");
        expr(o, e.childAt(0));
        break;
      case ExprKind::While:
        kind("while");
        o.field(&first, "cond");
        expr(o, e.childAt(0));
        o.field(&first, "body");
        expr(o, e.loopBody());
        break;
      case ExprKind::For:
        kind("for");
        // 循环变量是**名字**,不是子表达式 —— 和 `assign` 的 `name` 同一种处理。
        o.field(&first, "name");
        o.text(e.text);
        if (!e.forValueName.empty()) { o.field(&first, "valueName"); o.text(e.forValueName); }
        o.field(&first, "from");
        expr(o, e.childAt(0));
        o.field(&first, "to");
        expr(o, e.childAt(1));
        o.field(&first, "body");
        expr(o, e.loopBody());
        break;
      case ExprKind::Break:
        kind("break");
        break;
      case ExprKind::Continue:
        kind("continue");
        break;
      case ExprKind::Block:
        kind("block");
        o.field(&first, "items");
        o.arr(e.children, [](Out &o, const Expr &item) { expr(o, item); });
        break;
      case ExprKind::Bind:
        // 循环体里的 `let` / `const`。和 `assign` 的区别只有一处:这里写的是
        // 「从这一行起才有这个名字」,所以 JSON 里也分开叫 `bind`,免得读 AST
        // 的人以为它要求名字已经存在。`const` 的标记单独给一个字段。
        kind("bind");
        o.field(&first, "name");
        o.text(e.text);
        o.field(&first, "isConst");
        o.raw(e.boolValue ? "true" : "false");
        o.field(&first, "value");
        expr(o, e.childAt(0));
        break;
      case ExprKind::Template: {
        kind("template");
        // `parts` 和 `children` 是**平行**的两条:parts 记「这一段是文本还是
        // 表达式」,children 里只放表达式段的节点。所以这里按 parts 的顺序输出,
        // 文本段直接给字符串、表达式段给子树 —— 读的人不用自己去数下标。
        o.field(&first, "parts");
        size_t next = 0;
        o.arr(e.parts, [&](Out &o, const TemplatePart &p) {
          o.obj([&](Out &o) {
            bool fp = true;
            if (p.isExpr) {
              o.field(&fp, "kind");
              o.text("expr");
              o.field(&fp, "expr");
              expr(o, e.childAt(next++));
            } else {
              o.field(&fp, "kind");
              o.text("text");
              o.field(&fp, "text");
              o.text(p.text);
            }
            lineField(o, &fp, p.line);
          });
        });
        break;
      }
      case ExprKind::Proj:
        kind("proj");
        o.field(&first, "target");
        expr(o, e.childAt(0));
        o.field(&first, "field");
        o.text(e.text);
        break;
      case ExprKind::When:
        kind("when");
        // 布局是 `cond0, body0, cond1, body1, …`:条件和体交替。
        // otherwise 那一支的 cond 是个 `unit` 占位,靠 `arms` 里的 `otherwise`
        // 才认得出 —— 只看子节点分不清「占位」和「真的写了 ()」。
        o.field(&first, "arms");
        o.arr(e.whenArms, [](Out &o, const Expr::WhenArm &arm) {
          o.obj([&](Out &o) {
            bool fp = true;
            o.field(&fp, "otherwise");
            o.raw(arm.isOtherwise ? "true" : "false");
            lineField(o, &fp, arm.line);
          });
        });
        o.field(&first, "cond_and_body");
        o.arr(e.children, [](Out &o, const Expr &c) { expr(o, c); });
        break;
      case ExprKind::Match:
        kind("match");
        o.field(&first, "subject");
        expr(o, e.childAt(0));
        o.field(&first, "arms");
        o.arr(e.matchArms, [](Out &o, const MatchArm &arm) {
          o.obj([&](Out &o) {
            bool fp = true;
            o.field(&fp, "otherwise");
            o.raw(arm.isOtherwise ? "true" : "false");
            if (!arm.isOtherwise) {
              o.field(&fp, "enum");
              o.text(arm.enumName);
              o.field(&fp, "variant");
              o.text(arm.variant);
              o.field(&fp, "binders");
              o.arr(arm.binders, [](Out &o, const std::string &b) { o.text(b); });
            }
            lineField(o, &fp, arm.line);
          });
        });
        // 每一支的体单独放:和 `When` 一样,编号规则由 AST 定,不在这里重排。
        o.field(&first, "bodies");
        o.arr(std::vector<Expr>(e.children.begin() + 1, e.children.end()),
              [](Out &o, const Expr &b) { expr(o, b); });
        break;
    }
    if (!e.typeArgs.empty()) {
      o.field(&first, "typeArgs");
      o.arr(e.typeArgs, [](Out &out, const TypeRef &t) { typeRef(out, t); });
    }
    lineField(o, &first, e.line);
  });
}

void typeRef(Out &o, const TypeRef &t) {
  o.obj([&](Out &o) {
    bool first = true;
    o.field(&first, "name");
    o.text(t.name);
    o.field(&first, "args");
    o.arr(t.args, [](Out &o, const TypeRef &a) { typeRef(o, a); });
    // 只有 `Fn<…> -> R` 有返回类型;别的类型这一项是 null,不是缺字段。
    o.field(&first, "ret");
    if (t.ret.empty()) {
      o.raw("null");
    } else {
      typeRef(o, t.ret[0]);
    }
    lineField(o, &first, t.line);
  });
}

void params(Out &o, const std::vector<Param> &ps) {
  o.arr(ps, [&](Out &o, const Param &p) {
    o.obj([&](Out &o) {
      bool first = true;
      o.field(&first, "name");
      o.text(p.name);
      o.field(&first, "type");
      typeRef(o, p.ty);
      o.field(&first, "def");
      if (p.hasDefault) {
        expr(o, p.defaultExpr);
      } else {
        o.raw("null");
      }
      lineField(o, &first, p.line);
    });
  });
}

void clause(Out &o, const Clause &c) {
  o.obj([&](Out &o) {
    bool first = true;
    o.field(&first, "kind");
    o.text(c.kindName());
    if (c.kind == Clause::When) {
      o.field(&first, "cond");
      expr(o, c.cond);
    }
    o.field(&first, "body");
    expr(o, c.body);
    lineField(o, &first, c.line);
  });
}

void decl(Out &o, const Decl &d) {
  o.obj([&](Out &o) {
    bool first = true;
    o.field(&first, "kind");
    o.text(d.kindName());
    if (d.isPublic) { o.field(&first, "public"); o.raw("true"); }
    const auto &typeParams = d.kind == Decl::Fn ? d.fn.typeParams : d.en.typeParams;
    if (!typeParams.empty()) {
      o.field(&first, "typeParams");
      o.arr(typeParams, [](Out &out, const TypeParameter &p) {
        out.obj([&](Out &obj) {
          bool field = true;
          obj.field(&field, "name"); obj.text(p.name);
          obj.field(&field, "constraints");
          obj.arr(p.constraints, [](Out &o, const TypeRef &t) { typeRef(o, t); });
        });
      });
    }
    if (d.kind == Decl::Fn) {
      const FnDecl &f = d.fn;
      o.field(&first, "name");
      o.text(f.name);
      o.field(&first, "params");
      params(o, f.params);
      o.field(&first, "ret");
      if (f.hasRet) {
        typeRef(o, f.ret);
      } else {
        o.raw("null");
      }
      o.field(&first, "intent");
      if (f.hasIntent) {
        o.obj([&](Out &o) {
          bool fi = true;
          o.field(&fi, "text");
          o.text(f.intent.text);
          lineField(o, &fi, f.intent.line);
        });
      } else {
        o.raw("null");
      }
      o.field(&first, "examples");
      o.arr(f.examples, [&](Out &o, const Example &ex) {
        o.obj([&](Out &o) {
          bool fe = true;
          o.field(&fe, "call");
          expr(o, ex.call);
          o.field(&fe, "expected");
          expr(o, ex.expected);
          lineField(o, &fe, ex.line);
        });
      });
      // 分支之前的行,按书写顺序。`kind` 区分 `let` / `const` / 语句 ——
      // 顺序有语义,所以不能拆成两个数组。
      o.field(&first, "prelude");
      o.arr(f.prelude, [&](Out &o, const Stmt &st) {
        o.obj([&](Out &o) {
          bool fl = true;
          o.field(&fl, "kind");
          o.text(st.kind == Stmt::Let ? "let"
                 : st.kind == Stmt::Const ? "const"
                 : st.kind == Stmt::Loop  ? "loop"
                                          : "expr");
          if (st.isBinding()) {
            o.field(&fl, "name");
            o.text(st.name);
          }
          if (st.hasAnno) {
            o.field(&fl, "anno");
            typeRef(o, st.anno);
          }
          o.field(&fl, "value");
          expr(o, st.expr);
          lineField(o, &fl, st.line);
        });
      });
      o.field(&first, "clauses");
      o.arr(f.clauses, [](Out &o, const Clause &c) { clause(o, c); });
      lineField(o, &first, f.line);
    } else if (d.kind == Decl::Const) {
      const ConstDecl &c = d.co;
      o.field(&first, "name");
      o.text(c.name);
      o.field(&first, "anno");
      if (c.hasAnno) {
        typeRef(o, c.anno);
      } else {
        o.raw("null");
      }
      o.field(&first, "value");
      expr(o, c.value);
      lineField(o, &first, c.line);
    } else if (d.kind == Decl::Trait || d.kind == Decl::Implementation) {
      o.field(&first, "name"); o.text(d.name());
      if (d.kind == Decl::Implementation) {
        o.field(&first, "trait"); typeRef(o, d.implementation.trait);
        o.field(&first, "target"); typeRef(o, d.implementation.target);
      }
      o.field(&first, "methods");
      const auto &methods = d.kind == Decl::Trait ? d.tr.methods : d.implementation.methods;
      o.arr(methods, [&](Out &out, const FnDecl &method) {
        Decl f; f.fn = method; decl(out, f);
      });
      lineField(o, &first, d.line());
    } else if (d.kind == Decl::External) {
      // `extern fn`（4.1）：签名照 fn，另外带 `library` / `symbol` 两条子句。
      const ExternalDecl &e = d.ext;
      o.field(&first, "name");
      o.text(e.fn.name);
      o.field(&first, "params");
      params(o, e.fn.params);
      o.field(&first, "ret");
      if (e.fn.hasRet) {
        typeRef(o, e.fn.ret);
      } else {
        o.raw("null");
      }
      o.field(&first, "library");
      if (e.library.empty()) {
        o.raw("null");
      } else {
        o.text(e.library);
      }
      o.field(&first, "symbol");
      o.text(e.symbol.empty() ? e.fn.name : e.symbol);
      lineField(o, &first, e.line);
    } else {
      const EnumDecl &e = d.en;
      o.field(&first, "name");
      o.text(e.name);
      o.field(&first, "variants");
      o.arr(e.variants, [&](Out &o, const VariantDecl &v) {
        o.obj([&](Out &o) {
          bool fv = true;
          o.field(&fv, "name");
          o.text(v.name);
          o.field(&fv, "params");
          params(o, v.params);
          lineField(o, &fv, v.line);
        });
      });
      lineField(o, &first, e.line);
    }
  });
}

}  // namespace

std::string programToJson(const Program &program) {
  Out o;
  o.obj([&](Out &o) {
    bool first = true;
    o.field(&first, "kind");
    o.text("program");
    o.field(&first, "decls");
    o.arr(program.decls, [](Out &o, const Decl &d) { decl(o, d); });
    o.field(&first, "file");
    o.text(program.file);
  });
  return o.str();
}

}  // namespace thesis
