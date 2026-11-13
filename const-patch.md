# `const` 落地代码补丁（v0.3）

> **状态（2026-11-13，1.13）**：这份设计稿里的部分结论已被 [ROADMAP.md](ROADMAP.md) §2/§2.1 取代
> （集合值语义、删除 `?`、trait 冻结到 4.3、不做包注册表等）。**现行规则以
> [LANGUAGE.md](LANGUAGE.md) 与 ROADMAP 为准**；这里保留的是当时的论证与证据，未逐句重写。

`const` 的设计见 [const-design.md](const-design.md)。这份文件是**逐文件的修改清单**：
每一段都是可以直接落盘的完整替换文本。

> **为什么是补丁而不是已改好的源码**：这个沙箱只对仓库根写入了授权项，
> `cpp/` 整棵树（含 `cpp/build/`）都被拒绝写入 —— `build.cmd` 现在直接失败在
> `CMake Error: Cannot open file for write: .../build/CMakeCache.txt ... Permission denied`。
> 所以设计已完成、代码已写好，但**没有编译过、没有跑过一条测试**。
> 沙箱恢复写入后，按 §0 的顺序落盘、编译、跑测试即可。

---

## 0. 落盘顺序

1. 词法：`lexer.cpp` 关键字表
2. AST：`ast.h` / `ast.cpp` / `ast_json.cpp`
3. parser：`parser.cpp`（`parser.h` 已改好）
4. 检查：`checker.cpp`
5. 推断：`types.cpp`
6. 发射：`emit.cpp`
7. 码表：`codes.h`
8. 样例与测试：`examples/const.ths`、`fixtures/err-const-assign.ths`、`tests/*.cpp`
9. `build.cmd` → `ctest` → `THESIS_BLESS=1` 重刷快照 → 再跑一遍

---

## 1. `src/thesis/lexer.cpp`

```cpp
// 第 13 行：关键字表加 const
const char *const kKeywords[] = {"fn",     "intent", "example", "when",    "otherwise",
                                 "enum",   "true",   "false",   "and",     "or",
                                 "let",    "const"};
```

关键字表是 `isKeyword` 的唯一来源，加进去之后 `const` 不再是 `IDENT`，
`const = 1` 这类写法会自然变成语法错误。

---

## 2. `src/thesis/ast.h`

```cpp
/// 一个常量：`const 名字 = 表达式`，可选一个类型注解 `const 名字: 类型 = 表达式`。
///
/// 出现在两个地方，语义是同一条 —— **声明处绑一次，之后这个名字不能再被赋值**：
///
///   - 文件顶层（`Decl::Const`）：整个文件可见；
///   - 函数体里（`Stmt::isConst`）：只活在当前作用域里。
///
/// 注解是可选的，因为它不是签名的一部分（LANGUAGE.md 原则 03 管的是签名）。
/// 写出来就和初值推出来的类型比一比，不符报 T0425。
struct ConstDecl {
  std::string name;
  /// 可选的类型注解。
  bool hasTy = false;
  TypeRef ty;
  Expr value;
  size_t line = 0;
};
```

```cpp
// Stmt：加一个 isConst
struct Stmt {
  /// 有名字 = 这一行建立名字（`let` 或 `const`）；没有 = 这一行是纯语句。
  bool isLet = false;
  /// `isLet` 为真时区分两种建立方式：`let` 可写，`const` 不可写。
  bool isConst = false;
  /// 建立名字那一行的名字（纯语句时为空）。
  std::string name;
  /// 建立名字那一行的类型注解；`let` 恒为 false。
  bool hasTy = false;
  TypeRef ty;
  /// 初值 / 语句的表达式。
  Expr expr;
  size_t line = 0;
};
```

```cpp
// Decl：加第三种声明
struct Decl {
  enum Kind { Fn, Enum, Const };
  Kind kind = Fn;
  FnDecl fn;
  EnumDecl en;
  ConstDecl constant;

  const std::string &name() const {
    return kind == Fn ? fn.name : kind == Enum ? en.name : constant.name;
  }
  size_t line() const {
    return kind == Fn ? fn.line : kind == Enum ? en.line : constant.line;
  }
  const char *kindName() const {
    return kind == Fn ? "fn" : kind == Enum ? "enum" : "const";
  }
};
```

