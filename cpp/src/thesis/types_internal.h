// Shared checker state and declarations; implementations live in types_*.cpp.
#pragma once

#include "thesis/types.h"
#include "thesis/error.h"

#include <set>

namespace thesis::types_detail {

using Scope = std::map<std::string, Ty>;

/// 循环的作用域环境:`break` / `continue` 要先知道「我在不在循环里」。
///
/// 为什么不是一个 int:报错时要说清**是哪一个** —— 只数层数的话,
/// 「不在循环里」和「在循环里但你没写对」在诊断上是一样的,而它们完全不是一件事。
struct LoopEnv {
  /// 当前所在的循环层数。0 表示不在任何循环里(T0447 的判据)。
  size_t depth = 0;
  /// 外层循环的**循环变量名**(`for i in …` 的 `i`)。
  ///
  /// 单独记一份是为了报错时说得准:循环变量不可赋值,但它既不是形参也不是
  /// 捕获值 —— `for` 每轮会把它重新绑定,写它是「想改这一轮的下标」,
  /// 那句话该给的提示和「形参不能改」完全不同。
  std::set<std::string> vars;
};

struct FnSig {
  std::vector<Ty> params;
  Ty ret;
};

/// 一个变体在声明里的形状:有没有字段、字段是什么类型。
/// 字段类型要在检查阶段就 resolve,因为 `when` 的穷尽性判断不跑发射。
struct VariantInfo {
  std::vector<Ty> fields;
  bool hasFields = false;
  /// 字段名,顺序和 `fields` 一样。字段投影 `x.name` 要靠它找下标 ——
  /// `Ty::fields` 只记类型,不记名字(类型相等就够了的地方不该背着名字)。
  std::vector<std::string> fieldNames;
};

struct Impl {
  Program &program;
  std::map<std::string, FnSig> fnSig;
  std::map<std::string, size_t> genericFns, genericEnums;
  std::map<std::string, size_t> instances;
  ConstraintCheck constraints;
  std::map<std::string, size_t> traits;
  std::map<std::pair<std::string, std::string>, std::map<std::string, std::string>> traitMethods;
  /// `impl<T> Trait for List<T>` 这类实现：注册时只记下形态，等某个具体接收者
  /// 真的来调用时再实例化（和泛型枚举实例化同一套 `substituteDecl`）。
  struct GenericTraitImpl {
    std::string trait;
    TypeRef target;
    std::vector<TypeParameter> params;
    size_t decl = 0;
  };
  std::vector<GenericTraitImpl> genericTraitImpls;
  /// 找到 `trait` 在 `receiver` 上的实现；泛型 impl 会就地实例化一次并缓存。
  /// 没有实现时返回 nullptr（调用点负责报带位置的诊断）。
  std::map<std::string, std::string> *findTraitImpl(const std::string &trait, const TypeRef &receiver,
                                                    size_t line);
  bool tryBind(const TypeRef &pattern, const TypeRef &actual, TypeBindings &bindings,
               const std::vector<TypeParameter> &params, size_t line);
  void instantiateTraitImpl(const GenericTraitImpl &generic, const TypeBindings &bindings,
                            const TypeRef &receiver, size_t line);
  bool preparingTraits = false;
  std::vector<std::pair<TypeParameter, TypeRef>> traitObligations;
  void prepareTraits();
  /// 6.4 派生：校验 `enum T derive Eq, Show` 并把它们变成编译器提供的
  /// trait 声明与 `impl`。必须在枚举名字表就位之后、`prepareTraits` 之前调用。
  void prepareDerives();
  void validateTraitCalls(FnDecl &function);
  void checkConstraint(const TypeParameter &parameter, const TypeRef &argument);
  std::map<std::string, Ty> enumTypes;
  size_t typeDepth = 0;
  // Enum fields may be registered after a Map/Set annotation is resolved.
  std::vector<std::pair<Ty, size_t>> collectionInputs;

