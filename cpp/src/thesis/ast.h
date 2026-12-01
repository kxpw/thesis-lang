// AST。
//
// 缩进语言里没有「块」表达式,所以函数体是扁平的:
// `body := intent example* clause+`,clause 是 `when 条件 → 表达式` 或 `otherwise → 表达式`。
//
// 表达式节点刻意用**一个扁平结构**而不是变体/继承树:
//   - `children` 的语义随 `kind` 变(List=元素, Unary=[内层], Binary=[左,右],
//     Call=[被调用者, 实参…], Field=[目标], Closure=[体]);
//   - 推断出来的类型直接放在节点的 `ty` 字段里。Rust 版用「节点地址 → 类型」的
//     HashMap,那要求 AST 在编译期间不移动;C++ 里 `std::vector` 一扩容地址就变,
//     类型跟着节点走才不会被移动/拷贝搞错。
//
// Closure 的参数表复用 `Param`(它本来就在 `fn` 和 `enum` 变体上复用),
// 但闭包的参数不能有默认值 —— 语法上就不认。
#pragma once

#include <deque>
#include <string>
#include <vector>

#include "thesis/ty.h"

namespace thesis {

enum class ExprKind {
  Int,
  Float,
  Text,
  Bool,
  Unit,
  /// `(a, b)`：元组字面量。`children` 是字段表达式，顺序就是书写顺序。
  /// 单个元素的括号**不是**元组（`(x)` 就是 `x`），空括号是 `Unit`。
  Tuple,
  List,
  Ident,
  Unary,
  Binary,
  Call,
  Field,
  Closure,
  Assign,
  /// 带插值的文本:`"a {x} b"`。`children` 是交替的「文本段 / 表达式」,
  /// 偶数下标是文本、奇数下标是表达式 —— 见 `Template::parts`。
  Template,
  /// 字段投影:`user.name`。和 `Field`(枚举变体路径)是两件事,分开放是因为
  /// 它们长一样但含义完全不同:`E.V` 左边是类型名,`x.f` 左边是值。
  Proj,
  /// `when` 表达式:分支表本身出现在值的位置。
  When,
  /// `match` 表达式:把带字段的变体拆开。
  Match,
  /// `while 条件` 的缩进块。`children[0]` 是条件,`children[1..]` 是体里的语句。
  /// 循环本身是 Unit —— 它不产生值,只把一件事重复到某个时刻。
  While,
  /// `for 名字 in 起点..终点` 的缩进块。`children[0]` / `children[1]` 是两端,
  /// `children[2..]` 是体;循环变量名放在 `text` 里。
  For,
  /// `break`:跳出最近的一层循环。没有子节点。
  Break,
  /// `continue`:跳到最近的一层循环的下一轮。没有子节点。
  Continue,
  /// 循环体里的一**块**:`children` 是那一层缩进下的所有语句(循环体本身)。
  ///
  /// 为什么需要它:`Stmt` 里放了 `Expr`(循环节点的条件、`let` 的初值),
  /// 而 C++ 的类型不能互相完整包含 —— 要么有一边是指针,要么有一边是残缺的。
  /// 这里选了第三种:循环体在 AST 里也变成一串 `Expr`,每一层用一个 Block 包住。
  /// 于是「语句」和「表达式」共用一棵树,遍历只需要一种递归。
  ///
  /// `Stmt::Loop` 会在这一层被展平:`while` 的 `children[1]` 就是一个 Block。
  Block,
  /// 循环体里的**绑定**:`let` / `const` 在块内第一次给这个名字一个值。
  ///
  /// 为什么不能直接复用 `Assign`:两者在源码里是两件事,语义也不同 ——
  /// `Assign` 要求名字**已经存在**且可写,而绑定是「从这一行起才有这个名字」。
  /// 循环体每轮重新绑定一次,所以名字的生命期是那一轮。形状和 `Assign` 一样
  /// (名字在 `text`,`children[0]` 是初值),发射出来也都是「store 到那个槽」,
  /// 分成两种 kind 是为了让**类型层**能分辨:前者查表、后者建表。
  Bind,
  /// `spawn 调用`（6.1）：结构化并发的任务启动。`children[0]` 是被 spawn 的
  /// 那次调用；它是一个表达式，值是 `Task<T>`，`T` 就是那次调用的返回类型。
  /// 只能出现在 `let` 的初值位置（`T0476`）。
  Spawn
};

/// JS 版 AST 里每种节点的 `kind` 字段。
const char *exprKindName(ExprKind k);

struct TypeRef {
  std::string name;
  std::vector<TypeRef> args;
  /// `Fn<A, B> -> R` 的返回类型。只有 `name == "Fn"` 时才有意义,
  /// 别的类型用它说明多写了一层 `->`,parser 会拒绝。
  std::vector<TypeRef> ret;
  size_t line = 0;
};

struct TypeParameter {
  std::string name;
  std::vector<TypeRef> constraints;
};

struct ParamLite {
  std::string name;
  TypeRef ty;
  size_t line = 0;
};

/// 文本插值里的一段。整个模板按**出现顺序**切成交替的两类:
/// 文本段和表达式段,相邻的同类段已经合并过。
struct TemplatePart {
  bool isExpr = false;
  /// 文本段的内容;表达式段为空。
  std::string text;
  /// 这一段的源码行。
  size_t line = 0;
};

/// `match` 的一条分支:`E.V(a, b) → 表达式` 或 `otherwise → 表达式`。
///
/// 分支体**不**存在这里:`Expr` 里放了 `std::vector<MatchArm>`,而 `MatchArm`
/// 又要装一个 `Expr` 的体 —— 那就是同一个「互相包含」的死结,闭包参数表当初
/// 也是因此才拆开(`ParamLite`)。所以分支体统一放在 `Expr::children` 里:
/// `children[0]` 是被匹配的值,`children[1 + i]` 是第 i 条分支的体。
struct MatchArm {
  bool isOtherwise = false;
  /// 变体路径,`枚举.变体` 拆成两半:`EnumName` / `Variant`。
  std::string enumName;
  std::string variant;
  /// 绑定的字段名。个数和变体的字段数必须相等(`T0433`)。
  std::vector<std::string> binders;
  /// `→` 所在的行,诊断用它。
  size_t line = 0;
};

struct Expr {
  ExprKind kind = ExprKind::Unit;
  size_t line = 0;