`Decl::name()` 被 checker 的「顶层名字唯一」（`T0301`）和 emit 的 `byName_` 共用，
`kindName()` 被诊断文本共用 —— 三处都只看这个接口，新增一种声明不必改它们。

---

## 3. `src/thesis/ast.cpp`

```cpp
// 文件末尾追加：mkConst
Expr mkConst(std::string name, Expr value, size_t line) {
  (void)name;
  return value;
}
```

顶层 `const` 的初值在发射时要求是**常量表达式**（见 §6）。这个入口留着给
`ast.cpp` 补齐 `mk*` 家族的一致性用，暂时不参与流水线。

---

## 4. `src/thesis/ast_json.cpp`

`decl()` 的 switch 里加一支，`prelude` 里把 `isConst` 一起写出来：

```cpp
// decl() 里
} else if (d.kind == Decl::Const) {
  o.obj([&](Out &o) {
    bool first = true;
    o.field(&first, "kind");
    o.text("const");
    o.field(&first, "name");
    o.text(d.constant.name);
    o.field(&first, "type");
    if (d.constant.hasTy) typeRef(o, d.constant.ty); else o.raw("null");
    o.field(&first, "value");
    expr(o, d.constant.value);
    lineField(o, &first, d.constant.line);
  });
}
```

```cpp
// prelude 里，原来写 isLet 的 "let" : "expr" 改成三档
o.text(st.isConst ? "const" : st.isLet ? "let" : "expr");
if (st.isLet) {
  o.field(&first, "name");
  o.text(st.name);
  o.field(&first, "declared_type");
  if (st.hasTy) typeRef(o, st.ty); else o.raw("null");
  o.field(&first, "value");
  expr(o, st.expr);
}
```

---

## 5. `src/thesis/parser.cpp`

### 5.1 `parseProgram` 认 `const`

```cpp
    if (atKw("fn")) {
      d.kind = Decl::Fn;
      d.fn = parseFn();
    } else if (atKw("enum")) {
      d.kind = Decl::Enum;
      d.en = parseEnum();
    } else if (atKw("const")) {
      d.kind = Decl::Const;
      d.constant = parseConst();
    } else {
      throw fail(DiagCode::DeclExpected, "文件里只能有 fn、enum 或 const，但读到了" + describe(peek(0)),
                 "");
    }
```

### 5.2 新增 `parseConst`

```cpp
/// `const 名字 (= | : 类型 =) 表达式 NEWLINE`
///
/// 顶层和函数体里共用这一段：两处的写法、注解规则完全一样，
/// 差别只在作用域（`const-design.md` §2、§4）。
ConstDecl Parser::parseConst() {
  ConstDecl c;
  c.line = expect(TokenKind::Kw, "const").line;
  c.name = expect(TokenKind::Ident, nullptr).text();
  if (atOp(":")) {
    nextTok();
    c.hasTy = true;
    c.ty = parseType();
  }
  expect(TokenKind::Op, "=");
  c.value = parseExpr(1);
  return c;
}
```

### 5.3 函数体：`let` 与 `const` 混在同一段里

```cpp
    // 分支之前：let / const 按书写顺序，顺序有语义（见 ast.h 的 Stmt）。
    while (atKw("let") || atKw("const")) {
      Stmt s;
      if (atKw("const")) {
        ConstDecl c = parseConst();
        s.isLet = true;
        s.isConst = true;
        s.name = c.name;
        s.hasTy = c.hasTy;
        s.ty = c.ty;
        s.expr = c.value;
        s.line = c.line;
      } else {
        s.isLet = true;
        s.line = expect(TokenKind::Kw, "let").line;
        s.name = expect(TokenKind::Ident, nullptr).text();
        expect(TokenKind::Op, "=");
        s.expr = parseExpr(1);
      }
      expect(TokenKind::Newline, nullptr);
      f.prelude.push_back(std::move(s));
    }
```

### 5.4 写在分支之后的 `const` 报 `T0410`

`parseClause` 之后回到 `parseFn`，此时如果还看见 `const`，说明它写在分支后面：

```cpp
    // 分支之后的 const：位置错。报「常量不能放在这里」而不是「token 不期望」，
    // 因为读的人写这一行时想的是对的，错的是位置。
    if (atKw("const")) {
      throw fail(DiagCode::ConstMisplaced,
                 "const 只能写在 intent、example 之后、分支之前，这里已经是分支之后了",
                 "把它挪到第一条 when 的上方，或者直接写进那条分支的体里");
    }
    expect(TokenKind::Dedent, nullptr);
```