  TypeRef typeRef(const Ty &t, size_t line);
  size_t instantiate(const std::string &name, const std::vector<TypeRef> &args, bool isEnum,
                     size_t line);
  void bind(const TypeRef &pattern, const Ty &actual, TypeBindings &bindings,
            const std::vector<TypeParameter> &params, size_t line);
  void registerFn(size_t index);
  void registerEnum(size_t index);
  Variants variants;
  std::map<std::string, size_t> enumNames;
  std::map<std::pair<std::string, std::string>, VariantInfo> variantInfo;
  size_t enumShapeDepth = 0;
  bool enumShapesReady = false;
  std::set<std::string> registeredEnumShapes;
  size_t enumShapeRevision = 0;
  size_t recursionRevision = static_cast<size_t>(-1);
  std::set<std::string> productiveEnums, recursiveEnums;
  std::map<std::pair<std::string, std::string>, std::set<size_t>> boxedFields;
  bool requireExhaustive = false;
  /// 当前函数里**可以**被赋值的名字。只有 `let` 建立的名字在这里;
  /// 形参和闭包捕获的值不在 —— 见 T0427。
  ///
  /// 放在 Impl 上是因为 `infer` 处理 `Assign` 时要查它,而 `infer` 是逐层递归的:
  /// 作用域是逐层传参的,而「哪些名字可写」在整个函数里是常量。
  std::set<std::string> assignable;
  std::set<const Expr *> collectionUpdateRoots;
  /// 6.1：`spawn` 只能做 `let` 的初值。这个指针指向**当前正在推断的那条初值**，
  /// `spawn` 只在 `&e == spawnInitializer` 时才合法（否则 T0476）。
  ///
  /// 为什么不是传一个 bool：`implInfer` 的递归调用层数很多，一个布尔量会漏进
  /// 实参、分支值、条件里；「就是这一节点」写成一个身份比较，漏不出去。
  const Expr *spawnInitializer = nullptr;
  const Expr *channelInitializer = nullptr;
  /// 当前函数里由 `spawn` 绑出来的名字 → 行号（规则五：绑了就得用）。
  std::map<std::string, size_t> taskHandles;
  /// `taskHandles` 里已经「用过」的名字：`join` / `join_until` 的第一实参，
  /// 或者作为实参传给了别的函数。
  std::set<std::string> consumedTasks;
  /// 并发 B 期切片：当前函数里由 `channel(...)` 创建出来的通道名 → 行号。
  /// 只有这些名字能调用 `close`（规则九：唯一一个关的人）。
  std::map<std::string, size_t> channelHandles;
  /// 当前函数的**形参**里有哪些是通道。在这些名字上 `close` 报 T0490。
  std::set<std::string> channelParams;
  /// 当前函数里**用 `const` 声明过**的名字。它和 `assignable` 不互补:
  /// 既不在 `assignable` 也不在这里的,是形参和捕获值。
  ///
  /// 分成两个集合是因为「不能赋值」有两种不同的原因,而读者需要知道是哪种 ——
  /// 报 `T0409` 才知道自己写的是 `const`;报 `T0427` 才知道那是形参。
  std::set<std::string> consts;
  /// 文件顶层的 `const`:名字 → 类型。整份文件可见,包括每条分支和每个 example。
  /// 与函数体里的 `const` 不共用 `assignable` —— 本地的 `assignable` 每个函数清空一次。
  std::map<std::string, Ty> globals;
  /// 顶层 `const` 的名字 → 声明行号。遮蔽提示要说清「顶层的那个在第几行」。
  std::map<std::string, size_t> globalConstLines;
  /// 当前函数（含参数与分支体）已经声明过的局部名字。它和 `Scope` 的区别：
  /// `Scope` 从 `globals` 开场，所以「同名」分不出是撞了顶层常量（提示）
  /// 还是撞了同一作用域的局部名字（`T0301`）。
  std::set<std::string> localNames;
  /// 源文件（诊断要取源码行、算修复区间）。可能为空：单测直接调 inferTypes
  /// 时不提供源码，此时警告只带行号、不带修复。
  const Source *src = nullptr;
  /// 推断期间收集的提示（多余标注、遮蔽）。见 `Typed::warnings`。
  std::vector<Warning> warnings;

  /// 遮蔽提示：局部名字和顶层 `const` 同名。警告不阻断编译。
  void warnShadow(const std::string &name, size_t line);
  /// 多余的类型标注提示：注解和推断出来的类型相同，删掉不影响编译。
  void warnRedundantAnnotation(const std::string &name, size_t line);
  /// intent 点名了某个变体、`match` 却没单独写它。1.11 起这是**提示**不是错误；
  /// 带上去重（同一个 match 可能被推断两次）并把 intent 原文一并带上。
  void warnIntentContradiction(const std::string &unhandled, size_t line);
  /// 现在正处在第几层循环里。`break` / `continue` 要靠它判断位置(T0447)。
  /// 循环体在 `checkLoopBody` 里进出时加减,所以它是「当前」而不是「曾经」。
  LoopEnv loopEnv;