  long long intValue = 0;
  double floatValue = 0.0;
  bool boolValue = false;
  /// Text 的内容 / Ident 的名字 / Field 的变体名 / 一元二元的运算符。
  std::string text;
  std::string forValueName;  // Second Map for binder; empty for ranges/List/Set.
  // Source spelling survives namespace resolution for example output.
  std::string sourceText;
  std::vector<TypeRef> typeArgs;
  std::vector<Expr> children;

  /// 类型推断的结果;未推断时为 Unit 且 `hasTy == false`。
  Ty ty;
  bool hasTy = false;
  /// 构造器标记:`Ok(...)` / `Err(...)` 是 Result 的两个分支,
  /// 0 = 普通节点,1 = Ok,-1 = Err,2 = Some,-2 = None（含标识符形式）。
  int resultTag = 0;

  /// Closure 节点专用:参数表和捕获列表。
  ///
  /// 参数名放在 `text` 里是个例外,不值得学。真正的理由是 `Param` 含 `Expr`,
  /// 而闭包的参数表又要放进 `Expr`,互相包含的完整类型在 C++ 里必须有一边先残缺 ——
  /// 与其引入指针和所有权,不如让闭包参数只带「名字 + 类型」:
  /// `closureParams` 和 `children` 里的体下标一起解释,不存在默认值,也就没有默认表达式。
  std::vector<ParamLite> closureParams;
  std::vector<std::string> captures;
  std::vector<Ty> captureTypes;

  /// Call 节点专用：与实参一一对应的名字；空串表示这个实参是位置的。
  /// `f(a: 1, b: 2)` 存成 `{"a", "b"}`。类型检查阶段会把它重排成位置顺序并清空。
  std::vector<std::string> argNames;

  /// Template 节点专用:交替的文本段和表达式段。
  /// 用 `std::vector<TemplatePart>` 而不是「文本 + 子节点」两张表,是因为
  /// 顺序就是语义:`"a{x}b{y}"` 和 `"a{y}b{x}"` 的拼接顺序不同。
  std::vector<TemplatePart> parts;

  /// When 节点专用:分支的**元信息**(条件和体都在 `children` 里,理由同
  /// `MatchArm` —— 一个装 `Expr` 的结构体不能同时被 `Expr` 装)。
  /// 布局:`children[2i]` 是第 i 条的条件,`children[2i+1]` 是它的体;
  /// `otherwise` 没有条件,只占一个体的位置,所以条件位置放一个 Unit 占位。
  /// 用固定步长而不是「有没有条件」,是为了让下标的算法只有一种。
  struct WhenArm {
    bool isOtherwise = false;
    size_t line = 0;
  };
  std::vector<WhenArm> whenArms;

