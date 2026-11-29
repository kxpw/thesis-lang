// AST + 类型 → LLVM IR(用 C++ API 在内存里建,不写 IR 文本)。
//
// 这一层只做一件事:把每个 Expr 翻成几条指令。所有类型信息都来自 Typed 和
// 节点的 `ty` 字段,这里不再做判断 —— 判断在 types.cpp 里做完了;到这里还能
// 出错就是后端的 bug(`backendBug` 会带上 IR)。
//
// 几条从实现里踩出来的纪律(细节见 INTERPRETER.md §2.4 与 cpp/README.md §3–§4):
//
//   1. 判「块有没有终结指令」只能用 `getTerminatorOrNull()`。裸 `getTerminator()`
//      在空块上是未定义行为(取 `back()`),于是循环体第一条语句被当成死码跳过。
//   2. 建模块有顺序:`emitRuntime()` 必须排在函数体之前,否则按名字找
//      `thesis_concat` 会拿到空指针,IR 里凭空少几条 call 而不报错。
//   3. 发射是递归的(闭包 thunk 是内层函数),所以 `scope_` / `slots_` / `slotTy_`
//      / `writable_` 四个 map 必须成套保存和恢复,少一个就会发出指向**另一个函数**
//      栈槽的 load,`verifyModule` 报 `Referring to an instruction in another function!`。
//   4. 可写名字的权威值只在栈槽里:每条 `Ident` 都重新 `load`,不缓存快照。
//      形参和捕获值不可写,所以它们留在 `scope_` 里读一次就够。
//   5. 循环出口块不能提前补终结指令:循环之后的 `otherwise → …` 还要发在这里。

#include "thesis/emit_internal.h"
#include "thesis/codegen.h"
#include "thesis/generics.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/APInt.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"

#include "thesis/collections.h"
#include "thesis/error.h"
#include "thesis/last_use.h"