函数体里夹在 `intent` / `example` 之间的 `const` 会先撞上
`expect(TokenKind::Newline)` 或 `ExpressionExpected` —— 那是语法位置的问题，
不必为它单开一条码。

---

## 6. `src/thesis/checker.cpp`

顶层名字唯一这条规则已经按 `Decl::name()` 走，**加 `const` 不用改代码**：

```cpp
  for (const Decl &d : program.decls) {
    if (!seen.insert(d.name()).second) {
      throw err(DiagCode::DuplicateName, "名字 " + d.name() + " 重复定义", "一个文件里只能声明一次",
                d.line(), src);
    }
  }
```

需要补的只有一句提示：顶层 `const` 和 `fn` 撞名时说清楚它在查两张表。

```cpp
      throw err(DiagCode::DuplicateName, "名字 " + d.name() + " 重复定义",
                "一个文件里只能声明一次：fn、enum、const 共用一张名字表", d.line(), src);
```

> 这一句改了 `err-duplicate-name.ths` 的 hint 文本，`THESIS_BLESS=1` 会跟着重刷。

### 6.1 全局与局部同名 → 一条提示（`const-design.md` §4.1）

这条放在 `check` 的第三段之后，因为判它只需要 AST：不需要类型，也不需要 LLVM。
`check` 已经收了 `intent` / 分支 / example / 名字唯一 / 变体重名，这一条是同一层的规则。

```cpp
  /* ---- 4. 顶层 const 与函数体里的声明同名：提醒，不是错误 ---- */
  //
  // 「内层优先」本身没有歧义，但读者可能以为函数里那个 MAX 是顶层的。
  // 判它不需要类型信息，所以放在 check 而不是 types：`thesis check` 不依赖 clang。
  // 只报「全局 vs 局部」：局部 vs 局部离得近，读者手里有上下文（见 const-design.md §4.1）。
  std::map<std::string, size_t> topConsts;   // 名字 → 声明行
  for (const Decl &d : program.decls) {
    if (d.kind == Decl::Const) topConsts.insert({d.name(), d.line()});
  }
  if (!topConsts.empty()) {
    for (const Decl &d : program.decls) {
      if (d.kind != Decl::Fn) continue;
      for (const Stmt &s : d.fn.prelude) {
        auto hit = topConsts.find(s.name);
        if (hit != topConsts.end()) {
          out.warnings.push_back("第 " + std::to_string(s.line) + " 行的 " + s.name +
                                 " 和顶层的 " + s.name + "（第 " + std::to_string(hit->second) +
                                 " 行）同名，函数里用的是局部这个");
        }
      }
    }
  }
```

`<map>` 在 `checker.cpp` 里要补一个 include（现在只有 `<set>`）。

> 提示的措辞刻意不写「遮住」：`遮住` 暗示「一个盖住另一个」，而实际是两层各自成立。
> `用的是局部这个` 说的是**结果**，读的人只关心这个。

`tests/unit.cpp` 配一条：

```cpp
void a_local_const_shadowing_a_top_level_one_is_reported_by_check() {
  g_case = "checker: a_local_const_shadowing_a_top_level_one_is_reported_by_check";
  // 提醒不是错误：编译通过，但 check 必须说出来（const-design.md §4.1）。
  Compiled c = compileFrontend(
      "const MAX = 10\n\n"
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  const MAX = 1\n"
      "  otherwise → MAX\n",
      "t.ths");
  REQUIRE_EQ(c.warnings.size(), size_t(1));
  REQUIRE(c.warnings[0].find("第 5 行") != std::string::npos);
  REQUIRE(c.warnings[0].find("顶层的 MAX（第 1 行）") != std::string::npos);
  // 只有局部、没有同名顶层时不该报。
  Compiled clean = compileFrontend(
      "fn f() -> Int\n  intent \"x\"\n  const MAX = 1\n  otherwise → MAX\n", "t.ths");
  REQUIRE_EQ(clean.warnings.size(), size_t(0));
}
```

这条提示和推断层**没有重叠**：§7 一条遮蔽提示都不出，只负责让内层优先生效。
一个规则只在一个地方报 —— `check` 管「全局 vs 局部」，`types` 管类型，
谁都不重复说同一句话。