  /// Match 节点专用:`children[0]` 是被匹配的值,`children[1 + i]` 是第 i 条
  /// 分支的体(理由同 `MatchArm`)。
  std::vector<MatchArm> matchArms;

  // Call / Field / Unary 的子节点访问。
  Expr &callee() { return children[0]; }
  const Expr &callee() const { return children[0]; }
  /// Call 的实参个数(children[0] 是被调用者)。
  size_t argCount() const { return children.size() - 1; }
  Expr &argAt(size_t i) { return children[1 + i]; }
  const Expr &argAt(size_t i) const { return children[1 + i]; }
  /// 除 Call 之外的节点(List / Unary / Binary / Field / Assign)按序号取子节点。
  Expr &childAt(size_t i) { return children[i]; }
  const Expr &childAt(size_t i) const { return children[i]; }

  /// 循环体的下标:`while` 是「条件 + 体」,`for` 是「起点、终点 + 体」。
  /// 两种循环的体都在 `children` 的**最后**一位,所以访问器只有一个。
  size_t loopBodyIndex() const { return children.size() - 1; }
  /// 循环体(一个 `Block` 节点)。只有 `While` / `For` 有。
  const Expr &loopBody() const { return children[loopBodyIndex()]; }
  Expr &loopBody() { return children[loopBodyIndex()]; }
};

/// 一层语句(函数体的分支之前那一串,或者一个循环体)。
///
/// 「函数体是一串语句」和「分支表是一张表」是同一个东西的两种读法 ——
/// 但把每一个 `;` 当成一条语句,就等于放弃了「一个函数就是一次提问」的读法:
/// 那会退化成命令式语言。
///
/// 循环引入之后,「一行」变成了「一层」:循环体本身就是一串 `Stmt`,
/// 所以 `Stmt` 是递归的 —— 这棵树的叶子才是真正的语句。
struct Stmt {
  /// 这一层是哪种:一条语句、`let`、`const`、还是循环。
  ///
  /// 枚举值不叫 `Expr` —— 那会遮蔽外面的 `Expr` 类型名,让下面那个成员声明
  /// 变成「找不到类型」(而错误信息只会说「未知重写说明符」)。
  enum Kind { Plain, Let, Const, Loop };
  Kind kind = Plain;
  /// `let` / `const` 的名字(别的种类时为空 —— 循环变量的名字在 `expr.text` 里)。
  std::string name;
  /// `let (a, b) = 元组`：按位置解构。非空时 `name` 为空，`expr` 必须是一个
  /// 字段数相同的元组值。`const` 不支持这个写法（常量要一个名字）。
  std::vector<std::string> tupleNames;
  /// `let` / `const` 的初值,或者语句的表达式;**循环时**是 `ExprKind::While` /
  /// `ExprKind::For` 节点,它的 `children` 里带着循环体那一串 `Stmt`。
  Expr expr;
  /// `const` 的类型注解(`const MAX: Int = 10` 里的 `Int`)。没有注解时 `hasAnno` 为假 ——
  /// 注解是写给读者的,推断才是权威,所以缺省没问题,写错了才是错。
  bool hasAnno = false;
  TypeRef anno;
  size_t line = 0;