  Impl(Program &p, bool exhaustive) : program(p), requireExhaustive(exhaustive) {}
  /// 现在正在推的是哪个函数。诊断要引用 `intent`,而 `intent` 挂在**函数**上,
  /// 不在表达式上 —— 所以这个指针是整个函数体体检期间不变的常量,
  /// 由 `implCheckFn` 进出时设好、退出时还原(闭包/嵌套推推断会重入)。
  /// 为 nullptr 时只能拿到**当前声明**的 intent,拿不到就说拿不到。
  const FnDecl *currentFn = nullptr;

  /// 当前函数写下的 `intent` 原文。没有、为空、或处在 `intent` 自己那一行
  /// (比如「intent 写得太短」这类诊断)时返回空串 —— 不引用自己当前在说的那句话。
  std::string quotedIntent(size_t errorLine) const;

  /// 把 `intent` 挂进一条诊断。挂不上就原样返回 —— 渲染层会看码表开关,
  /// 所以不需要「这条码支不支持」的判断。
  ThesisError withIntent(ThesisError e, size_t errorLine) const;

  ThesisError err(DiagCode code, const std::string &msg, size_t line) const;

  /// 带 hint 的 `err`:提示是诊断的一部分,不是可选项。
  ThesisError err(DiagCode code, const std::string &msg, size_t line,
                  const std::string &hint) const;

  /// 泛型 / trait / 约束检查的统一出口。
  ///
  /// 为什么单独一个名字:这一片的诊断过去是裸 `ThesisError`,既没有文件也没有行号 ——
  /// 标准 ⑤ 要求每条语言诊断都带源码行,而这个文件是所有那类抛点的必经之路。
  /// `hint` 是必填:泛型错误光说「对不上」没用,得说清该怎么改。
  ThesisError genericErr(DiagCode code, const std::string &msg, size_t line,
                         const std::string &hint) const;

  /// 一个枚举声明了哪些变体,按声明顺序。`match` 的穷尽性判断要用它 ——
  /// 「漏了哪几支」这句诊断必须能点名,所以不能只返回个数。
  const std::vector<VariantDecl> &enumVariants(const std::string &enumName) const;

  /// 把类型注解翻译成 Ty,能认得已声明的枚举名。
  ///
  /// 规范身份用枚举**名字**而不是下标:声明 `-> S` 和写法 `S.A` 必须能对上。
  Ty resolve(const TypeRef &t);