namespace thesis {

namespace {

/// `main` 在 IR 里叫 `thesis_main`,避开 C 的入口符号。
///
/// `main` 这个名字是 C 的:一台机器只能有一个,而用户写 `fn main` 的意图是
/// 「程序从这里开始」,不是「我要接管链接」。改名之后 `thesis run` 出来的 exe
/// 行为和普通程序一致(退出码 0),用户 `fn main` 返回非 Unit 也不影响退出码。
std::string llvmName(const std::string &name) { return name == "main" ? "thesis_main" : "f__" + name; }

/// 程序里有没有 `spawn`（6.3 的安全点只在有任务的程序里发射）。
///
/// 判据只看 AST，不看推断结果：`spawn` 是表达式种类，出现在任何函数体里都算。
/// 没有任务的程序一条 `thesis_safepoint` 都不发（目标 2：单线程零开销）。
bool exprUsesTask(const Expr &e) {
  if (e.kind == ExprKind::Spawn) return true;
  for (const Expr &child : e.children)
    if (exprUsesTask(child)) return true;
  return false;
}

}  // namespace

namespace emit_detail {

Emitter::Emitter(const Program &program, const Typed &typed, llvm::Module &module,
                 const EmitScope *scope)
    : program_(program), typed_(typed), mod_(module), ctx_(module.getContext()),
      package_(scope) {
  i64_ = llvm::Type::getInt64Ty(ctx_);
  doubleTy_ = llvm::Type::getDoubleTy(ctx_);
  i1_ = llvm::Type::getInt1Ty(ctx_);
  i8_ = llvm::Type::getInt8Ty(ctx_);
  i32_ = llvm::Type::getInt32Ty(ctx_);
  ptr_ = llvm::PointerType::getUnqual(ctx_);
  voidTy_ = llvm::Type::getVoidTy(ctx_);
  // 1.4：List值统一为canonical payload指针；count/capacity在负载头，
  // 元素经data+16和具体类型GEP访问，heap表决定其拥有边。空List使用永久布局。
  listTy_ = ptr_;
  // ROADMAP 7.4：`Decimal` 的两个机器字。命名结构体（不是匿名的）是为了让 IR 里
  // 一眼认得出它 —— 它是**值**，和 `Float` 一样不进引用计数。
  decimalTy_ = llvm::StructType::create(ctx_, {i64_, i64_}, "thesis.Decimal");
  // 闭包固定是 `{ ptr 代码, ptr 环境 }`。环境擦成 ptr:调用点只知道
  // 「这是个闭包」,不知道它捕获了什么,于是调用永远是三条指令。
  closureTy_ = llvm::StructType::get(ctx_, {ptr_, ptr_});
  debugInfo_ = debugInfoEnabled();
  initDebugInfo();
}

/* ==================================================================== */
/* P0-4 调试信息                                                        */
/* ==================================================================== */

void Emitter::initDebugInfo() {
  if (!debugInfo_) return;
  diBuilder_ = std::make_unique<llvm::DIBuilder>(mod_);
  // 调试信息里写**诊断用的那份路径**（`program_.file`，通常是绝对路径），
  // 而不是产物里嵌的稳定相对路径：调试器要能打开源文件才有得断点。
  // 代价是调试构建不承诺可复现（普通构建仍然承诺，见 `emitFile` 的注释）。
  const std::string file = program_.file.empty() ? std::string("input.ths") : program_.file;
  diFile_ = diBuilder_->createFile(file, "");
  diUnit_ = diBuilder_->createCompileUnit(llvm::dwarf::DW_LANG_C, diFile_, "thesis",
                                          /*isOptimized=*/false, std::string(), /*RV=*/0,
                                          std::string(),
                                          llvm::DICompileUnit::DebugEmissionKind::FullDebug);
  // 必须有这个模块标记：后端见到 `llvm.dbg.cu` 但版本标记为 0 时会**整段丢掉**
  // 调试信息（并在 stderr 说一句 "ignoring debug info with an invalid version"）。
  // 早期版本就是漏了它 —— IR 里 `!dbg` 都在，PDB 里一行都没有。
  mod_.addModuleFlag(llvm::Module::Warning, "Debug Info Version",
                     llvm::DEBUG_METADATA_VERSION);
#ifdef _WIN32
  // COFF 的调试信息是 CodeView。少了这个标记，LLVM 只往 `.debug$S` 里写
  // `S_COMPILE3`（编译单元），**不写行号**（DEBUG_S_LINES），于是 PDB 里
  // 有模块、有符号、一行源码行都没有 —— 断点也就落不下去。
  mod_.addModuleFlag(llvm::Module::Warning, "CodeView", 1);
#endif
}

void Emitter::attachSubprogram(llvm::Function *function, const std::string &name, size_t line) {
  if (!debugInfo_ || diBuilder_ == nullptr || function == nullptr) return;
  if (diSubprograms_.count(function) != 0) return;
  const unsigned sourceLine = static_cast<unsigned>(line == 0 ? 1 : line);
  auto *type = diBuilder_->createSubroutineType(diBuilder_->getOrCreateTypeArray({}));
  auto *subprogram = diBuilder_->createFunction(
      diFile_, name, name, diFile_, sourceLine, type, sourceLine, llvm::DINode::FlagPrototyped,
      llvm::DISubprogram::SPFlagDefinition);
  diSubprograms_[function] = subprogram;
  function->setSubprogram(subprogram);
}

void Emitter::setDebugLoc(size_t line) {
  if (!debugInfo_ || currentLlvmFn_ == nullptr) return;
  const auto found = diSubprograms_.find(currentLlvmFn_);
  if (found == diSubprograms_.end()) return;
  builder_.SetCurrentDebugLocation(llvm::DILocation::get(
      ctx_, static_cast<unsigned>(line == 0 ? 1 : line), 0, found->second));
}

llvm::DIType *Emitter::diType(const Ty &type) {
  if (diBuilder_ == nullptr) return nullptr;
  // 标量按真实机器形状描述，其余（Text / 集合 / 变体 / Result …）在运行期都是
  // 不透明句柄：用指针类型 + 源码名字描述，调试器至少能打印出类型名。
  switch (type.kind) {
    case Ty::Int:
      return diBuilder_->createBasicType("Int", 64, llvm::dwarf::DW_ATE_signed);
    case Ty::Bool:
      return diBuilder_->createBasicType("Bool", 8, llvm::dwarf::DW_ATE_boolean);
    case Ty::Float:
      return diBuilder_->createBasicType("Float", 64, llvm::dwarf::DW_ATE_float);
    default: break;
  }
  const std::string name = type.displayName();
  const auto cached = diTypes_.find(name);
  if (cached != diTypes_.end()) return cached->second;
  // 运行期表示对调试器是黑盒（不透明句柄 / 结构体布局随装箱而变），
  // 只描述「有个叫这个名字的 8 字节值」，能打印类型名就够。
  llvm::DIScope *const scope = diFile_;
  auto *concrete = diBuilder_->createStructType(
      scope, name, diFile_, 0, diBuilder_->createBasicType("i64", 64, llvm::dwarf::DW_ATE_signed),
      64, llvm::DINode::FlagZero, nullptr, diBuilder_->getOrCreateArray({}));
  diTypes_[name] = concrete;
  return concrete;
}

void Emitter::declareLocal(const std::string &name, llvm::AllocaInst *slot, const Ty &type,
                           size_t line) {
  if (!debugInfo_ || diBuilder_ == nullptr || slot == nullptr) return;
  const auto found = diSubprograms_.find(currentLlvmFn_);
  if (found == diSubprograms_.end()) return;
  const unsigned sourceLine = static_cast<unsigned>(line == 0 ? 1 : line);
  auto *variable = diBuilder_->createAutoVariable(found->second, name, diFile_, sourceLine,
                                                  diType(type), /*AlwaysPreserve=*/true);
  auto *location = llvm::DILocation::get(ctx_, sourceLine, 0, found->second);
  diBuilder_->insertDeclare(slot, variable, diBuilder_->createExpression(), location,
                            builder_.GetInsertBlock());
}

void Emitter::finalizeDebugInfo() {
  if (diBuilder_ == nullptr) return;
  diBuilder_->finalize();
  diBuilder_.reset();
}

/* ==================================================================== */
/* 错误                                                                */
/* ==================================================================== */

void Emitter::bug(const std::string &what) const {
  throw ThesisError("后端 bug:" + what).withFile(program_.file);
}

std::string Emitter::nextLabel(const std::string &base) {
  return base + "." + std::to_string(labelCounter_++);
}

size_t Emitter::functionIndex(const std::string &name) const {
  for (size_t i = 0; i < program_.decls.size(); ++i) {
    const Decl &d = program_.decls[i];
    if (d.kind == Decl::Fn && d.fn.name == name) return i;
    // `extern fn`（4.1）也占一个 decl 位置，签名在推断层同样按这个下标存进了
    // `typed_.fnParams` / `typed_.fnRet`，所以这里也要认。
    if (d.kind == Decl::External && d.ext.fn.name == name) return i;
  }
  return program_.decls.size();
}

void Emitter::collectFunctions() {  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::Fn || !d.fn.typeParams.empty()) continue;
    std::vector<llvm::Type *> params;
    const size_t declIndex = functionIndex(d.fn.name);
    for (const auto &p : typed_.fnParams.at(declIndex)) params.push_back(llvmType(p));
    // 返回 Unit 的函数返回 void —— Unit 不进调用约定。
    const size_t index = functionIndex(d.fn.name);
    const Ty ret = typed_.fnRet.count(index) ? typed_.fnRet.at(index) : Ty(Ty::Unit);
    llvm::Type *rt = ret.isUnit() ? voidTy_ : llvmType(ret);
    llvm::FunctionType *ft = llvm::FunctionType::get(rt, params, false);
    // 单模块路径：用户函数一律 internal —— 一个 .ths 是一个翻译单元，模块里
    // 唯一的外部符号是 C 的 main；internal 之后优化器才敢内联、才敢删没人调的。
    //
    // 按包路径（6.8）：本包定义的函数必须对外可见（别的包直接 call 它），
    // 别的包的函数在这里只发声明。这条是**有代价**的，见 specs/PHASE-6.8：
    // 跨包内联和跨包无调删除都没有了，换的是「未变包不重新出码」。
    llvm::GlobalValue::LinkageTypes linkage = llvm::GlobalValue::InternalLinkage;
    if (package_ != nullptr) linkage = llvm::GlobalValue::ExternalLinkage;
    llvm::Function *f = llvm::Function::Create(ft, linkage, llvmName(d.fn.name), mod_);
    fns_[d.fn.name] = f;
  }
  collectExternals();
  collectCallGraph();
}