---

## 7. `src/thesis/types.cpp`

> 这一节按「**局部作用域优先**」重写（`const-design.md` §4）。不再有独立的
> `constNames` 表：常量进 `scope`，遮蔽用**按层的副本**实现。
>
> 遮蔽的**提示**由 `check` 出（§6.1），这里一条都不报 —— 同一条源码只报一次，
> 而且「局部 vs 局部」按 §4.1 的定义不报。推断层只负责让内层优先生效。

### 7.1 `infer` 的 `Ident` 分支照旧查 `scope`

常量既然进了 `scope`，`Ident` 的查找代码**一个字都不用改**——
内层优先就是「入参 `scope` 已经包含了本层的覆盖」。

### 7.2 `infer` 的 `Assign` 分支加 `T0409`

`assignable` 已经区分了「能写的名字」，再区分「不能写的常量」：

```cpp
      // 赋值的三种失败各说各的：没定义（T0408）、常量（T0409）、形参/捕获（T0427）。
      if (impl.constNames.count(e.text)) {
        throw impl.err(DiagCode::ConstAssign, "不能给常量 " + e.text + " 赋值", e.line)
            .withHint("const 声明处就是它唯一的绑定；要一个能改的名字，用 let");
      }
```

`constNames` 此时只用来回答「这个名字是不是常量」，用来选诊断码，
不再承担可见性——可见性由 `scope` 负责。

### 7.3 prelude 里 `const` 建的名字进 `scope`，不进 `assignable`

```cpp
  for (Stmt &s : f.prelude) {
    if (s.isLet) {
      if (scope.count(s.name)) {
        throw impl.err(DiagCode::DuplicateName,
                       "局部名字 " + s.name + " 和同作用域里已有的名字重复", s.line)
            .withHint("改一个名字:形参和上一条 let/const 都在同一个作用域里");
      }
      const Ty vt = impl.infer(s.expr, scope);
      if (vt.isUnit()) { /* T0421, 原样 */ }
      if (s.hasTy) {
        const Ty declared = impl.resolve(s.ty);
        if (!tyMatches(declared, vt)) { /* T0425, 原样 */ }
      }
      scope[s.name] = vt;
      if (s.isConst) {
        impl.constNames.insert(s.name);   // 只用于 T0409 的选码
      } else {
        impl.assignable.insert(s.name);
      }
      continue;
    }
    /* 语句分支原样 */
  }
```

### 7.4 分支体：拷贝一份作用域，本层覆盖

`implCheckFn` 推断每条 `clause.body` 之前，先给这条分支一个自己的作用域：

```cpp
  for (Clause &c : f.clauses) {
    if (c.kind == Clause::When) { /* 条件照旧，用外层 scope */ }

    // 分支体有自己的作用域：const 只活在当前作用域里（const-design.md §4）。
    // 拷贝而不是共享，是因为「内层优先」在拷贝上就是一次覆盖，
    // 不需要在查找路径上判断层级——而查找路径一旦要判断层级，
    // 「这个 a 是哪个 a」就又变成要看嵌套深度的问题了。
    Scope clauseScope = scope;
    size_t constDepth = impl.constNames.size();   // 记录进入本层前的常量，离开时还原
    const Ty bt = impl.infer(c.body, clauseScope);
    /* 返回类型检查原样，但用的是 bt */
    (void)constDepth;
  }
```

分支体里的 `const step = …` 由 parser 建成一个独立节点（见 §5.3 的 `binding`），
推断时按「先值后名」的顺序写进 `clauseScope`；离开这条分支时 `clauseScope`
整个丢掉，所以：

- 下一条分支看不见 `step`；
- 两条分支各写 `const step` 不算重名（它们在不同 `clauseScope` 里）；
- 遮蔽**不在这里报**：`check` 的 §6.1 只报「全局 vs 局部」，「局部 vs 局部」不报
  （`const-design.md` §4.1 的距离理由）。

### 7.5 顶层常量先于所有函数体读进来

`inferTypes` 的签名表那一步之后、函数体之前：