  void checkFn(FnDecl &f);
  /// 推断一个表达式,结果写进节点的 `ty`,同时返回给调用方。
  Ty infer(Expr &e, const Scope &scope);
};

std::optional<Ty> binaryResult(const std::string &op, const Ty &lt, const Ty &rt);

/// 递归地问「这个类型里有没有资源句柄」（`Listener` / `Connection`）。
///
/// 用在三个「会活过句柄作用域」的位置：函数返回类型、形参（允许裸露的句柄本身，
/// 不允许 `Result<Listener, …>` 这种容器）、以及顶层 `const`。
/// 不往已声明枚举的字段里走 —— 枚举字段在 `registerEnumShape` 已经单独拒掉了。
inline bool containsResourceType(const Ty &type) {
  if (type.isResource()) return true;
  if (type.element && containsResourceType(*type.element)) return true;
  if (type.ok && containsResourceType(*type.ok)) return true;
  if (type.err && containsResourceType(*type.err)) return true;
  for (const Ty &field : type.fields)
    if (containsResourceType(field)) return true;
  for (const Ty &parameter : type.params)
    if (containsResourceType(parameter)) return true;
  if (type.ret && containsResourceType(*type.ret)) return true;
  return false;
}

bool dependsOnGeneric(Impl &impl, Expr &e, const Scope &known);
bool resultCompatible(const Ty &a, const Ty &b);
Ty containerType(const Ty &type);
std::optional<Ty> mergeBranches(const Ty &a, const Ty &b);

/// 递归地问「这个类型里有没有 C 侧不透明句柄」（`ForeignHandle`）。
///
/// 用在两个地方：函数签名里出现了它就要有 `Foreign` 形参（`T0479`），以及
/// 「只能裸露出现」的各个位置（容器、枚举字段、闭包、顶层 const，`T0480`）。
/// 和 `containsResourceType` 分开是因为句柄**允许**做返回值——规则不一样，
/// 共用一个谓词会让两边的判据纠缠在一起。
inline bool containsForeignHandle(const Ty &type) {
  if (type.isForeignHandle()) return true;
  if (type.element && containsForeignHandle(*type.element)) return true;
  if (type.ok && containsForeignHandle(*type.ok)) return true;
  if (type.err && containsForeignHandle(*type.err)) return true;
  for (const Ty &field : type.fields)
    if (containsForeignHandle(field)) return true;
  for (const Ty &parameter : type.params)
    if (containsForeignHandle(parameter)) return true;
  if (type.ret && containsForeignHandle(*type.ret)) return true;
  return false;
}

/// Infer an expression and write its type back to the AST node.
Ty implInfer(Impl &impl, Expr &e, const Scope &scope, const Ty *expected = nullptr);

/// 位运算内建（`int_and` 等）的签名检查。实现在 `types_bit.cpp`。
Ty inferBitBuiltin(Impl &impl, Expr &e, const Scope &scope, const std::string &name);

/// 定宽类型转换内建（`u8_from_int` 等）的签名检查。实现在 `types_sized.cpp`。
Ty inferSizedConversion(Impl &impl, Expr &e, const Scope &scope, const std::string &name);

/// 内建签名表共用的小工具（定义在 `types_call.cpp`，`types_io_call.cpp` 也用）。
bool capabilityIs(const Ty &type, const char *name);
bool resourceIs(const Ty &type, const char *name);
void requireCallerCapabilities(Impl &impl, const std::vector<Ty> &parameters,
                               const std::string &callee, size_t line);
void rejectPrintedResource(Impl &impl, const Ty &type, size_t line);
void rejectPrintedHandle(Impl &impl, const Ty &type, size_t line);
/// 预置错误枚举在本模块里的名字（带 `$mN$` 前缀）。
std::string builtinEnumName(Impl &impl, const char *base);

/// 碰外部世界的那一片内建（fs / net / http / process / clock / env / println …）。
/// 返回 true 表示名字归它管，`result` 已写好。实现在 `types_io_call.cpp`。
bool inferIoBuiltin(Impl &impl, Expr &e, const Scope &scope, const std::string &name,
                    size_t argc, Ty &result);

Ty inferCall(Impl &impl, Expr &e, const Scope &scope, const Ty *expected);
/// Infer the fixed service codec/crypto signatures and entropy capability gate.
Ty serviceBuiltinResult(Impl &impl, Expr &e, const Scope &scope, const std::string &name);
/// Reject conflicting service error enum layouts before code generation.
void validateServiceErrorShape(Impl &impl, const std::string &name,
                              const std::string &modulePrefix, size_t line);
/// 6.1：这个类型里有没有任务句柄（`Task<T>`，任意深度）。资源是二等值：
/// 句柄只能做 `let` / 形参的最外层类型，别处出现就是 `T0475`。
bool containsTaskResource(const Ty &type);
void requireNoTaskNesting(Impl &impl, const Ty &inner, size_t line, const std::string &where);
/// ROADMAP 7.4 的内建签名表（`types_numeric.cpp`）。名字名单在
/// `numeric_builtins.h`，签名在这里，文档在 `cpp/docs/numeric.md`。
Ty numericBuiltinResult(Impl &impl, Expr &e, const Scope &scope, const std::string &name,
                        size_t argc);
Ty inferEquality(Impl &impl, Expr &e, const Scope &scope);
Ty inferCollectionCall(Impl &impl, Expr &e, const Scope &scope, const Ty *expected);
Ty inferCollectionFor(Impl &impl, Expr &e, const Scope &scope);
void validateCollectionUpdates(Impl &impl, const FnDecl &function);
void validateCollectionUpdateExpression(Impl &impl, const Expr &expression, bool valueRoot = false);
void validateCollectionType(Impl &impl, const Ty &type, size_t line, bool allowUnknown = false);
bool pendingCollectionType(const Ty &type);
void requireComparable(Impl &impl, const Ty &type, size_t line,
                       const std::string &path, bool allowUnknown = false);
void requireCollectionKey(Impl &impl, const Ty &type, size_t line,
                          const std::string &path, bool allowUnknown = false);
void requireFiniteValue(Impl &impl, const Ty &type, size_t line);
void registerEnumShape(Impl &impl, size_t index);
void analyzeRecursiveEnums(Impl &impl);
void validateCollectionInputs(Impl &impl);
void checkExample(Impl &impl, const FnDecl &owner, Example &example);
/// `extern fn` 的签名检查（4.1 调 C 库）：第一个形参必须是 `Foreign`（`T0464`），
/// 其余形参与返回类型必须落在跨界白名单里（`T0465`）。
void checkExternalSignature(Impl &impl, const ExternalDecl &ext, size_t index);
void requireExampleConstant(Impl &impl, const Expr &expression);
void contextualize(Impl &impl, Expr &e, const Ty &target);
void requireKnown(Impl &impl, const Expr &e);
void checkLoopBody(Impl &impl, Expr &block, Scope &scope, LoopEnv &env);

}  // namespace thesis::types_detail