  bool isBinding() const { return kind == Let || kind == Const; }
  /// 这一层是不是一个循环。循环体的语句在 `expr.children` 里,
  /// 和别的 `Expr` 子节点一样遍历 —— 但**语义上**它是语句,不是表达式,
  /// 所以凡是要走「语句 vs 表达式」判断的地方都得先看这一个。
  bool isLoop() const { return kind == Loop; }
};

Expr mkAssign(std::string name, Expr value, size_t line);

Expr mkInt(long long value, size_t line);
Expr mkFloat(double value, size_t line);
Expr mkText(std::string value, size_t line);
Expr mkBool(bool value, size_t line);
Expr mkUnit(size_t line);
Expr mkList(std::vector<Expr> items, size_t line);
Expr mkIdent(std::string name, size_t line);
Expr mkUnary(std::string op, Expr inner, size_t line);
Expr mkBinary(std::string op, Expr left, Expr right, size_t line);
Expr mkCall(Expr callee, std::vector<Expr> args, size_t line);
Expr mkField(Expr target, std::string name, size_t line);
Expr mkProj(Expr target, std::string field, size_t line);
Expr mkMatch(Expr subject, std::vector<MatchArm> arms, size_t line);
Expr mkWhile(Expr cond, std::vector<Expr> body, size_t line);
/// `spawn 调用`（6.1）：任务启动表达式，值是 `Task<T>`。
Expr mkSpawn(Expr call, size_t line);
/// `for 名字 in 起点..终点`:两端都是 `Int` 表达式,名字是循环变量。
Expr mkFor(std::string name, Expr from, Expr to, std::vector<Expr> body, size_t line);
Expr mkBreak(size_t line);
Expr mkContinue(size_t line);
/// 一层语句块(循环体)。`items` 是那一层缩进下的全部语句,按书写顺序。
Expr mkBlock(std::vector<Expr> items, size_t line);

/// `Stmt` → `Expr`:**平推一层**。
///
/// `inBlock` 区分两层语义:函数体那一层的 `let` / `const` 不留绑定,名字由
/// 类型层的展开负责;循环体那一层则发成「给这个名字赋值」(`text` 记名字),
/// 因为块里的绑定是那一轮才有的,降级成裸初值会让名字消失。
Expr stmtToExpr(Stmt s, bool inBlock = false);

/// 一串语句 → 一个 Block 表达式节点(`items` = `stmts.size()`)。
Expr bodyToBlock(std::vector<Stmt> &stmts, size_t line);

/// 这个表达式节点是不是一个循环(`while` / `for`)。
bool isLoopExpr(ExprKind k);
/// `break` / `continue`:没有值,而且执行到它之后同一层后面什么都不该发。
bool isTerminatorExpr(ExprKind k);

/// 这个节点是不是「一句话」而不是一个值:循环、`break` / `continue`、赋值、块。
/// 类型层用它决定一个节点能不能被塞进需要值的位置。
bool isStmtExpr(const Expr &e);

struct Param {
  std::string name;
  TypeRef ty;
  /// 默认值;没有就是必填。闭包的参数上恒为 false(语法不接受默认值)。
  bool hasDefault = false;
  Expr defaultExpr;
  size_t line = 0;
};

struct Intent {
  std::string text;
  size_t line = 0;
  /// `intent` 那一行的源码。诊断渲染「intent: …」时要把它摆在下面���
  /// 在解析期存下来而不是渲染期重读文件:一是渲染层没有文件,二是模块
  /// 导入后函数的 intent 来自另一个文件,「重读 program.file」会读错那个。
  std::string sourceLine;
};

struct Example {
  Expr call;
  Expr expected;
  size_t line = 0;
};

/// 一个分支箭头 `->` 在源码里的位置（按 token 的行/列，列从 1 起、按码点计）。
/// `thesis format` 靠它把这些 `->` 规范化成 `→`（见 source_format.cpp）。
struct ArrowMark {
  size_t line = 0;
  size_t col = 0;
};

struct Clause {
  enum Kind { When, Otherwise };
  Kind kind = Otherwise;
  /// When 有 cond;Otherwise 只用 body。
  Expr cond;
  Expr body;
  size_t line = 0;