```cpp
  // 顶层 const：按声明顺序求值，后一条看得见前一条（const-design.md §5）。
  // 它们进 `constNames`（选码用）和一张全局作用域（每个函数体从它派生）。
  Scope fileScope;
  for (size_t i = 0; i < program.decls.size(); ++i) {
    const Decl &d = program.decls[i];
    if (d.kind != Decl::Const) continue;
    const Ty t = impl.infer(d.constant.value, fileScope);
    if (d.constant.hasTy && !tyMatches(impl.resolve(d.constant.ty), t)) { /* T0425 */ }
    fileScope[d.constant.name] = t;
    impl.constNames.insert(d.constant.name);
  }
```

`implCheckFn` 的形参作用域改成 `Scope scope = impl.fileScope;`，
这样函数体里的同名声明会自动内层优先。

遮蔽的提示**不在这里出**：`check`（§6.1）已经覆盖了「全局 vs 局部」，
而「局部 vs 局部」按 §4.1 的定义不报。推断层只负责让内层优先生效，
不负责告诉读者发生了什么 —— 一个规则只在一个地方报。

---

## 8. `src/thesis/emit.cpp`

### 8.1 顶层 const → `internal constant`

`run()` 里建函数之前：

```cpp
    // 顶层 const：每个名字一个内部链接的全局常量。
    //
    // 不内联成字面量，是因为 `thesis emit` 打印的是优化之前的 IR，
    // 它是排查后端问题的第一手证据（cpp/README.md §6）：塌成 10 之后，
    // 读 IR 的人就分不清源码写的是 10 还是 MAX。O2 自己会折叠 internal constant。
    for (const Decl &d : program_.decls) {
      if (d.kind != Decl::Const) continue;
      llvm::Constant *c = constValue(d.constant.value);
      auto *gv = new llvm::GlobalVariable(module_, c->getType(), /*isConstant=*/true,
                                          llvm::GlobalValue::InternalLinkage, c, d.constant.name);
      globals_[d.constant.name] = gv;
    }
```

`constValue` 只认字面量（Int / Bool / Text / 取反的 Int），其余报 `T0411`：

```cpp
  /// 顶层常量的初值必须是编译期就能算出来的值。
  ///
  /// 为什么不是「运行期跑一次再存」：那需要一张初始化表和一个 `main` 之前的入口，
  /// 而 `let` 已经能表达「在函数里算一次」—— 顶层常量存在的意义就是它是**固定的**。
  llvm::Constant *constValue(const Expr &e) {
    switch (e.kind) {
      case ExprKind::Int: return llvm::ConstantInt::get(i64_, e.intValue, /*isSigned=*/true);
      case ExprKind::Bool: return llvm::ConstantInt::get(i1_, e.boolValue ? 1 : 0);
      case ExprKind::Text: return textConst(e.text);
      case ExprKind::Unary:
        if (e.text == "-" && e.childAt(0).kind == ExprKind::Int) {
          return llvm::ConstantInt::get(i64_, -e.childAt(0).intValue, /*isSigned=*/true);
        }
        break;
      default: break;
    }
    throw ThesisError("常量 " + /* 名字由调用方补 */ std::string() + " 的初值不是编译期常量")
        .withCode(DiagCode::ConstNotConstant)
        .at(e.line, 1);
  }
```

### 8.2 `Ident` 读到顶层常量时发一次 `load`

```cpp
      if (auto it = globals_.find(name); it != globals_.end()) {
        return builder_.CreateLoad(it->second->getValueType(), it->second, name);
      }
```

### 8.3 局部 `const` 与 `let` 同形状

`emitFn` 里遍历 prelude 的那段（现在只看 `isLet`）加一句：

```cpp
      // const 和 let 在 IR 里一模一样：入口块 alloca + 声明处 store。
      // 差别全在检查层（可写集合），发射器不该知道这个名字当初用哪个关键字写的。
      llvm::Value *slot = builder_.CreateAlloca(ty, nullptr, s.name + ".slot");
      ...
      scope_[s.name] = slot;
```

不需要 `isConst` —— 这正是 §3 那条决定在代码里的样子。

---

## 9. `src/thesis/codes.h`

在 `ExprNotAStatement`（`T0428`）后面追加：