// `extern fn`（4.1 调 C 库）的符号声明。和用户函数相反：它们是**外部链接**的
// C 符号，链接器在链接时从 `library` 子句给的库里解析。`Foreign` 形参不进 C 的
// 调用约定，所以声明的参数类型从第二个形参起算。
void Emitter::collectExternals() {
  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::External) continue;
    ExternalFn ext;
    ext.symbol = d.ext.symbol.empty() ? d.ext.fn.name : d.ext.symbol;
    const FnDecl &f = d.ext.fn;
    std::vector<llvm::Type *> params;
    // 第一个形参是 `Foreign`，不传给 C。
    for (size_t i = 1; i < f.params.size(); ++i) {
      const Ty t = typed_.fnParams.at(functionIndex(f.name)).at(i);
      params.push_back(llvmType(t));
    }
    const Ty ret = typed_.fnRet.at(functionIndex(f.name));
    llvm::Type *rt = ret.isUnit() ? voidTy_ : llvmType(ret);
    ext.fn = llvm::Function::Create(llvm::FunctionType::get(rt, params, false),
                                    llvm::GlobalValue::ExternalLinkage, ext.symbol, mod_);
    externalFns_[f.name] = ext;
  }
}

// 调用图的 Tarjan SCC。只为一个判据服务：探栈该不该插（见 emit_calls.cpp:398）。
// 建图只看 `Call` 节点的被调用者名字是否是用户函数——闭包调用、字段调用、
// 内置函数一律不进图，它们不构成递归循环，也从不探栈。
void Emitter::collectCallGraph() {
  std::map<std::string, std::set<std::string>> edges;
  std::function<void(const Expr &, std::set<std::string> &)> calls;
  calls = [&](const Expr &e, std::set<std::string> &into) {
    if (e.kind == ExprKind::Call && e.callee().kind == ExprKind::Ident &&
        fns_.count(e.callee().text)) {
      into.insert(e.callee().text);
    }
    for (const Expr &c : e.children) calls(c, into);
  };
  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::Fn || !d.fn.typeParams.empty()) continue;
    auto &out = edges[d.fn.name];
    for (const Stmt &s : d.fn.prelude) calls(s.expr, out);
    for (const Clause &c : d.fn.clauses) {
      calls(c.cond, out);
      calls(c.body, out);
    }
  }
  // Tarjan（迭代写法，递归写法在大函数图上会自己把编译器栈打穿）。
  std::map<std::string, int> index, low;
  std::map<std::string, bool> onStack;
  std::vector<std::string> stack;
  int next = 0;
  size_t component = 0;
  std::function<void(const std::string &)> strong;
  strong = [&](const std::string &v) {
    index[v] = low[v] = next++;
    stack.push_back(v);
    onStack[v] = true;
    for (const std::string &w : edges[v]) {
      if (!index.count(w)) {
        strong(w);
        low[v] = std::min(low[v], low[w]);
      } else if (onStack[w]) {
        low[v] = std::min(low[v], index[w]);
      }
    }
    if (low[v] != index[v]) return;
    std::vector<std::string> part;
    while (true) {
      std::string w = stack.back();
      stack.pop_back();
      onStack[w] = false;
      part.push_back(w);
      if (w == v) break;
    }
    const size_t id = component++;
    for (const std::string &w : part) {
      sccOf_[w] = id;
      // SCC 大小 > 1 就是一个真环；大小为 1 时只有自己调自己才算环。
      if (part.size() > 1 || edges[w].count(w)) inCycle_.insert(w);
    }
  };
  for (const auto &[name, out] : edges) {
    (void)out;
    if (!index.count(name)) strong(name);
  }
}