  const char *kindName() const { return kind == When ? "when" : "otherwise"; }
};

/// 函数体里的一条局部绑定:`let 名字 = 表达式`。
///
/// 只允许写在分支之前(见 parser 里 body 的固定顺序),因为分支是一张表,
/// 每一条都要看到同样的名字。名字从声明处起活到函数体结束。
struct LetBinding {
  std::string name;
  Expr value;
  size_t line = 0;
};

/// 编译器内建的派生（ROADMAP 6.4 / §10 第 3 条）：`enum Point derive Eq, Show`。
///
/// 只允许固定三个名字（`Eq` / `Show` / `Json`），不开放自定义、也没有字段级
/// 配置。`EnumDecl::derives` 保存源码写下的词，检查层把它们变成编译器提供的
/// trait 实现；`FnDecl::derived` 标记「这份方法的函数体由发射器按结构生成」。
enum class DerivedKind { None, Eq, Show, Json };

struct DeriveSpec {
  std::string name;
  size_t line = 0;
};

struct FnDecl {
  std::string name;
  std::string canonicalIdentity;
  std::vector<TypeParameter> typeParams;
  std::string genericOrigin;
  std::vector<TypeRef> typeArgs;
  std::string sourceName;
  /// 导入层给模块私有声明加的名字前缀（`$m0$`）；入口包为空。
  /// 内建调用的错误类型在这里合成，必须跟着同一个前缀走（见 types_call.cpp）。
  std::string modulePrefix;
  std::vector<Param> params;
  bool hasRet = false;
  TypeRef ret;
  bool hasIntent = false;
  Intent intent;
  std::vector<Example> examples;
  /// 顺序固定:intent → example* → prelude → clause+。
  ///
  /// 分支之前的行按书写顺序存在 `prelude` 里,`let` 和赋值混在一起 ——
  /// 顺序有语义:`let a = 1` 之后的 `a = 2` 看得见 `a`,写在前面的赋值则看不见。
  /// 拆成「所有 let」+「所有语句」两个数组会把这个顺序丢掉。
  ///
  /// 循环进来之后这一串里多了 `Stmt::Loop`:它会**原地**推进那些名字
  /// (`let i = 0` / `while …` / `i = i + 1`),写完再落到下面那张表上。
  /// 所以函数体的读法从「一张表」变成「先把值算出来,再交给这张表」——
  /// 表本身没有变,变的只是它的输入可以是算出来的。
  std::vector<Stmt> prelude;
  std::vector<Clause> clauses;
  size_t line = 0;
  /// 这份函数体是派生出来的（`derive Eq` / `derive Show`）：AST 里没有
  /// prelude / clauses，检查层跳过函数体的推断，发射器按结构直接生成。
  DerivedKind derived = DerivedKind::None;
};

struct VariantDecl {
  std::string name;
  std::vector<Param> params;
  size_t line = 0;
};

struct EnumDecl {
  std::string name;
  std::string canonicalIdentity;
  std::vector<TypeParameter> typeParams;
  std::string genericOrigin;
  std::vector<TypeRef> typeArgs;
  std::vector<VariantDecl> variants;
  /// `derive` 子句里的词（按书写顺序、含重复）。检查层负责校验与生成实现。
  std::vector<DeriveSpec> derives;
  size_t line = 0;
};

/// 顶层常量:`const MAX: Int = 10`,与 fn / enum 同级,整个文件可见。
///
/// 和函数体里的 `const` 共用一套语义(一次绑定、不能赋值),区别只在可见范围。
/// 位置不同、规则一条没变 —— 这也是不做成两个关键字的原因。
struct ConstDecl {
  std::string name;
  bool hasAnno = false;
  TypeRef anno;
  Expr value;
  size_t line = 0;
};

/// 一条导入:`import math` 或 `import math (gcd, Half) as m`。
///
/// `path` 是**相对当前文件的路径**,不带 `.ths`(`import math` 读同目录的
/// `math.ths`,`import lib/math` 读 `lib/math.ths`)。不做搜索路径:
/// 相对路径在任何机器上都只有一种解释,而搜索路径要靠环境变量才能复现。
///
/// `names` 为空表示「至少导入一个名字」(语法上 `import x ()` 会被拒),
/// `alias` 为空表示没有 `as` —— 两种写法在检查层各自有含义。
struct ImportDecl {
  std::string path;
  std::vector<std::string> names;
  std::string alias;
  size_t line = 0;
};

struct TraitDecl {
  std::string name;
  std::string canonicalIdentity;
  std::vector<FnDecl> methods;
  size_t line = 0;
};

struct TraitImpl {
  std::string name;
  TypeRef trait;
  TypeRef target;
  /// `impl<T> Trait for List<T>` 的类型参数（含约束）。为空时是具体实现。
  /// 泛型 impl 在**用到时**才实例化：`List<Int>` 与 `List<Text>` 各生成一份
  /// 方法体，符号名和手写具体 impl 完全一样，所以分发点不需要分支。
  std::vector<TypeParameter> typeParams;
  std::vector<FnDecl> methods;
  size_t line = 0;
};

/// `extern fn` 声明（4.1 调 C 库）。写在程序顶层，和 `fn` 同级。
///
/// 它是「声明一个 C 库里的函数」，不是「写一个函数」：没有函数体，
/// 也就没有 `intent` / `example` / 分支表。签名照 `fn` 写，另外带两条子句——
/// `library "z"` 变成链接参数，`symbol "crc32"` 是 C 侧的符号名（缺省就是函数名）。
///
/// 第一个形参必须是 `Foreign` 能力：调 C 库是「什么都可能发生」的口子，
/// 签名上要看得见（见 specs/ffi-design.md §2 规则一）。
struct ExternalDecl {
  FnDecl fn;
  /// `library "z"` 里的库名；空表示这个符号在链接时已经能解析。
  std::string library;
  /// `symbol "crc32"` 里的 C 符号名；空表示用函数名本身。
  std::string symbol;
  size_t line = 0;
};

struct Decl {
  enum Kind { Fn, Enum, Const, Import, Trait, Implementation, External };
  Kind kind = Fn;
  bool isPublic = false;
  /// 这条声明来自哪个源文件（弱规范的绝对路径，`imports.cpp` 里的 `canon`）。
  ///
  /// 6.8 的按包增量构建用它把声明分给包：`canonicalIdentity` 已经带了文件名，
  /// 但 `const` / `impl` / `extern` 三类没有它，只靠名字分不出包。空串表示
  /// 「不是从文件里读出来的」——泛型特化会从源声明复制这个字段，trait 方法
  /// 由推断期补发时显式继承 impl 的归属；剩下的空串一律算入口包。
  std::string ownerFile;
  FnDecl fn;
  EnumDecl en;
  ConstDecl co;
  ImportDecl im;
  TraitDecl tr;
  TraitImpl implementation;
  /// `extern fn` 声明（4.1 调 C 库）：签名 + `library` / `symbol` 子句。
  /// 没有函数体，所以没有 intent / example / prelude / clauses。
  ExternalDecl ext;