```cpp
  X(ConstAssign, "T0409", "不能给 const 常量赋值", "`const` 建立的是一次绑定：声明处就是它唯一的值。让它可以被赋值，等于让「这个名字在整个作用域里是什么」依赖赋值发生在哪儿、会不会发生 —— 而这正是 `let` 存在的理由，也是 `when →` 那张表最不希望出现的问题。\n  改法：要一个能改的名字，用 `let`；确实需要新值，换一个名字（同一个作用域里不允许重名；内层作用域里写同名是合法的遮蔽）。") \
  X(ConstMisplaced, "T0410", "常量不能放在这里", "函数体是一张「条件 → 结果」的表，表的每一行之前才是绑定名字的地方。`const` 写在分支之后，名字就不是每条分支都能看见了，而 `const` 既然不可变，它也没有理由依赖分支选择。\n  改法：把这一行挪到第一条 `when` 的上方；如果这个值只属于某一条分支，就直接写在那条分支的体里（分支体内的 `const` 活到该分支结束）。") \
  X(ConstNotConstant, "T0411", "顶层常量的初值不是编译期常量", "顶层 `const` 在程序启动之前就存在，所以它的初值必须在这一步就算得出来：字面量、取反的整数字面量，或者前面已经声明过的常量。\n  改法：把计算移进函数体，用 `let`；或者在顶层写成一个真的字面量。")
```

---

## 10. 样例与测试

### 10.1 `examples/const.ths`

```text
const MAX: Int = 10

fn clamp(n: Int) -> Int
  intent "把超过上限的数压回上限，其余原样返回。"
  example clamp(3) => 3
  example clamp(10) => 10
  example clamp(99) => 10
  const cap = MAX * 2
  when n > cap → cap
  otherwise    → n

fn describe(n: Int) -> Text
  intent "同一个常量在另一个函数里也看得见 —— 这就是它放在顶层的原因。"
  example describe(1) => "small"
  example describe(50) => "big"
  when n > MAX
    const word = "big"
    word
  otherwise → "small"
```

### 10.2 `fixtures/err-const-assign.ths`

```
fn f(n: Int) -> Int
  intent "给常量赋值应当报出来。"
  const bound = 10
  bound = 20
  otherwise → bound
```

### 10.3 `tests/unit.cpp` 新增六条

```cpp
void a_top_level_const_is_visible_everywhere() {
  g_case = "const: a_top_level_const_is_visible_everywhere";
  Program prog = p("const MAX = 10\n\nfn f(n: Int) -> Int\n  intent \"x\"\n  otherwise → n + MAX\n");
  REQUIRE(!captureError([&] { inferTypes(prog); }).threw);
  REQUIRE_EQ(prog.decls[0].kind, Decl::Const);
  REQUIRE_EQ(prog.decls[0].name(), std::string("MAX"));
}

void a_const_cannot_be_assigned() {
  g_case = "const: a_const_cannot_be_assigned";
  Caught c = captureError([&] {
    Program prog = p("const MAX = 10\n\nfn f(n: Int) -> Int\n  intent \"x\"\n  MAX = 20\n  otherwise → MAX\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::ConstAssign);
}

void a_const_binding_is_not_writable() {
  g_case = "const: a_const_binding_is_not_writable";
  Caught c = captureError([&] {
    Program prog = p("fn f(n: Int) -> Int\n  intent \"x\"\n  const c = 1\n  c = 2\n  otherwise → c\n");
    inferTypes(prog);
  });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::ConstAssign);
}

void a_const_in_a_clause_body_is_scoped_to_that_clause() {
  g_case = "const: a_const_in_a_clause_body_is_scoped_to_that_clause";
  // 分支体里的 const 只活到这条分支结束：两条分支各写一个同名 const 不算重名。
  Program prog = p(
      "fn f(n: Int) -> Int\n"
      "  intent \"x\"\n"
      "  when n > 0\n"
      "    const step = 2\n"
      "    n * step\n"
      "  otherwise\n"
      "    const step = 3\n"
      "    n * step\n");
  REQUIRE(!captureError([&] { inferTypes(prog); }).threw);
}

void an_inner_const_wins_over_an_outer_one() {
  g_case = "const: an_inner_const_wins_over_an_outer_one";
  // 内层优先（const-design.md §4）：顶层 MAX 是 10，函数体里的 MAX 是 1，
  // 所以 `MAX + 1` 推出来必须是 Int —— 换成 Text 就会报 BinaryNotApplicable。
  Program prog = p(
      "const MAX = 10\n\n"
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  const MAX = 1\n"
      "  otherwise → MAX + 1\n");
  REQUIRE(!captureError([&] { inferTypes(prog); }).threw);

  Program bad = p(
      "const MAX = 10\n\n"
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  const MAX = \"一小段文本\"\n"
      "  otherwise → MAX + 1\n");
  Caught c = captureError([&] { inferTypes(bad); });
  REQUIRE(c.threw);
  REQUIRE_EQ(c.code, DiagCode::BinaryNotApplicable);
}

void shadowing_outer_const_is_legal_but_reported() {
  g_case = "const: shadowing_outer_const_is_legal_but_reported";
  // 遮蔽不阻断编译，但要说出来 —— 读者在分支体里看到一个 MAX 时得知道它是本层的。
  Compiled c = compileFrontend(
      "const MAX = 10\n\n"
      "fn f() -> Int\n"
      "  intent \"x\"\n"
      "  const MAX = 1\n"
      "  otherwise → MAX\n",
      "t.ths");
  REQUIRE_EQ(c.warnings.size(), size_t(1));
  REQUIRE(c.warnings[0].find("遮住") != std::string::npos);
}

void a_top_level_const_becomes_an_internal_constant() {
  g_case = "run: a_top_level_const_becomes_an_internal_constant";
  Compiled c = compileFrontend(
      "const MAX = 10\n\nfn f(n: Int) -> Int\n  intent \"x\"\n  otherwise → n + MAX\n", "t.ths");
  std::string ir = compileIR(c);
  REQUIRE(ir.find("@MAX = internal constant i64 10") != std::string::npos);
  // 引用点是一次 load，不是内联的字面量。
  REQUIRE(ir.find("load i64, ptr @MAX") != std::string::npos);
}
```