void Emitter::emitGlobalConsts() {
  // Fold the same semantic fields as equalityFor, never padding or inactive lanes.
  // Nonempty constant Lists and Result constructors retain their existing diagnostics.
  std::function<std::optional<bool>(llvm::Constant *, llvm::Constant *, const Ty &)> equal;
  equal = [&](llvm::Constant *left, llvm::Constant *right, const Ty &type) -> std::optional<bool> {
    switch (type.kind) {
      case Ty::Unit:
        return true;
      case Ty::Int: case Ty::Bool: {
        auto *a = llvm::dyn_cast<llvm::ConstantInt>(left);
        auto *b = llvm::dyn_cast<llvm::ConstantInt>(right);
        if (a && b) return a->getValue() == b->getValue();
        return std::nullopt;
      }
      case Ty::Float: {
        auto *same = foldFloatBinary("==", left, right);
        if (auto *bit = llvm::dyn_cast_or_null<llvm::ConstantInt>(same)) return !bit->isZero();
        return std::nullopt;
      }
      case Ty::Text: case Ty::Path: {
        // All currently representable Text constants come from stringConstant's pool,
        // including globals and projections. Use thesis_text_equal's C-string semantics.
        const std::string *a = nullptr, *b = nullptr;
        for (const auto &entry : stringPool_) {
          if (entry.second == left) a = &entry.first;
          if (entry.second == right) b = &entry.first;
        }
        if (a && b) return std::strcmp(a->c_str(), b->c_str()) == 0;
        return std::nullopt;
      }
      case Ty::List:
        if (left == emptyListConstant() && right == emptyListConstant()) return true;
        return std::nullopt;
      case Ty::Option: {
        auto *a = llvm::dyn_cast_or_null<llvm::ConstantInt>(left->getAggregateElement(0u));
        auto *b = llvm::dyn_cast_or_null<llvm::ConstantInt>(right->getAggregateElement(0u));
        if (!a || !b) return std::nullopt;
        if (a->getValue() != b->getValue()) return false;
        if (a->isZero() || type.element->isUnit()) return true;
        return equal(left->getAggregateElement(1u), right->getAggregateElement(1u), *type.element);
      }
      case Ty::Variant: case Ty::Payload: {
        auto *a = llvm::dyn_cast_or_null<llvm::ConstantInt>(left->getAggregateElement(0u));
        auto *b = llvm::dyn_cast_or_null<llvm::ConstantInt>(right->getAggregateElement(0u));
        if (!a || !b) return std::nullopt;
        if (a->getValue() != b->getValue()) return false;
        const auto &layout = layoutOf(type.enumName);
        for (const auto &variant : layout.fields) {
          if (layout.tags.at(variant.first) != a->getSExtValue()) continue;
          auto *leftFields = left->getAggregateElement(1u);
          auto *rightFields = right->getAggregateElement(1u);
          for (size_t i = 0; i < variant.second.size(); ++i) {
            if (variant.second[i].isUnit()) continue;
            const unsigned lane = layout.indices.at(variant.first).at(i);
            auto *leftValue = leftFields->getAggregateElement(lane);
            auto *rightValue = rightFields->getAggregateElement(lane);
            if (boxedField(type.enumName, variant.first, i)) {
              leftValue = unboxConstant(leftValue);
              rightValue = unboxConstant(rightValue);
            }
            auto same = equal(leftValue, rightValue, variant.second[i]);
            if (!same.has_value() || !*same) return same;
          }
          return true;
        }
        return std::nullopt;
      }
      case Ty::Result: case Ty::Closure: case Ty::Collection:
        return std::nullopt;
      // 能力不是常量：它只能从形参来，常量折叠这里没有它的事。
      case Ty::Capability:
        return std::nullopt;
      // 资源句柄同理：只在运行期由 net_* 造出来，没有源码常量。
      case Ty::Resource:
        return std::nullopt;
      // C 句柄只在运行期由 extern fn 返回，源码里没有它的常量。
      case Ty::ForeignHandle:
        return std::nullopt;
      // ROADMAP 7.4：`Decimal` 的相等就是比缩放整数。`BigInt` 的顶层常量需要
      // 堆分配（它的载荷大小不定），而顶层 `const` 只能放 LLVM 的不可变全局，
      // 所以 `BigInt` 的常量走「不支持」这一支 —— 和 `List` 的非空常量同一条路。
      case Ty::Decimal: case Ty::BigInt: case Ty::FloatArray:
        return std::nullopt;
      // 6.1：任务句柄不是常量（它的寿命就是函数体），常量折叠没有它的事。
      case Ty::Task:
        return std::nullopt;
    }
    return std::nullopt;
  };
  std::function<llvm::Constant *(const Expr &)> constant = [&](const Expr &e) -> llvm::Constant * {
    if (e.ty.kind == Ty::Option) {
      auto *type = llvm::cast<llvm::StructType>(llvmType(e.ty));
      if (e.resultTag == 2) {
        llvm::Constant *payload = e.ty.element->isUnit() ? llvm::ConstantInt::get(i8_, 0) : constant(e.argAt(0));
        return llvm::ConstantStruct::get(type, {llvm::ConstantInt::get(i8_, 1), payload});
      }
      if (e.resultTag == -2)
        return llvm::Constant::getNullValue(type);
    }
    switch (e.kind) {
      case ExprKind::Int:
        return llvm::ConstantInt::get(i64_, static_cast<uint64_t>(e.intValue), true);
      case ExprKind::Float:
        return llvm::ConstantFP::get(doubleTy_, e.floatValue);
      case ExprKind::Bool:
        return llvm::ConstantInt::get(i1_, e.boolValue ? 1 : 0);
      case ExprKind::Text:
        return llvm::cast<llvm::Constant>(stringConstant(e.text));
      case ExprKind::Call: {
        const Expr &callee = e.callee();
        // ROADMAP 7.4：`Decimal` 的构造在常量里折叠。推断层已经把
        // `decimal_from_text` / `decimal_from_int` / `decimal_unwrap` 求成了
        // 一个编译期已知的缩放整数，这里只要把它发成 `{ i64, i64 }` 常量。
        if (callee.kind == ExprKind::Ident &&
            (callee.text == "decimal_from_text" || callee.text == "decimal_from_int" ||
             callee.text == "decimal_unwrap" || callee.text == "decimal_round")) {
          const auto folded = foldDecimalConstant(e);
          if (!folded) break;
          return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(decimalTy_),
              {llvm::ConstantInt::getSigned(i64_, folded->lo),
               llvm::ConstantInt::getSigned(i64_, folded->hi)});
        }
        if (callee.kind == ExprKind::Ident && (callee.text == "float_from_int" ||
            callee.text == "int_from_float" || callee.text == "text_from_float" || callee.text == "text_to_float")) {
          if (auto *folded = foldFloatCall(e, constant(e.argAt(0)))) return folded;
          break;
        }
        if (callee.kind != ExprKind::Field) break;
        const auto &layout = layoutOf(callee.childAt(0).text);
        auto *slot = llvm::cast<llvm::StructType>(slotType(callee.childAt(0).text));
        std::vector<llvm::Constant *> payload;
        for (llvm::Type *field : slot->elements()) payload.push_back(llvm::Constant::getNullValue(field));
        payload[0] = llvm::ConstantInt::get(i64_, layout.tags.at(callee.text));
        for (size_t i = 0; i < e.argCount(); ++i) {
          llvm::Constant *value = constant(e.argAt(i));
          if (boxedField(callee.childAt(0).text, callee.text, i))
            value = boxConstant(value, layout.fields.at(callee.text).at(i));
          const unsigned field = layout.indices.at(callee.text).at(i);
          if (field >= payload.size() || value->getType() != slot->getElementType(field))
            throw ThesisError("顶层 const 的变体负载与枚举布局不兼容")
                .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file).at(e.line, 1);
          payload[field] = value;
        }
        return llvm::ConstantStruct::get(layout.type, {
            llvm::ConstantInt::get(i64_, layout.tags.at(callee.text)),
            llvm::ConstantStruct::get(slot, payload)});
      }
      case ExprKind::Proj: {
        llvm::Constant *base = constant(e.childAt(0));
        const auto &layout = layoutOf(e.childAt(0).ty.enumName);
        auto *value = base->getAggregateElement(1u)->getAggregateElement(fieldIndex(e, layout));
        if (boxedField(e.childAt(0).ty.enumName, layout.fields.begin()->first,
                       static_cast<size_t>(e.intValue))) value = unboxConstant(value);
        return value;
      }
      case ExprKind::Field: {
        const auto &layout = layoutOf(e.childAt(0).text);
        return llvm::ConstantStruct::get(layout.type, {llvm::ConstantInt::get(i64_, layout.tags.at(e.text)),
            llvm::Constant::getNullValue(slotType(e.childAt(0).text))});
      }
      case ExprKind::Ident: {
        auto it = globals_.find(e.text);
        if (it != globals_.end()) {
          if (auto *initializer = it->second->getInitializer()) return initializer;
          bug("顶层 const 引用了无初值的常量 " + e.text);
        }
        bug("顶层 const 引用了尚未定义的常量 " + e.text);
      }
      case ExprKind::Unary: {
        llvm::Constant *v = constant(e.childAt(0));
        if (e.text == "-") {
          if (auto *real = llvm::dyn_cast<llvm::ConstantFP>(v)) {
            auto value = real->getValueAPF(); value.changeSign();
            return llvm::ConstantFP::get(ctx_, value);
          }
        }
        if (auto *ci = llvm::dyn_cast<llvm::ConstantInt>(v)) {
          // 先在无符号域取负:对 INT64_MIN 取负在 int64_t 里是 C++ UB,
          // 而运行期的 CreateNeg 是回绕的 —— 两条路径必须一致。
          if (e.text == "-") return llvm::ConstantInt::get(
              v->getType(), uint64_t{0} - static_cast<uint64_t>(ci->getSExtValue()), true);
          if (e.text == "not") return llvm::ConstantInt::get(v->getType(), !ci->isZero());
        }
        break;
      }
      case ExprKind::Binary: {
        llvm::Constant *l = constant(e.childAt(0));
        llvm::Constant *r = constant(e.childAt(1));
        if (e.text == "==" || e.text == "!=") {
          auto same = equal(l, r, e.childAt(0).ty);
          if (same.has_value()) return llvm::ConstantInt::get(i1_, e.text == "==" ? *same : !*same);
          break;
        }
        if (auto *folded = foldFloatBinary(e.text, l, r)) return folded;
        auto *li = llvm::dyn_cast<llvm::ConstantInt>(l);
        auto *ri = llvm::dyn_cast<llvm::ConstantInt>(r);
        if (li != nullptr && ri != nullptr) {
          const int64_t a = li->getSExtValue(), b = ri->getSExtValue();
          // 加减乘全程在无符号域算:a + b 在 int64_t 里溢出是 C++ UB,
          // 事后再 static_cast<uint64_t> 已经晚了。
          const uint64_t ua = static_cast<uint64_t>(a), ub = static_cast<uint64_t>(b);
          if (e.text == "+") return llvm::ConstantInt::get(i64_, ua + ub, true);
          if (e.text == "-") return llvm::ConstantInt::get(i64_, ua - ub, true);
          if (e.text == "*") return llvm::ConstantInt::get(i64_, ua * ub, true);
          // 除零保持原样:不折叠,交给运行期的 div.zero 陷阱。
          // MIN / -1 在 C++ 里是 UB,但运行期路径(div.safe)把它回绕成 MIN、余数 0,
          // 这里必须给出同一个答案,否则常量折叠和运行期语义分叉。
          if (e.text == "/" && b != 0) {
            if (a == std::numeric_limits<int64_t>::min() && b == -1)
              return llvm::ConstantInt::get(i64_, ua, true);
            return llvm::ConstantInt::get(i64_, static_cast<uint64_t>(a / b), true);
          }
          if (e.text == "%" && b != 0) {
            if (a == std::numeric_limits<int64_t>::min() && b == -1)
              return llvm::ConstantInt::get(i64_, uint64_t{0}, true);
            return llvm::ConstantInt::get(i64_, static_cast<uint64_t>(a % b), true);
          }
          if (e.text == "<") return llvm::ConstantInt::get(i1_, a < b);
          if (e.text == "<=") return llvm::ConstantInt::get(i1_, a <= b);
          if (e.text == ">") return llvm::ConstantInt::get(i1_, a > b);
          if (e.text == ">=") return llvm::ConstantInt::get(i1_, a >= b);
        }
        break;
      }
      case ExprKind::List: {
        if (e.children.empty()) {
          return emptyListConstant();
        }
        throw ThesisError("顶层 const 非空列表尚不支持；请在函数内定义")
            .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file).at(e.line, 1);
      }
      default:
        break;
    }
    throw ThesisError("顶层 const 的初值不是支持的常量表达式")
        .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file).at(e.line, 1);
  };

  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::Const) continue;
    // 6.8 按包发射：只发本包和更早的依赖包的常量。函数体只会引用这些；
    // 后面包的常量在这个模块里是死数据，发出来只会白白依赖它的初值。
    if (package_ != nullptr && !package_->consts.count(d.co.name)) continue;
    llvm::Type *t = llvmType(d.co.value.ty);
    if (t == voidTy_) continue;
    llvm::Constant *c = constant(d.co.value);
    auto *gv = new llvm::GlobalVariable(mod_, t, true, llvm::GlobalValue::InternalLinkage,
                                        c, "g__" + d.co.name);
    gv->setAlignment(mod_.getDataLayout().getABITypeAlign(t));
    globals_[d.co.name] = gv;
  }
}