  const std::string &name() const {
    switch (kind) {
      case Fn: return fn.name;
      case Enum: return en.name;
      case Const: return co.name;
      case Import: return im.path;
      case Trait: return tr.name;
      case Implementation: return implementation.name;
      case External: return ext.fn.name;
    }
    return fn.name;
  }
  size_t line() const {
    switch (kind) {
      case Fn: return fn.line;
      case Enum: return en.line;
      case Const: return co.line;
      case Import: return im.line;
      case Trait: return tr.line;
      case Implementation: return implementation.line;
      case External: return ext.line;
    }
    return fn.line;
  }
  const char *kindName() const {
    switch (kind) {
      case Fn: return "fn";
      case Enum: return "enum";
      case Const: return "const";
      case Import: return "import";
      case Trait: return "trait";
      case Implementation: return "impl";
      case External: return "extern";
    }
    return "fn";
  }
};

struct Program {
  // Appending specializations must preserve expression/example references.
  std::deque<Decl> decls;
  std::string file;
  /// 出码时**嵌进产物**的那个源文件名（陷阱位置、调用链帧、FFI 入口帧、闭包帧
  /// 都是同一个 IR 字符串常量）。和 `file` 分开是因为两者用途不同：
  ///
  ///   * `file` 给诊断用，保持调用者传进来的路径（绝对 / 相对），人照着能找到；
  ///   * `emitFile` 给产物用，必须是**和构建目录无关**的稳定形式（包内源码写成
  ///     相对项目根，单文件脚本退回文件名），否则同一份源码在不同 checkout
  ///     路径下会链出字节不同的 exe。
  ///
  /// 由 `loadImports` 填相对项目根的形式；直接走 `compileFrontend` 的路径
  /// （工作台探针）默认等于 `file`，行为和以前完全一样。
  std::string emitFile;
  // Resolved executable entry identity; independent of whether main is exported.
  std::string entryFunction;

  /// `namespace acme.math` 声明的**完整**路径（空表示没声明）。导入方绑定的是
  /// 最后一段（`math`），完整路径只给工具和读者看归属。见 specs/namespace-design.md。
  std::string ns;
  size_t nsLine = 0;

  /// 这个文件导入的模块,已经**展开**进 `decls` 之后剩下的一份索引:
  /// 模块名 → 那个模块 `decls` 的区间。导入之后名字在顶层是平的
  /// (可见性靠符号前缀区分),所以检查层只看 `decls` 就够;
  /// 这里留着是为了诊断能说清「这个名字是从哪个模块来的」。
  struct ModuleRef {
    std::string name;   ///< `import math` 里的 `math`
    std::string file;   ///< 解析出来的绝对路径
    size_t begin = 0;   ///< `decls` 里的起点(含)
    size_t end = 0;     ///< 终点(不含)
  };
  std::vector<ModuleRef> modules;

  /// 源码里写成 `->` 的**分支箭头**。函数签名和 `Fn<…>` 里的 `->` 不在这里——
  /// 那些是返回类型箭头，本来就该是 `->`。
  std::vector<ArrowMark> branchArrows;
};

}  // namespace thesis