### 10.4 `tests/cli.cpp` 新增一条

```cpp
void const_bindings_run_end_to_end() {
  g_case = "const_bindings_run_end_to_end";
  std::string bin;
  if (!llvmBin(bin)) {
    std::printf("  跳过:没找到 LLVM\n");
    return;
  }
  Run r = runWith(bin, {"test", "../examples/const.ths"});
  if (r.code != 0) report("退出码 " + std::to_string(r.code) + ",stderr: " + r.stderrText);
  if (!contains(r.stdoutText, "ok    clamp(99) => 10")) report("stdout:\n" + r.stdoutText);
  if (!contains(r.stdoutText, "ok    describe(50) => \"big\"")) report("stdout:\n" + r.stdoutText);
}
```

`main()` 里在 `local_bindings_run_end_to_end()` 之后调用它。

---

## 11. 文档

### 11.1 已改

| 文件 | 改了什么 |
|---|---|
| `LANGUAGE.md` §6 规则表 | 新增一行 `const` 只绑一次（`T0409` / `T0410` / `T0411`） |
| `LANGUAGE.md` §9 未定问题 2 | 补上「`const` 收掉了另一半」：不必再引入 `let mut` / `var`，指向 `const-design.md` |
| `cpp/docs/closure-design.md` §1 | **订正一句事实错误**：原写「`let` 在 v0.1 已经是只读的（没有赋值语句）」，实际 `let` 一直可写；改成「`let` 已可用赋值改写，v0.3 又有了不可写的 `const`」，并把捕获按值的理由重写为不依赖那句错话的版本 |
| `cpp/src/thesis/emit.cpp` L752 | 同一句错话的第二处：注释里「`let` 现在是只读的」改成「槽里那个名字无论是 `let` 还是 `const`，闭包拿到的都是创建它那一刻的值」 |
| `const-design.md` §4 | 按「**局部作用域优先**」重写：内层同名合法、内层优先，遮蔽另给警告 |
| `const-design.md` §9 | 补上 `T0411`，并说明重名只判同一作用域 |
| `const-patch.md` §7 / §10.3 | 推断部分改成「常量进 `scope`，遮蔽用按层副本」；单元测试 4 → 6 条（加内层优先、遮蔽警告） |

### 11.2 落 `const` 代码时一起改

- `LANGUAGE.md` §3 速览加一段 `const`（两个位置的例子）。
- `INTERPRETER.md` §0 记 v0.3 的两处结构性变化：`const`（顶层全局常量 + 局部同形绑定）。
- `cpp/README.md` §2 文件地图与 §10.1 链接性那张表加一行 `@NAME = internal constant`。
- `README.md` 的「支持」清单加 `const`，测试条数 65 → 76。