/* ==================================================================== */
/* 入口                                                                */
/* ==================================================================== */

void Emitter::run(const std::vector<ExampleSpec> &examples, const std::string &testResultPath, bool leakCheck) {
  leakCheck_ = leakCheck;
  // 6.3：只有程序里出现过 `spawn` 才发安全点；纯单线程程序零调用。
  tasksUsed_ = false;
  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::Fn) continue;
    for (const Stmt &s : d.fn.prelude)
      if (exprUsesTask(s.expr)) { tasksUsed_ = true; break; }
    if (tasksUsed_) break;
    for (const Clause &c : d.fn.clauses)
      if (exprUsesTask(c.cond) || exprUsesTask(c.body)) { tasksUsed_ = true; break; }
    if (tasksUsed_) break;
  }
  emitRuntime();
  collectEnums();
  collectFunctions();
  // 最后使用转移的形参收养是**全程序**性质（调用点决定被调方形参要不要接过
  // 一份所有权），必须在发函数体之前一次算好。发射期只查集合。
  //
  // 6.8：按包发射时仍然用全程序的收养结果。收养集合是**接口的一部分**
  // （它决定调用点交不交出那一份引用），所以它进了包的接口哈希；改函数体
  // 若改变了某个导出形参的收养状态，依赖方会重编（见 run.cpp 的
  // `interfaceFingerprint`）。
  adoptedParams_ = ownedParams(program_);
  // 顶层 const 要在函数体之前发:引用它们的地方可能在任何函数里。
  emitGlobalConsts();
  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::Fn || !d.fn.typeParams.empty()) continue;
    if (package_ != nullptr && !package_->ownedFunctions.count(d.fn.name)) continue;
    if (d.fn.derived != DerivedKind::None) emitDerivedFunction(d.fn);
    else emitFunction(d.fn);
  }
  if (!examples.empty()) emitTestDriver(examples, testResultPath);
  emitCFunctions();
  emitModuleTypes();
  // 调试信息必须在模块交出去之前收尾：`finalize` 把编译单元挂进 named metadata。
  finalizeDebugInfo();
}

}  // namespace emit_detail

void emitProgram(const Program &program, const Typed &typed,
                 const std::vector<ExampleSpec> &examples, llvm::Module &module,
                 const std::string &testResultPath, bool leakCheck, const EmitScope *scope) {
  emit_detail::Emitter emitter(program, typed, module, scope);
  emitter.run(examples, testResultPath, leakCheck);
}

}  // namespace thesis
