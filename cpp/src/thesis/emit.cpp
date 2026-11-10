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

#include "thesis/emit.h"
#include "thesis/generics.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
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

namespace thesis {

namespace {

/// `main` 在 IR 里叫 `thesis_main`,避开 C 的入口符号。
///
/// `main` 这个名字是 C 的:一台机器只能有一个,而用户写 `fn main` 的意图是
/// 「程序从这里开始」,不是「我要接管链接」。改名之后 `thesis run` 出来的 exe
/// 行为和普通程序一致(退出码 0),用户 `fn main` 返回非 Unit 也不影响退出码。
std::string llvmName(const std::string &name) { return name == "main" ? "thesis_main" : name; }

}  // namespace

namespace {

class Emitter;

/// 一个枚举在 IR 里的布局。
///
/// **一个枚举只有一个布局**,这是整个后端最不显眼但必须做对的决定:
/// `-> Request` 声明的形参和 `Request.Get("/")` 传进来的实参,在同一个签名位置上
/// 必须是同一个 LLVM 类型,否则 `verifyModule` 会拒绝整份 IR。所以统一成
/// `{ i64 编号, 最宽负载 }`:不带字段的变体把负载填零,带字段的放进去。
///
/// 负载槽由「枚举里最宽的那一支」决定,宽窄按分配大小算;大小相同时有个次序
/// (结构体 > 指针 > 整数)。这条次序不是审美:ptr 和 i64 的分配大小都是 8,
/// 只比大小的话一个带 `Text` 的变体会被塞进 `i64` 槽,`extractvalue` 就把地址
/// 当成数用了。
struct EnumLayout {
  llvm::StructType *type = nullptr;
  /// 每个变体的字段类型(按声明顺序)。发射 `E.V(...)` 和 `match` 解构时要它。
  std::map<std::string, std::vector<Ty>> fields;
  /// 变体名 → 编号。
  std::map<std::string, long long> tags;
  std::map<std::string, std::vector<unsigned>> indices;
  bool building = false;
};

/// `Ok` / `Err` 的目标类型表:AST 节点 → 上下文给出的 `Result<A, B>`。
///
/// `Ok(3)` 自己推出来的是半成品 `Result<Int, Int>`,真正选表示要知道声明里的
/// `B`。所以 `emitFn` 先扫一遍函数体,把签名上的 Result 记进这张表。
/// 它**是函数体自己的状态**,必须随递归发射路径传下去 —— 放进成员变量会被
/// 内层调用覆盖(症状是莫名其妙地「变体放不进值槽」)。
using CtorIntended = std::map<const Expr *, Ty>;

class Emitter {
 public:
  Emitter(const Program &program, const Typed &typed, llvm::Module &module)
      : program_(program), typed_(typed), mod_(module), ctx_(module.getContext()) {
    i64_ = llvm::Type::getInt64Ty(ctx_);
    i1_ = llvm::Type::getInt1Ty(ctx_);
    i8_ = llvm::Type::getInt8Ty(ctx_);
    i32_ = llvm::Type::getInt32Ty(ctx_);
    ptr_ = llvm::PointerType::getUnqual(ctx_);
    voidTy_ = llvm::Type::getVoidTy(ctx_);
    // 列表对所有元素类型都是同一个 `{ i64, ptr }` —— 元素是同构的裸指针,
    // 读写都经过 GEP 和具体元素类型。这样不同元素类型的列表能出现在同一个
    // phi 里(`when c → [] otherwise → [1, 2]`)。
    listTy_ = llvm::StructType::get(ctx_, {i64_, ptr_});
    // 闭包固定是 `{ ptr 代码, ptr 环境 }`。环境擦成 ptr:调用点只知道
    // 「这是个闭包」,不知道它捕获了什么,于是调用永远是三条指令。
    closureTy_ = llvm::StructType::get(ctx_, {ptr_, ptr_});
  }

  void run(const std::vector<const Expr *> &calls);

 private:
  /* ---------- 模块级 ---------- */

  void emitRuntime();
  void collectEnums();
  void emitGlobalConsts();
  void collectFunctions();
  size_t functionIndex(const std::string &name) const;
  void emitFunction(const FnDecl &fn);
  void emitTestDriver(const std::vector<const Expr *> &calls);
  void emitOptionValue(llvm::Value *value, const Ty &type);
  void emitResultValue(llvm::Value *value, const Ty &type);
  void emitTestScalar(llvm::Value *payload, const Ty &inner, const char *what);
  void emitListTestValue(llvm::Value *list, const Ty &listTy, const std::string &prefix,
                         bool newline = true);
  void emitCFunctions();

  /* ---------- 类型 ---------- */

  llvm::Type *llvmType(const Ty &t);
  /// `TypeRef` → `Ty`。发射层只认内建类型和本文件声明的枚举;
  /// 其余组合(Result / Fn / List)按名字和类型参数展开。
  Ty resolveTypeRef(const TypeRef &t);
  /// 合成一个 `Ident` 节点,给「捕获可写名字时重新读一次栈槽」这类场合用。
  static Expr makeIdent(const std::string &name, size_t line);
  const EnumLayout &layoutOf(const std::string &enumName);
  /// 变体字段的下标。`Expr::intValue` 是 `long long`,推断层保证它非负且小于
  /// 字段个数;这里把那个不变量写成断言,以免将来静默变成天文数字的 `size_t`
  /// 去喂 `.at()` —— 那是未被捕的 `out_of_range`,用户只看到 `terminate`。
  unsigned fieldIndex(const Expr &e, const EnumLayout &layout) const;
  /// 一个 `{ i64 tag, 负载 }` 里负载槽的类型。
  llvm::Type *slotType(const std::string &enumName);

  /// Result 的运行期表示:`{ i8 tag, 成功值, 失败值 }`,两支各有自己的位置。
  llvm::StructType *resultStruct(const Ty &t);
  /// 其中一支的位置类型(`Unit` 占一个字节)。
  llvm::Type *resultSlotType(const Ty &branch);

  /* ---------- 表达式 ---------- */

  llvm::Value *emitExpr(const Expr &e);
  llvm::Value *emitIdentValue(const Expr &e);
  llvm::Value *emitBinary(const Expr &e);
  llvm::Value *emitUnary(const Expr &e);
  llvm::Value *emitCall(const Expr &e);
  llvm::Value *emitFunctionCall(const Expr &e, llvm::Function *fn);
  llvm::Value *emitBuiltin(const Expr &e, const std::string &name);
  llvm::Value *emitCtor(const Expr &e, bool isOk);
  llvm::Value *emitField(const Expr &e);
  llvm::Value *emitProj(const Expr &e);
  llvm::Value *emitList(const Expr &e);
  llvm::Value *emitTemplate(const Expr &e);
  llvm::Value *emitWhen(const Expr &e);
  llvm::Value *emitMatch(const Expr &e);
  llvm::Value *emitClosure(const Expr &e);
  llvm::Value *emitIterator(const Expr &e, const std::string &name);
  void emitAssign(const Expr &e);
  void emitBind(const Expr &e);

  /* ---------- 语句与循环 ---------- */

  void emitBlock(const Expr &block);
  void emitLoop(const Expr &e);
  void emitWhile(const Expr &e);
  void emitFor(const Expr &e);
  void emitStmt(const Expr &e);

  /* ---------- 辅助 ---------- */

  /// 发一次函数体(形参之后的 prelude + 分支表),把结果写进 `retSlot`。
  /// 闭包 thunk 和普通函数共用它,区别只在参数怎么进作用域。
  void emitBody(const FnDecl &fn, llvm::Function *fnLLVM, const CtorIntended &intended);

  /// 闭包 thunk —— 它是**另一个函数**,插入点会被搬走,回来靠 InsertPointGuard。
  llvm::Function *thunkFor(const Expr &closure);

  /// 值 → 槽(声明类型 → 负载槽 / Result 值槽)。
  llvm::Value *coerceSlot(llvm::Value *v, const Ty &from, const Ty &to);
  /// 槽 → 值,必须和 `coerceSlot` 严格互逆。
  llvm::Value *slotValue(llvm::Value *slot, const Ty &from, const Ty &to);

  void pushScope();
  void popScope();
  /// 在入口块里发一条 alloca,并把插入点还回来。
  llvm::AllocaInst *createEntryAlloca(llvm::Type *t, const std::string &name);

  void closeTo(llvm::BasicBlock *target);
  std::string nextLabel(const std::string &base);

  llvm::Constant *stringConstant(const std::string &text);
  static bool isText(const Ty &t);
  /// Value about to be stored somewhere that outlives it: make it an owned reference.
  llvm::Value *ownText(llvm::Value *v, const Ty &ty);
  /// R2: 把一个 `List` 值(结构体 `{len,data}`)存进活得更久的槽 —— 对它的缓冲区加一。
  /// 空列表的 `data` 是 null,运行期会跳过,所以不用先判空。
  llvm::Value *ownList(llvm::Value *v, const Ty &ty);
  /// R3: 对一个 `List` 值的缓冲区减一。和 `ownList` 严格成对。
  void releaseList(llvm::Value *v, const Ty &ty);
  /// `thesis_list_new` 的 `elemKind` 参数:决定运行期递归释放元素时该调哪个函数。
  /// 元素类型在发射期已知(同构列表),所以这是一个编译期常量,不需要运行期反射。
  llvm::Value *listElemKind(const Ty &elem);
  /// 把一个 `List` 值的缓冲区登记为当前函数的 owned 槽(r3 在作用域/循环退出时释放)。
  void ownListSlot(llvm::AllocaInst *slot);
  /// 集合句柄槽。和 `ownSlot` 的差别:句柄已经带着 refs == 1(刚 `*_new` 出来),
  /// 而槽自己也要持一份 —— 所以登记时 retain 一次、退出时 release 一次。
  void ownHandleSlot(llvm::AllocaInst *slot);
  /// 按类型把 `v` 变成「存进槽之后仍然有效」的拥有值:Text 加一、List 的 data 加一、
  /// 集合句柄加一,其余原样返回。
  llvm::Value *ownValue(llvm::Value *v, const Ty &ty);
  /// Register a `let` Text slot with the innermost scope; it starts null.
  void ownSlot(llvm::AllocaInst *slot);
  /// R3: release (and null) every owned slot in scopes `from..` of the current function.
  void releaseScopes(size_t from);
  llvm::Function *runtimeFn(const std::string &name, llvm::FunctionType *type);
  const CtorIntended &intended() const { return *intended_; }

  [[noreturn]] void bug(const std::string &what) const;

  const Program &program_;
  const Typed &typed_;
  llvm::Module &mod_;
  llvm::LLVMContext &ctx_;
  llvm::IRBuilder<> builder_{ctx_};

  llvm::Type *i64_ = nullptr;
  llvm::Type *i1_ = nullptr;
  llvm::Type *i8_ = nullptr;
  llvm::Type *i32_ = nullptr;
  llvm::Type *ptr_ = nullptr;
  llvm::Type *voidTy_ = nullptr;
  llvm::StructType *listTy_ = nullptr;
  llvm::StructType *closureTy_ = nullptr;

  std::map<std::string, EnumLayout> enums_;
  /// 用户函数名 → IR 函数(名字已经过 `llvmName`)。
  std::map<std::string, llvm::Function *> fns_;
  /// 顶层 `const` 名 → 全局变量。
  std::map<std::string, llvm::GlobalVariable *> globals_;
  /// 闭包节点地址 → 已经发过的 thunk。同一份源码里的同一个闭包节点只发一次,
  /// 否则模块里会出现两个同名 thunk。
  std::map<const Expr *, llvm::Function *> thunks_;
  std::map<std::string, llvm::Function *> runtimeFns_;
  std::map<std::string, llvm::Type *> slotCache_;
  std::map<std::string, llvm::Constant *> stringPool_;

  /* ---------- 当前函数的状态 ---------- */

  /// 不可写名字的值(形参与捕获值)。读一次就够。
  std::map<std::string, llvm::Value *> scope_;
  /// 可写名字的栈槽。权威值只在这里。
  std::map<std::string, llvm::Value *> slots_;
  std::map<std::string, Ty> slotTy_;
  std::set<std::string> writable_;
  /// 发射期作用域的保存栈。循环体和闭包 thunk 都靠它成套保存/恢复四个 map。
  struct SavedScope {
    std::map<std::string, llvm::Value *> scope;
    std::map<std::string, llvm::Value *> slots;
    std::map<std::string, Ty> slotTy;
    std::set<std::string> writable;
  };
  std::vector<SavedScope> scopeStack_;
  /// Owned Text slots of the current function, one list per open scope (function, loop bodies).
  /// **集合句柄故意不在这里** —— 见 `ownedHandles_`。
  std::vector<std::vector<llvm::AllocaInst *>> owned_;
  /// 同上,装的是 `List` 值的槽。和 `owned_` 分开存是因为释放函数不同(列表要对
  /// `data` 调 `thesis_list_release`,Text 直接对槽值调 `thesis_release`)。
  std::vector<std::vector<llvm::AllocaInst *>> ownedLists_;
  /// 集合句柄槽。句柄会逃逸(`Iter` 包的就是句柄),所以登记时额外 `thesis_collection_retain`,
  /// 槽本身只持有一份 —— 这样从函数返回的句柄仍然有效。
  std::vector<std::vector<llvm::AllocaInst *>> ownedHandles_;
  /// `owned_` index of each enclosing loop body: what break/continue leave behind.
  std::vector<size_t> loopOwned_;
  std::vector<llvm::BasicBlock *> breakStack_;
  std::vector<llvm::BasicBlock *> continueStack_;
  std::vector<std::string> labelStack_;
  size_t labelCounter_ = 0;
  size_t closureCounter_ = 0;
  size_t stringCounter_ = 0;
  const CtorIntended *intended_ = nullptr;
  llvm::AllocaInst *resultSlot_ = nullptr;
  llvm::Type *resultTy_ = nullptr;
  Ty returnType_;
};

/* ==================================================================== */
/* 错误                                                                */
/* ==================================================================== */

void Emitter::bug(const std::string &what) const {
  throw ThesisError("后端 bug:" + what).withFile(program_.file);
}

std::string Emitter::nextLabel(const std::string &base) {
  return base + "." + std::to_string(labelCounter_++);
}

/* ==================================================================== */
/* 类型                                                                */
/* ==================================================================== */

llvm::Type *Emitter::slotType(const std::string &enumName) {
  auto it = slotCache_.find(enumName);
  if (it != slotCache_.end()) return it->second;
  const auto en = enums_.find(enumName);
  if (en == enums_.end()) bug("没有布局的枚举 " + enumName);
  if (en->second.building) throw ThesisError("枚举 " + enumName + " 按值包含了自己，大小算不出来")
      .withCode(DiagCode::RecursiveType).withFile(program_.file)
      .withHint("递归类型需要一层间接，这一层语言还没有（ROADMAP.md 阶段 1）");
  // 「正在构建」这个标记必须随作用域复位。循环体里的 llvmType() 会递归回到
  // 这里,任何一处抛异常(递归枚举、bug()、未知类型)若把 building 留在 true,
  // 后续每一次布局查询都会误报 "recursive enum layout",掩盖真正的诊断。
  struct BuildingGuard {
    bool &flag;
    ~BuildingGuard() { flag = false; }
  } guard{en->second.building};
  en->second.building = true;
  // 同理,indices 先攒在本地表里,全部成功后再写回缓存 —— 否则抛异常会留下
  // 一份填了一半的字段下标。
  std::map<std::string, std::vector<unsigned>> builtIndices;
  // Share only fields at the same position with the exact LLVM type. No byte punning.
  std::vector<llvm::Type *> parts{i64_};
  std::map<std::pair<size_t, llvm::Type *>, unsigned> lanes;
  for (const auto &kv : en->second.fields) {
    auto &indices = builtIndices[kv.first];
    for (size_t i = 0; i < kv.second.size(); ++i) {
      llvm::Type *type = kv.second[i].isUnit() ? i8_ : llvmType(kv.second[i]);
      auto inserted = lanes.emplace(std::make_pair(i, type), static_cast<unsigned>(parts.size()));
      if (inserted.second) parts.push_back(type);
      indices.push_back(inserted.first->second);
    }
  }
  auto *type = llvm::StructType::get(ctx_, parts);
  for (auto &kv : builtIndices) en->second.indices[kv.first] = std::move(kv.second);
  slotCache_[enumName] = type;
  return type;
}

Ty Emitter::resolveTypeRef(const TypeRef &t) {
  std::vector<TypeRef> identities;
  for (const auto &a : t.args) identities.push_back(typeIdentity(program_, a));
  for (const auto &d : program_.decls) {
    if (d.kind == Decl::Enum && d.en.genericOrigin == t.name && !d.en.genericOrigin.empty() &&
        d.en.name == specializationName(d.en.canonicalIdentity.empty() ? t.name : d.en.canonicalIdentity, identities)) return Ty::variant(d.en.name, "");
    if (d.kind == Decl::Enum && d.en.name == t.name && d.en.typeParams.empty()) return Ty::variant(t.name, "");
  }
  if (t.name == "Unit") return Ty(Ty::Unit);
  if (t.name == "Int") return Ty(Ty::Int);
  if (t.name == "Bool") return Ty(Ty::Bool);
  if (t.name == "Text") return Ty(Ty::Text);
  if (t.name == "Path") return Ty(Ty::Path);

  if (t.name == "Option" && t.args.size() == 1) return Ty::option(resolveTypeRef(t.args[0]));
  if (t.name == "Result" && t.args.size() >= 2)
    return Ty::result(resolveTypeRef(t.args[0]), resolveTypeRef(t.args[1]));
  if (t.name == "List" && !t.args.empty()) return Ty::list(resolveTypeRef(t.args[0]));
  const char *collectionNames[] = {"Iterator", "Map", "Set", "Stack", "Queue", "Deque", "LinkedList", "Tree", "Graph"};
  for (const char *name : collectionNames) {
    if (t.name == name) {
      std::vector<Ty> args;
      for (const TypeRef &arg : t.args) args.push_back(resolveTypeRef(arg));
      return Ty::collection(t.name, std::move(args));
    }
  }
  if (t.name == "Fn") {
    std::vector<Ty> params;
    for (const TypeRef &p : t.args) params.push_back(resolveTypeRef(p));
    Ty ret = t.ret.empty() ? Ty(Ty::Unit) : resolveTypeRef(t.ret[0]);
    return Ty::closure(std::move(params), std::move(ret));
  }
  for (const auto &en : enums_) if (en.first == t.name) return Ty::variant(t.name, "");
  return Ty(Ty::Unit);
}

Expr Emitter::makeIdent(const std::string &name, size_t line) {
  Expr e; e.kind = ExprKind::Ident; e.text = name; e.line = line; return e;
}

llvm::Type *Emitter::llvmType(const Ty &t) {
  switch (t.kind) {
    case Ty::Unit:
      return voidTy_;
    case Ty::Int:
      return i64_;
    case Ty::Bool:
      return i1_;
    case Ty::Text:
    case Ty::Path:
      return ptr_;

    case Ty::Variant:
    case Ty::Payload:
      return layoutOf(t.enumName).type;
    case Ty::Result:
      return resultStruct(t);
    case Ty::Option:
      if (t.elementUnknown || !t.element) throw ThesisError("无法推导 None 的 Option 元素类型")
          .withCode(DiagCode::UnknownType).withFile(program_.file);
      return llvm::StructType::get(ctx_, {i8_, t.element->isUnit() ? i8_ : llvmType(*t.element)});
    case Ty::Closure:
      return closureTy_;
    case Ty::List:
      return listTy_;
    case Ty::Collection:
      return ptr_;
  }
  return voidTy_;
}

const EnumLayout &Emitter::layoutOf(const std::string &enumName) {
  auto it = enums_.find(enumName);
  if (it == enums_.end()) bug("没有布局的枚举 " + enumName);
  if (!it->second.type)
    it->second.type = llvm::StructType::get(ctx_, {i64_, slotType(enumName)});
  return it->second;
}

unsigned Emitter::fieldIndex(const Expr &e, const EnumLayout &layout) const {
  if (e.intValue < 0) bug("字段下标为负:" + std::to_string(e.intValue));
  const auto &names = layout.indices;
  auto it = names.find(e.childAt(0).ty.variantName);
  if (it == names.end()) bug("变体没有字段下标表:" + e.childAt(0).ty.variantName);
  const size_t index = static_cast<size_t>(e.intValue);
  if (index >= it->second.size())
    bug("字段下标越界:" + std::to_string(e.intValue) + " / " +
        std::to_string(it->second.size()));
  return it->second[index];
}

llvm::Type *Emitter::resultSlotType(const Ty &branch) {
  // 一支的位置就是它自己的类型;`Unit` 没有运行期表示,占一个字节的位。
  return branch.isUnit() ? i8_ : llvmType(branch);
}

llvm::StructType *Emitter::resultStruct(const Ty &t) {
  // `{ i8 标签, 成功值, 失败值 }`,标签 1 = Ok、0 = Err。两支各有自己带类型的位置:
  // 不共用、不按位重解释,所以负载可以是 Text、列表、带字段的枚举……任何类型。
  // 代价是结构体比「两支挤一个槽」宽一点;换来的是 `Result<List<Session>, DbError>`
  // 这种签名第一次写得出来(ROADMAP.md 阶段 1 第 1 项)。
  if (t.resultPartial || t.ok == nullptr || t.err == nullptr)
    throw ThesisError("只写了 Result 的一支，另一支的类型推不出来")
        .withCode(DiagCode::UnknownType).withFile(program_.file);
  return llvm::StructType::get(ctx_, {i8_, resultSlotType(*t.ok), resultSlotType(*t.err)});
}

llvm::Value *Emitter::coerceSlot(llvm::Value *v, const Ty &from, const Ty &to) {
  // 「声明类型 → 槽」和 `slotValue` 必须严格互逆,否则同一个值在存进去和取出来
  // 之后不是同一个东西。
  llvm::Type *want = llvmType(to);
  if (v->getType() == want) return v;
  if (from.kind == Ty::Variant || from.kind == Ty::Payload) {
    // 枚举 → 槽:带字段的取整个结构体;不带字段的只取编号。
    if (want->isStructTy()) return v;
    return builder_.CreateExtractValue(v, 0, "variant.tag");
  }
  if (from.kind == Ty::Result && to.kind != Ty::Result) {
    if (v->getType()->isStructTy()) return builder_.CreateExtractValue(v, 1, "result.payload");
    return v;
  }
  if (from.kind == Ty::Bool && want == i64_) return builder_.CreateZExt(v, i64_, "bool.wide");
  if (from.kind == Ty::Int && want == i1_) return builder_.CreateICmpNE(
      v, llvm::ConstantInt::get(i64_, 0), "int.bool");
  if (want == ptr_ && v->getType()->isPointerTy()) return v;
  if (want->isStructTy() && v->getType() == want) return v;
  return builder_.CreateBitCast(v, want, "slot.cast");
}

llvm::Value *Emitter::slotValue(llvm::Value *slot, const Ty &from, const Ty &to) {
  llvm::Type *want = llvmType(from);
  if (slot->getType() == want) return slot;
  if (from.kind == Ty::Variant || from.kind == Ty::Payload) {
    // 槽 → 枚举:带字段的整个结构体已经在槽里;不带字段的要补一个零负载。
    const EnumLayout &layout = layoutOf(from.enumName);
    if (slot->getType() == layout.type) return slot;
    llvm::Value *v = llvm::UndefValue::get(layout.type);
    v = builder_.CreateInsertValue(v, slot, 0, "variant.tag");
    v = builder_.CreateInsertValue(v, llvm::Constant::getNullValue(slotType(from.enumName)), 1,
                                   "variant.payload");
    return v;
  }
  if (from.kind == Ty::Bool && slot->getType() == i64_) {
    return builder_.CreateICmpNE(slot, llvm::ConstantInt::get(i64_, 0), "slot.bool");
  }
  if (slot->getType() == ptr_ && want->isPointerTy()) {
    return builder_.CreateBitCast(slot, want, "slot.ptr");
  }
  return builder_.CreateBitCast(slot, want, "slot.cast");
}

/* ==================================================================== */
/* 作用域                                                              */
/* ==================================================================== */

void Emitter::pushScope() {
  // 四个 map 必须成套保存和恢复 —— 少一个就会发出指向另一个函数栈槽的 load。
  // 用显式的保存栈而不是拷贝:`popScope` 里逐个还原。
  scopeStack_.push_back({scope_, slots_, slotTy_, writable_});
}

void Emitter::popScope() {
  SavedScope saved = std::move(scopeStack_.back());
  scopeStack_.pop_back();
  scope_ = std::move(saved.scope);
  slots_ = std::move(saved.slots);
  slotTy_ = std::move(saved.slotTy);
  writable_ = std::move(saved.writable);
}

llvm::AllocaInst *Emitter::createEntryAlloca(llvm::Type *t, const std::string &name) {
  // 所有 alloca 集中在入口块:同一块里的 alloca 和它的 store 之间不该夹别的
  // 地址计算,否则 SROA / mem2reg 要绕一圈才认得出「这条 load 只有那一条 store」。
  llvm::BasicBlock &entry = builder_.GetInsertBlock()->getParent()->getEntryBlock();
  llvm::IRBuilder<> at(&entry, entry.getFirstInsertionPt());
  return at.CreateAlloca(t, nullptr, name);
}

void Emitter::closeTo(llvm::BasicBlock *target) {
  // 以**当前插入块**为准,不是「体块」:体里最后一条如果是嵌套循环,
  // 插入点已经落在那个内层循环的出口块上了。
  llvm::BasicBlock *here = builder_.GetInsertBlock();
  if (here->getTerminatorOrNull() == nullptr) builder_.CreateBr(target);
}

/* ==================================================================== */
/* 运行时与常量                                                        */
/* ==================================================================== */

llvm::Constant *Emitter::stringConstant(const std::string &text) {
  // memory-design.md §3.2/§3.4: `{ refs = -1 (permanent), size, bytes }`, pointer at bytes,
  // so literals look like every other Text to the runtime but are never counted.
  auto it = stringPool_.find(text);
  if (it != stringPool_.end()) return it->second;
  llvm::Constant *bytes = llvm::ConstantDataArray::getString(ctx_, text, true);
  llvm::Constant *c = llvm::ConstantStruct::getAnon(
      {llvm::ConstantInt::getSigned(i64_, -1), llvm::ConstantInt::get(i64_, text.size()), bytes});
  auto *gv = new llvm::GlobalVariable(mod_, c->getType(), true,
                                      llvm::GlobalValue::PrivateLinkage, c, ".str." + std::to_string(stringCounter_++));
  gv->setAlignment(llvm::Align(8));
  llvm::Constant *payload = llvm::ConstantExpr::getInBoundsGetElementPtr(
      c->getType(), gv, llvm::ArrayRef<llvm::Constant *>{
                           llvm::ConstantInt::get(i32_, 0), llvm::ConstantInt::get(i32_, 2),
                           llvm::ConstantInt::get(i32_, 0)});
  stringPool_[text] = payload;
  return payload;
}

bool Emitter::isText(const Ty &t) { return t.kind == Ty::Text || t.kind == Ty::Path; }

llvm::Value *Emitter::ownText(llvm::Value *v, const Ty &ty) {
  // R2: whoever stores a Text owns one reference. Literals are permanent and fresh
  // runtime results already carry refs == 1; everything else is borrowed, so retain.
  if (v == nullptr || !isText(ty) || llvm::isa<llvm::Constant>(v)) return v;
  if (auto *call = llvm::dyn_cast<llvm::CallInst>(v)) {
    if (llvm::Function *f = call->getCalledFunction()) {
      const llvm::StringRef n = f->getName();
      if (n == "thesis_concat" || n == "thesis_path_join" || n == "thesis_path_name" ||
          n == "thesis_env_get" || n == "thesis_collection_read_text" ||
          n == "thesis_text_slice" || n == "thesis_text_from_int") return v;
      // User functions return Text as an owned reference (emitFunction retains before releasing).
      for (const auto &entry : fns_) if (entry.second == f) return v;
    }
  }
  return builder_.CreateCall(mod_.getFunction("thesis_retain"), {v}, "text.own");
}

llvm::Value *Emitter::listElemKind(const Ty &elem) {
  // 运行期只看得到「元素是不是指针」,看不到具体类型 —— 这是枚举出来的三种情况。
  // 嵌套列表归为 2(递归),因为它的元素本身又是一个 `{len,data}` 结构体,
  // 而结构体里的 `data` 才是要递归释放的那个指针。
  if (elem.kind == Ty::Text || elem.kind == Ty::Path) return llvm::ConstantInt::get(i64_, 1);
  if (elem.kind == Ty::List) return llvm::ConstantInt::get(i64_, 2);
  return llvm::ConstantInt::get(i64_, 0);
}

llvm::Value *Emitter::ownList(llvm::Value *v, const Ty &ty) {
  // R2: 把一个 `List` 值交给活得更久的槽。计数挂在 `data` 上,
  // 所以拆出来 retain 再装回去 —— 新建的缓冲区(`list_new` / `list_append`)
  // 已经带着 refs == 1,不在这条路径上,所以不需要再判断是不是新鲜值。
  if (v == nullptr || ty.kind != Ty::List) return v;
  llvm::Value *data = builder_.CreateExtractValue(v, 1, "list.own.data");
  llvm::Value *kept = builder_.CreateCall(mod_.getFunction("thesis_list_retain"), {data});
  return builder_.CreateInsertValue(v, kept, 1);
}

void Emitter::releaseList(llvm::Value *v, const Ty &ty) {
  // R3: 和 `ownList` 严格成对的减一。null 缓冲区由运行期跳过。
  if (v == nullptr || ty.kind != Ty::List) return;
  llvm::Value *data = builder_.CreateExtractValue(v, 1, "list.drop.data");
  builder_.CreateCall(mod_.getFunction("thesis_list_release"), {data});
}

void Emitter::ownListSlot(llvm::AllocaInst *slot) {
  if (ownedLists_.empty()) return;  // test driver: never released
  // 和 `ownSlot` 一样先置空:在 `let` 真正赋值前就退出的路径读到的必须是
  // 「空列表」而不是未初始化栈 —— 运行期把 null `data` 当作无操作。
  llvm::IRBuilder<> at(slot->getParent(), std::next(slot->getIterator()));
  at.CreateStore(llvm::Constant::getNullValue(listTy_), slot);
  ownedLists_.back().push_back(slot);
}

void Emitter::ownHandleSlot(llvm::AllocaInst *slot) {
  if (ownedHandles_.empty()) return;  // test driver: never released
  // 句柄没有「永久」哨兵值,所以这里**不能**置空初始值 —— null 句柄是合法的
  // 「还没赋值」,而运行期把 null 当成功释放。两者都能容忍提前退出。
  llvm::IRBuilder<> at(slot->getParent(), std::next(slot->getIterator()));
  at.CreateStore(llvm::Constant::getNullValue(ptr_), slot);
  ownedHandles_.back().push_back(slot);
}

llvm::Value *Emitter::ownValue(llvm::Value *v, const Ty &ty) {
  if (ty.kind == Ty::List) return ownList(v, ty);
  if (ty.kind == Ty::Collection) {
    // `Iterator<T>` 也是 `Ty::Collection`,但它的运行期表示**不是** registry 里的
    // 句柄,而是 `emitIterator` 自己 malloc 的 `{count, buffer, cursor}` 状态。
    // 两者类型系统里长得一样,必须靠 `enumName` 分开 —— 否则
    // `thesis_collection_retain` 收到一个不在表里的指针,直接
    // 「invalid collection handle」并 abort。
    if (ty.enumName == "Iterator") return v;
    if (v == nullptr || llvm::isa<llvm::Constant>(v)) return v;
    // R1/R2 的分界线,和 `ownText` 里那条「新鲜调用」的判断同一个道理:
    // `*_new` / `*_empty` 刚造出来的句柄已经带着 refs == 1,槽直接接管那一份就够了;
    // 再 retain 一次就永远降不到零(每轮循环白增一个计数)。
    if (auto *call = llvm::dyn_cast<llvm::CallInst>(v)) {
      if (llvm::Function *f = call->getCalledFunction()) {
        const llvm::StringRef n = f->getName();
        if (n == "thesis_collection_new") return v;
        // 用户函数返回的句柄也是拥有引用(emitFunction 在返回前统一 retain)。
        for (const auto &entry : fns_) if (entry.second == f) return v;
      }
    }
    return builder_.CreateCall(mod_.getFunction("thesis_collection_retain"), {v}, "coll.own");
  }
  return ownText(v, ty);
}

void Emitter::ownSlot(llvm::AllocaInst *slot) {
  // Null in the entry block: an exit reached before this `let` runs releases null, a no-op.
  if (owned_.empty()) return;  // outside a user function body (test driver): never released
  llvm::IRBuilder<> at(slot->getParent(), std::next(slot->getIterator()));
  at.CreateStore(llvm::Constant::getNullValue(ptr_), slot);
  owned_.back().push_back(slot);
}

void Emitter::releaseScopes(size_t from) {
  // Null after release so a later exit on another path (next iteration, break) can't free twice.
  for (size_t i = owned_.size(); i-- > from;) {
    for (llvm::AllocaInst *slot : owned_[i]) {
      builder_.CreateCall(mod_.getFunction("thesis_release"),
                          {builder_.CreateLoad(ptr_, slot, slot->getName() + ".drop")});
      builder_.CreateStore(llvm::Constant::getNullValue(ptr_), slot);
    }
  }
  // 列表槽:取出整个 `{len,data}` 结构体,只对 `data` 减一。
  // 这必须发生在 Text 之后 —— 如果元素里装着本函数的 Text 临时值,
  // 先放列表会把那些元素连同引用一起降掉,再放 Text 就是双重释放。
  for (size_t i = ownedLists_.size(); i-- > from;) {
    for (llvm::AllocaInst *slot : ownedLists_[i]) {
      releaseList(builder_.CreateLoad(listTy_, slot, slot->getName() + ".drop"), Ty::emptyList());
      builder_.CreateStore(llvm::Constant::getNullValue(listTy_), slot);
    }
  }
  // 句柄槽:登记时 retain 过一份,这里成对 release。
  // 句柄会逃逸(`Iter`),所以只要还有别的持有者就不会归零 —— 这正是引用计数
  // 相对「作用域释放」的全部差别。
  for (size_t i = ownedHandles_.size(); i-- > from;) {
    for (llvm::AllocaInst *slot : ownedHandles_[i]) {
      builder_.CreateCall(mod_.getFunction("thesis_collection_release"),
                          {builder_.CreateLoad(ptr_, slot, slot->getName() + ".drop")});
      builder_.CreateStore(llvm::Constant::getNullValue(ptr_), slot);
    }
  }
}

llvm::Function *Emitter::runtimeFn(const std::string &name, llvm::FunctionType *type) {
  llvm::Function *f = mod_.getFunction(name);
  if (f != nullptr) return f;
  f = llvm::Function::Create(type, llvm::GlobalValue::ExternalLinkage, name, mod_);
  runtimeFns_[name] = f;
  return f;
}

void Emitter::emitRuntime() {
  // 运行时只有两个用途:拼文本和打印。两者都是纯 C ABI,所以在 IR 里只是声明。
  //
  // `thesis_concat(ptr, ptr) -> ptr`:`Text` 的 `+` 和插值都用它。
  // 字符串每次 malloc 一块新的、memcpy 两份再返回 —— 没有原地追加,也没有回收。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false);
    runtimeFn("thesis_concat", ft);
    runtimeFn("thesis_retain", llvm::FunctionType::get(ptr_, {ptr_}, false));
    runtimeFn("thesis_release", llvm::FunctionType::get(voidTy_, {ptr_}, false));
  }
  // Path and environment APIs use the same stable C ABI as collections.
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false);
    runtimeFn("thesis_env_get", ft);
    runtimeFn("thesis_path_join", ft);
    llvm::FunctionType *one = llvm::FunctionType::get(ptr_, {ptr_}, false);
    runtimeFn("thesis_path_name", one);
  }
  // Text 操作。参数与返回全是 ptr / i64,所以签名和上面的 path_* 同一族。
  {
    // text_len(ptr) -> i64
    runtimeFn("thesis_text_len", llvm::FunctionType::get(i64_, {ptr_}, false));
    // text_slice(ptr, i64, i64) -> ptr   —— 越界夹紧,总是返回新的 Text
    runtimeFn("thesis_text_slice", llvm::FunctionType::get(ptr_, {ptr_, i64_, i64_}, false));
    // text_contains(ptr, ptr) -> i1
    runtimeFn("thesis_text_contains", llvm::FunctionType::get(i1_, {ptr_, ptr_}, false));
    // text_from_int(i64) -> ptr
    runtimeFn("thesis_text_from_int", llvm::FunctionType::get(ptr_, {i64_}, false));
    // text_to_int(ptr, i64) -> i64   —— 解析失败给 fallback
    runtimeFn("thesis_text_int", llvm::FunctionType::get(i64_, {ptr_, i64_}, false));
  }
  // `printf`:打印走 C 的,不自己发 syscall。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(i32_, {ptr_}, true);
    runtimeFn("printf", ft);
  }
  // 列表缓冲区:`thesis_list_new(count, elementSize, elemKind) -> ptr`。
  //
  // 换了名字(原来是 `thesis_list_allocate`):它现在在缓冲区前面放一个
  // `refs | count | elemKind` 头,和 `thesis_retain` / `thesis_release` 同一套计数。
  // `data` 字段仍然指向 payload,所以所有 GEP / load 一个字都不用改。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {i64_, i64_, i64_}, false);
    runtimeFn("thesis_list_new", ft);
  }
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {ptr_}, false);
    runtimeFn("thesis_list_retain", ft);
    // 闭包环境在堆上:闭包值会被返回、被存进别处,环境必须活得比造它的栈帧久。
    runtimeFn("thesis_env_new", llvm::FunctionType::get(ptr_, {i64_}, false));
  }
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(voidTy_, {ptr_}, false);
    runtimeFn("thesis_list_release", ft);
  }
  // 集合:句柄 + 三组读写 + 一次查询 + 一次大小。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {i64_, i64_, i64_}, false);
    runtimeFn("thesis_collection_new", ft);
  }
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(i64_, {ptr_}, false);
    runtimeFn("thesis_collection_size", ft);
  }
  {
    llvm::FunctionType *ft =
        llvm::FunctionType::get(voidTy_, {ptr_, i64_, i64_, ptr_, i64_, ptr_}, false);
    runtimeFn("thesis_collection_write", ft);
  }
  {
    llvm::FunctionType *ft =
        llvm::FunctionType::get(i64_, {ptr_, i64_, i64_, ptr_, i64_}, false);
    runtimeFn("thesis_collection_read_int", ft);
  }
  {
    llvm::FunctionType *ft =
        llvm::FunctionType::get(ptr_, {ptr_, i64_, i64_, ptr_, ptr_}, false);
    runtimeFn("thesis_collection_read_text", ft);
  }
  {
    llvm::FunctionType *ft =
        llvm::FunctionType::get(i64_, {ptr_, i64_, i64_, ptr_, i64_, ptr_}, false);
    runtimeFn("thesis_collection_query", ft);
  }
  // 句柄的引用计数。和 `thesis_retain` 一样返回裸参数:
  // 发射器要把「加过计数的那份」直接 `insertvalue` 回结构体。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {ptr_}, false);
    runtimeFn("thesis_collection_retain", ft);
  }
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(voidTy_, {ptr_}, false);
    runtimeFn("thesis_collection_release", ft);
  }
  // 句柄表的安全释放(memory-design.md §3.6 第 1 步):先从 `registry` 摘掉,
  // 再销毁对象。重复释放 / 用到已释放的句柄都落进 `get()` 的检查。
  //
  // **这里故意不声明、不调用它。** 曾经发过「`let` 离开作用域就释放」,
  // 131 个 phase3 case 里 7 个、45 个 iterator case 里 16 个立刻在
  // `filter` / `Iter` 路径上炸 `invalid collection handle` —— 集合句柄**会逃逸**:
  // `Iter` 外面包的就是一个句柄,它能作为返回值交给调用者、在另一个函数的
  // `while` 里被读,而那时创建它的 `let` 已经出作用域了。`let b = a` 也是
  // 同一份句柄的两个名字。句柄需要的不是「作用域退出就释放」,是引用计数
  // (和 `Text` 同一套 R1/R2/R3 的 retain/release)。
  //
  // 所以在引用计数到位之前,`map_new` / `set_new` / `stack_new` 活到进程退出。
  // 这是 memory-design.md §3.6 第 3–5 步的欠账(docs/collections.md 已写明),
  // 不是漏发。
}

void Emitter::collectEnums() {
  for (const Decl &d : program_.decls)
    if (d.kind == Decl::Enum && d.en.typeParams.empty()) enums_[d.en.name] = EnumLayout{};
  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::Enum || !d.en.typeParams.empty()) continue;
    EnumLayout layout;
    for (const VariantDecl &v : d.en.variants) {
      std::vector<Ty> fields;
      for (const Param &p : v.params) fields.push_back(resolveTypeRef(p.ty));
      layout.fields[v.name] = fields;
    }
    // 编号来自推断层,保证「check 之外的命令(比如 test 拼期望值)」用同一套。
    for (const VariantDecl &v : d.en.variants) {
      std::optional<long long> tag = typed_.variants.indexOf(d.en.name, v.name);
      if (!tag.has_value()) bug("变体没有编号:" + d.en.name + "." + v.name);
      layout.tags[v.name] = *tag;
    }
    enums_[d.en.name] = layout;
  }
  // 布局要在所有枚举都登记之后才算 —— 负载槽可能引用另一个枚举。
  for (auto &kv : enums_) layoutOf(kv.first);
}

size_t Emitter::functionIndex(const std::string &name) const {
  for (size_t i = 0; i < program_.decls.size(); ++i) {
    const Decl &d = program_.decls[i];
    if (d.kind == Decl::Fn && d.fn.name == name) return i;
  }
  return program_.decls.size();
}

void Emitter::collectFunctions() {
  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::Fn || !d.fn.typeParams.empty()) continue;
    std::vector<llvm::Type *> params;
    const size_t declIndex = functionIndex(d.fn.name);
    for (const auto &p : typed_.fnParams.at(declIndex)) params.push_back(llvmType(p));
    // 返回 Unit 的函数返回 void —— Unit 不进调用约定。
    const size_t index = functionIndex(d.fn.name);
    const Ty ret = typed_.fnRet.count(index) ? typed_.fnRet.at(index) : Ty(Ty::Unit);
    llvm::Type *rt = ret.isUnit() ? voidTy_ : llvmType(ret);
    llvm::FunctionType *ft = llvm::FunctionType::get(rt, params, false);
    // 用户函数一律 internal:一个 .ths 是一个翻译单元,模块里唯一的外部符号
    // 是 C 的 main。链接性就是过程间优化:internal 之后优化器才敢内联、
    // 才敢把没人调的函数删掉。
    llvm::Function *f = llvm::Function::Create(ft, llvm::GlobalValue::InternalLinkage,
                                               llvmName(d.fn.name), mod_);
    fns_[d.fn.name] = f;
  }
}

/* ==================================================================== */
/* 表达式                                                              */
/* ==================================================================== */

llvm::Value *Emitter::emitExpr(const Expr &e) {
  if (e.ty.kind == Ty::Option && (e.resultTag == 2 || e.resultTag == -2)) {
    llvm::Value *value = llvm::Constant::getNullValue(llvmType(e.ty));
    if (e.resultTag == 2) {
      llvm::Value *payload = ownValue(emitExpr(e.argAt(0)), *e.ty.element);
      value = builder_.CreateInsertValue(value, llvm::ConstantInt::get(i8_, 1), 0);
      if (!e.ty.element->isUnit()) value = builder_.CreateInsertValue(value, payload, 1);
    }
    return value;
  }
  switch (e.kind) {
    case ExprKind::Int:
      return llvm::ConstantInt::get(i64_, static_cast<uint64_t>(e.intValue), true);
    case ExprKind::Text:
      return stringConstant(e.text);
    case ExprKind::Bool:
      return llvm::ConstantInt::get(i1_, e.boolValue ? 1 : 0);
    case ExprKind::Unit:
      return nullptr;
    case ExprKind::List:
      return emitList(e);
    case ExprKind::Ident:
      return emitIdentValue(e);
    case ExprKind::Unary:
      return emitUnary(e);
    case ExprKind::Binary:
      return emitBinary(e);
    case ExprKind::Call:
      return emitCall(e);
    case ExprKind::Field:
      return emitField(e);
    case ExprKind::Closure:
      return emitClosure(e);
    case ExprKind::Assign:
      emitAssign(e);
      return nullptr;
    case ExprKind::Template:
      return emitTemplate(e);
    case ExprKind::Proj:
      return emitProj(e);
    case ExprKind::When:
      return emitWhen(e);
    case ExprKind::Match:
      return emitMatch(e);
    case ExprKind::While:
    case ExprKind::For:
      emitLoop(e);
      return nullptr;
    case ExprKind::Break:
    case ExprKind::Continue:
      emitStmt(e);
      return nullptr;
    case ExprKind::Block:
      emitBlock(e);
      return nullptr;
    case ExprKind::Bind:
      emitBind(e);
      return nullptr;
  }
  bug("没有处理的表达式种类");
}

llvm::Value *Emitter::emitIdentValue(const Expr &e) {
  // 可写名字的权威值只在栈槽里:每条引用都发一条新的 load。
  // `scope_` 里那条是声明时拍下的快照,赋完值还指着旧值 —— 这就是「可赋值」
  // 引进之后最容易写错的一处。
  auto slot = slots_.find(e.text);
  if (slot != slots_.end()) {
    const Ty ty = slotTy_.count(e.text) ? slotTy_[e.text] : e.ty;
    if (llvmType(ty) == voidTy_) return nullptr;
    return builder_.CreateLoad(llvmType(ty), slot->second, e.text);
  }
  auto it = scope_.find(e.text);
  if (it != scope_.end()) return it->second;
  auto g = globals_.find(e.text);
  if (g != globals_.end()) {
    return builder_.CreateLoad(g->second->getValueType(), g->second, e.text);
  }
  bug("没有定义的值 " + e.text);
}

llvm::Value *Emitter::emitBinary(const Expr &e) {
  const std::string &op = e.text;
  // `and` / `or` 用两块 + phi 做真正的短路:右边只在需要时求值。
  if (op == "and" || op == "or") {
    llvm::Value *lhs = emitExpr(e.childAt(0));
    llvm::BasicBlock *here = builder_.GetInsertBlock();
    llvm::Function *fn = here->getParent();
    llvm::BasicBlock *rhs = llvm::BasicBlock::Create(ctx_, nextLabel(op + ".rhs"), fn);
    llvm::BasicBlock *join = llvm::BasicBlock::Create(ctx_, nextLabel(op + ".join"), fn);
    if (op == "and") {
      builder_.CreateCondBr(lhs, rhs, join);
    } else {
      builder_.CreateCondBr(lhs, join, rhs);
    }
    builder_.SetInsertPoint(rhs);
    llvm::Value *right = emitExpr(e.childAt(1));
    llvm::BasicBlock *rhsEnd = builder_.GetInsertBlock();
    builder_.CreateBr(join);
    builder_.SetInsertPoint(join);
    llvm::PHINode *phi = builder_.CreatePHI(i1_, 2, op);
    phi->addIncoming(lhs, here);
    phi->addIncoming(right, rhsEnd);
    return phi;
  }

  const Ty lt = e.childAt(0).ty;
  llvm::Value *l = emitExpr(e.childAt(0));
  llvm::Value *r = emitExpr(e.childAt(1));
  if (op == "+" && lt.kind == Ty::Text) {
    llvm::Function *concat = mod_.getFunction("thesis_concat");
    if (concat == nullptr) bug("运行时还没有发 thesis_concat");
    return builder_.CreateCall(concat, {l, r}, "concat");
  }
  // 枚举比较只比编号:字段不参与比较(看签名只知道它是哪个枚举,不知道哪一支)。
  auto asInt = [&](llvm::Value *v, const Ty &t) -> llvm::Value * {
    if (v == nullptr) return nullptr;
    if (t.kind == Ty::Variant || t.kind == Ty::Payload) {
      return builder_.CreateExtractValue(v, 0, "tag");
    }
    if (t.kind == Ty::Bool && v->getType() != i64_) {
      return builder_.CreateZExt(v, i64_, "bool.wide");
    }
    return v;
  };

  if (op == "==" || op == "!=") {
    bool eq = op == "==";
    if (lt.kind == Ty::Text) {
      // 文本按内容比较,不按地址:两个相同内容要相等的字符串可能在不同地址上。
      llvm::Function *streq = runtimeFn("thesis_text_equal",
                                        llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
      llvm::Value *same = builder_.CreateCall(streq, {l, r}, "text.eq");
      llvm::Value *asBool = builder_.CreateICmpNE(same, llvm::ConstantInt::get(i64_, 0), "text.eqb");
      return eq ? asBool
                : builder_.CreateNot(asBool, "text.ne");
    }
    llvm::Value *li = asInt(l, lt);
    llvm::Value *ri = asInt(r, e.childAt(1).ty);
    if (li->getType() != ri->getType()) {
      if (li->getType() == i1_) ri = builder_.CreateICmpNE(ri, llvm::ConstantInt::get(i64_, 0));
      else if (ri->getType() == i1_) li = builder_.CreateICmpNE(li, llvm::ConstantInt::get(i64_, 0));
    }
    llvm::CmpInst::Predicate p = eq ? llvm::CmpInst::ICMP_EQ : llvm::CmpInst::ICMP_NE;
    return builder_.CreateICmp(p, li, ri, eq ? "eq" : "ne");
  }
  if (op == "<" || op == "<=" || op == ">" || op == ">=") {
    if (lt.kind == Ty::Text) {
      llvm::Function *cmp = runtimeFn("thesis_text_compare",
                                      llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
      llvm::Value *c = builder_.CreateCall(cmp, {l, r}, "text.cmp");
      llvm::Value *zero = llvm::ConstantInt::get(i64_, 0);
      llvm::CmpInst::Predicate p = op == "<"   ? llvm::CmpInst::ICMP_SLT
                                   : op == "<=" ? llvm::CmpInst::ICMP_SLE
                                   : op == ">"  ? llvm::CmpInst::ICMP_SGT
                                                : llvm::CmpInst::ICMP_SGE;
      return builder_.CreateICmp(p, c, zero, "text.rel");
    }
    llvm::CmpInst::Predicate p = op == "<"   ? llvm::CmpInst::ICMP_SLT
                                 : op == "<=" ? llvm::CmpInst::ICMP_SLE
                                 : op == ">"  ? llvm::CmpInst::ICMP_SGT
                                              : llvm::CmpInst::ICMP_SGE;
    return builder_.CreateICmp(p, l, r, op);
  }
  // 算术:Int 溢出是 wrapping —— 没有 nsw,溢出静默回绕,和「错误是值」
  // 那条语言立场一致(溢出不是错误)。
  if (op == "+") return builder_.CreateAdd(l, r, "add");
  if (op == "-") return builder_.CreateSub(l, r, "sub");
  if (op == "*") return builder_.CreateMul(l, r, "mul");
  if (op == "/" || op == "%") {
    // ponytail: zero is a fatal trap, not an implicit Result; a checked division
    // API needs a named error type and explicit caller handling first.
    llvm::Function *fn = builder_.GetInsertBlock()->getParent();
    auto *failed = llvm::BasicBlock::Create(ctx_, "div.zero", fn);
    auto *ok = llvm::BasicBlock::Create(ctx_, "div.ok", fn);
    builder_.CreateCondBr(builder_.CreateICmpEQ(r, llvm::ConstantInt::get(i64_, 0)), failed, ok);
    builder_.SetInsertPoint(failed);
    builder_.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(&mod_, llvm::Intrinsic::trap));
    builder_.CreateUnreachable();
    builder_.SetInsertPoint(ok);
    // LLVM sdiv AND srem are undefined for MIN / -1. Use MIN / 1 instead:
    // quotient wraps to MIN and remainder is zero, without executing unsafe IR.
    llvm::Value *overflow = builder_.CreateAnd(
        builder_.CreateICmpEQ(l, llvm::ConstantInt::get(ctx_, llvm::APInt::getSignedMinValue(64))),
        builder_.CreateICmpEQ(r, llvm::ConstantInt::getSigned(i64_, -1)), "div.overflow");
    llvm::Value *divisor = builder_.CreateSelect(overflow, llvm::ConstantInt::get(i64_, 1), r, "div.safe");
    return op == "/" ? builder_.CreateSDiv(l, divisor, "div") : builder_.CreateSRem(l, divisor, "rem");
  }
  bug("没有处理的二元运算符 " + op);
}

llvm::Value *Emitter::emitUnary(const Expr &e) {
  llvm::Value *v = emitExpr(e.childAt(0));
  // 不加 nsw:`Int` 的溢出语义是 wrapping(见上面二元算术的注释)。
  // `nsw` 会把溢出变成 poison/UB,`-INT64_MIN` 在 -O2 下可能被折叠成任意值。
  if (e.text == "-") return builder_.CreateNeg(v, "neg");
  if (e.text == "not") return builder_.CreateNot(v, "not");
  bug("没有处理的一元运算符 " + e.text);
}

llvm::Value *Emitter::emitField(const Expr &e) {
  // `E.V` 是个常量:编号加零负载。字段由 `E.V(args)` 那条路径填。
  const Expr &target = e.childAt(0);
  if (target.kind != ExprKind::Ident) bug("枚举变体路径的左边不是类型名");
  const EnumLayout &layout = layoutOf(target.text);
  auto tag = layout.tags.find(e.text);
  if (tag == layout.tags.end()) bug("没有编号的变体 " + target.text + "." + e.text);
  llvm::Value *v = llvm::UndefValue::get(layout.type);
  v = builder_.CreateInsertValue(v, llvm::ConstantInt::get(i64_, tag->second), 0, "variant");
  v = builder_.CreateInsertValue(v, llvm::Constant::getNullValue(slotType(target.text)), 1,
                                 "variant");
  return v;
}

llvm::Value *Emitter::emitProj(const Expr &e) {
  // `x.f`:推断层把字段下标写在 `intValue` 上,这里直接用,不再查名字表。
  llvm::Value *base = emitExpr(e.childAt(0));
  const EnumLayout &layout = layoutOf(e.childAt(0).ty.enumName);
  llvm::Value *payload = builder_.CreateExtractValue(base, 1, "payload");
  // 负载是同构结构体 `{ i64, fields... }`;字段从下标 1 开始。
  return builder_.CreateExtractValue(payload, fieldIndex(e, layout), e.text);
}

llvm::Value *Emitter::emitList(const Expr &e) {
  const Ty ty = e.hasTy ? e.ty : Ty::emptyList();
  const Ty elem = (ty.element != nullptr && !ty.elementUnknown) ? *ty.element : Ty(Ty::Int);
  llvm::Type *elemTy = llvmType(elem);
  const size_t n = e.children.size();
  llvm::Value *count = llvm::ConstantInt::get(i64_, n);
  llvm::Value *buffer = llvm::Constant::getNullValue(ptr_);
  if (n > 0) {
    llvm::Function *alloc = mod_.getFunction("thesis_list_new");
    if (alloc == nullptr) bug("运行时还没有发 thesis_list_new");
    llvm::Constant *elemSize = llvm::ConstantExpr::getSizeOf(elemTy);
    buffer = builder_.CreateCall(alloc, {count, elemSize, listElemKind(elem)}, "list.buf");
    // `[a, b, c]` 发一次 malloc,再逐元素 store。
    // 每个元素在存进去之前 own 一次(R2):缓冲区活得比求值临时值久。
    llvm::Value *ptr = buffer;
    for (size_t i = 0; i < n; ++i) {
      llvm::Value *raw = emitExpr(e.childAt(i));
      llvm::Value *item = ownValue(raw, elem);
      llvm::Value *at = builder_.CreateGEP(
          elemTy, ptr, llvm::ConstantInt::get(i64_, i), "list.at");
      builder_.CreateStore(item, at);
    }
  }
  llvm::Value *out = llvm::UndefValue::get(listTy_);
  out = builder_.CreateInsertValue(out, count, 0, "list.len");
  out = builder_.CreateInsertValue(out, buffer, 1, "list.data");
  return out;
}

llvm::Value *Emitter::emitTemplate(const Expr &e) {
  // 按 TemplatePart 的原始顺序拼接:文本段和表达式段不能分开两趟处理。
  llvm::Value *acc = nullptr;
  size_t exprIdx = 0;
  for (const TemplatePart &part : e.parts) {
    llvm::Value *piece = part.isExpr ? emitExpr(e.childAt(exprIdx++))
                                     : stringConstant(part.text);
    acc = acc == nullptr ? piece
                         : builder_.CreateCall(mod_.getFunction("thesis_concat"),
                                               {acc, piece}, "concat");
  }
  return acc == nullptr ? stringConstant("") : acc;
}

llvm::Value *Emitter::emitWhen(const Expr &e) {
  const Ty ty = e.hasTy ? e.ty : Ty(Ty::Unit);
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("when.end"), fn);
  struct Incoming { llvm::Value *value; llvm::BasicBlock *block; Ty type; };
  std::vector<Incoming> incoming;
  llvm::BasicBlock *current = builder_.GetInsertBlock();

  for (size_t i = 0; i < e.whenArms.size(); ++i) {
    const Expr::WhenArm &arm = e.whenArms[i];
    llvm::BasicBlock *hit = llvm::BasicBlock::Create(ctx_, nextLabel("when.hit"), fn);
    if (arm.isOtherwise) {
      if (current->getTerminatorOrNull() == nullptr) {
        builder_.SetInsertPoint(current);
        builder_.CreateBr(hit);
      }
      builder_.SetInsertPoint(hit);
      llvm::Value *value = emitExpr(e.childAt(2 * i + 1));
      llvm::BasicBlock *valueEnd = builder_.GetInsertBlock();
      if (valueEnd->getTerminatorOrNull() == nullptr) {
        if (!ty.isUnit() && value != nullptr) incoming.push_back({coerceSlot(value, e.childAt(2*i+1).ty, ty), valueEnd, ty});
        builder_.CreateBr(end);
      }
      current = end;
      break;
    }

    llvm::BasicBlock *next = llvm::BasicBlock::Create(ctx_, nextLabel("when.next"), fn);
    builder_.SetInsertPoint(current);
    llvm::Value *condition = emitExpr(e.childAt(2 * i));
    llvm::BasicBlock *conditionEnd = builder_.GetInsertBlock();
    if (conditionEnd->getTerminatorOrNull() == nullptr)
      builder_.CreateCondBr(condition, hit, next);
    builder_.SetInsertPoint(hit);
    llvm::Value *value = emitExpr(e.childAt(2 * i + 1));
    llvm::BasicBlock *valueEnd = builder_.GetInsertBlock();
    if (valueEnd->getTerminatorOrNull() == nullptr) {
      if (!ty.isUnit() && value != nullptr) incoming.push_back({coerceSlot(value, e.childAt(2*i+1).ty, ty), valueEnd, ty});
      builder_.CreateBr(end);
    }
    current = next;
  }

  // Type checking guarantees an otherwise arm. Keep malformed ASTs verifiable too.
  if (current != end && current->getTerminatorOrNull() == nullptr) builder_.SetInsertPoint(current), builder_.CreateBr(end);
  builder_.SetInsertPoint(end);
  if (ty.isUnit()) return nullptr;
  llvm::PHINode *phi = builder_.CreatePHI(llvmType(ty), incoming.size(), "when");
  for (const auto &entry : incoming)
    phi->addIncoming(entry.value, entry.block);
  return phi;
}

llvm::Value *Emitter::emitMatch(const Expr &e) {
  // `match` 拆开带字段的变体:按 tag 走 switch,每支把字段绑到名字上,
  // 最后 phi 归一 —— 和 `when` 是同一套形状,只是条件换成编号。
  const Ty subjTy = e.childAt(0).ty;
  const bool option = subjTy.kind == Ty::Option;
  // `Result` 的布局是 `{ i8 tag, 值槽 }`,tag 1 = Ok、0 = Err(见 emitCtor)。
  // 和 Option 一样没有 EnumLayout,所以分支编号和字段类型在这里直接给。
  const bool isResult = subjTy.kind == Ty::Result;
  const bool builtin = option || isResult;
  const EnumLayout *layout = builtin ? nullptr : &layoutOf(subjTy.enumName);
  llvm::Value *subject = emitExpr(e.childAt(0));
  llvm::Value *tag = builder_.CreateExtractValue(subject, 0, "tag");
  // 带字段的值要能读字段,所以放一份到栈槽里,再按字段下标取。
  llvm::AllocaInst *subjSlot = createEntryAlloca(llvmType(subjTy), "match.subject");
  builder_.CreateStore(subject, subjSlot);

  const Ty ty = e.hasTy ? e.ty : Ty(Ty::Unit);
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("match.end"), fn);
  std::vector<std::pair<llvm::BasicBlock *, int>> cases;
  llvm::BasicBlock *otherwise = nullptr;
  std::vector<llvm::BasicBlock *> arms;
  for (size_t i = 0; i < e.matchArms.size(); ++i) {
    const MatchArm &arm = e.matchArms[i];
    llvm::BasicBlock *bb = llvm::BasicBlock::Create(ctx_, nextLabel("match.arm"), fn);
    arms.push_back(bb);
    if (arm.isOtherwise) {
      otherwise = bb;
    } else {
      const int tagValue = option ? (arm.variant == "Some" ? 1 : 0)
          : isResult ? (arm.variant == "Ok" ? 1 : 0)
          : static_cast<int>(layout->tags.at(arm.variant));
      cases.push_back({bb, tagValue});
    }
  }
  llvm::BasicBlock *miss = otherwise != nullptr
                              ? otherwise
                              : llvm::BasicBlock::Create(ctx_, nextLabel("match.miss"), fn);
  llvm::SwitchInst *sw = builder_.CreateSwitch(tag, miss, cases.size());
  for (const auto &c : cases) sw->addCase(llvm::cast<llvm::ConstantInt>(llvm::ConstantInt::get(builtin ? i8_ : i64_, c.second)), c.first);
  if (otherwise == nullptr) {
    builder_.SetInsertPoint(miss);
    builder_.CreateUnreachable();
  }

  llvm::PHINode *phi = ty.isUnit() ? nullptr : llvm::PHINode::Create(llvmType(ty), 0, "match");
  if (phi != nullptr) phi->insertInto(end, end->end());
  for (size_t i = 0; i < e.matchArms.size(); ++i) {
    const MatchArm &arm = e.matchArms[i];
    builder_.SetInsertPoint(arms[i]);
    if (!arm.isOtherwise) {
      // 先把要用的字段读出来,再绑定名字 —— 体里那些名字是值,不是栈槽。
      const std::vector<Ty> fields = option ? (arm.variant == "Some" ? std::vector<Ty>{*subjTy.element} : std::vector<Ty>{})
          : isResult ? std::vector<Ty>{arm.variant == "Ok" ? *subjTy.ok : *subjTy.err}
          : layout->fields.at(arm.variant);
      llvm::Value *payload = builder_.CreateLoad(llvmType(subjTy), subjSlot, "match.v");
      llvm::Value *pl = builder_.CreateExtractValue(payload, 1, "match.payload");
      for (size_t f = 0; f < arm.binders.size() && f < fields.size(); ++f) {
        if (arm.binders[f] == "_") continue;
        // Result 的两支各有自己的位置:Ok 在下标 1,Err 在下标 2,取出来就是那一支的类型。
        llvm::Value *fv = option ? pl
            : isResult ? builder_.CreateExtractValue(payload, arm.variant == "Ok" ? 1 : 2, "result.field")
            : builder_.CreateExtractValue(pl, layout->indices.at(arm.variant).at(f), "field");
        if (fields[f].isUnit()) continue;
        llvm::Value *slot = createEntryAlloca(llvmType(fields[f]), arm.binders[f]);
        builder_.CreateStore(fv, slot);
        slots_[arm.binders[f]] = slot;
        slotTy_[arm.binders[f]] = fields[f];
      }
    }
    llvm::Value *v = emitExpr(e.childAt(1 + i));
    llvm::BasicBlock *armEnd = builder_.GetInsertBlock();
    if (armEnd->getTerminatorOrNull() == nullptr) {
      if (phi != nullptr && v != nullptr) phi->addIncoming(coerceSlot(v, e.childAt(1+i).ty, ty), armEnd);
      builder_.CreateBr(end);
    }
  }
  builder_.SetInsertPoint(end);
  return phi;
}

llvm::Value *Emitter::emitClosure(const Expr &e) {
  // 发一个闭包走三步,顺序不能换:
  //   1. 在当前块里 alloca 环境结构体,逐个 store 捕获值;
  //   2. 发 thunk —— 它是另一个函数,会把插入点搬走;
  //   3. 填充 `{ fn, env }` 两个字段。
  // 两条 insertvalue 必须在 thunk 之后成对处理,否则第二条会落进 thunk 的终结块。
  if (e.captureTypes.size() != e.captures.size()) bug("闭包捕获类型与名字数量不一致");
  std::vector<llvm::Type *> captureTys;
  for (const Ty &type : e.captureTypes) captureTys.push_back(llvmType(type));
  std::vector<llvm::Value *> capturedValues;
  capturedValues.reserve(e.captures.size());
  for (size_t i = 0; i < e.captures.size(); ++i) {
    // 捕获可写名字时,捕获的是**执行到那一刻**的值(重新读一次栈槽),
    // 而不是声明处的初值。env 持有自己的一份引用,原名字之后被重新赋值也不会悬垂。
    // `ownValue` 而不是 `ownText`:被捕获的列表缓冲和集合句柄同样要各占一份计数,
    // 否则造闭包的函数一退出(或者原名字被重新赋值),环境里就只剩一个野句柄。
    capturedValues.push_back(ownValue(emitIdentValue(makeIdent(e.captures[i], e.line)), e.captureTypes[i]));
  }

  llvm::Type *envTy = nullptr;
  llvm::Value *env = nullptr;
  if (!e.captures.empty()) {
    std::vector<llvm::Type *> parts;
    for (llvm::Type *t : captureTys) parts.push_back(t);
    envTy = llvm::StructType::get(ctx_, parts);
    // 堆上分配,不是 alloca:`fn mk(n) → |k| → n + k` 返回之后,调用方还要读这块环境。
    env = builder_.CreateCall(mod_.getFunction("thesis_env_new"),
                              {llvm::ConstantExpr::getSizeOf(envTy)}, "closure.env");
    for (size_t i = 0; i < capturedValues.size(); ++i) {
      llvm::Value *at = builder_.CreateStructGEP(envTy, env, static_cast<unsigned>(i),
                                                 e.captures[i] + ".slot");
      builder_.CreateStore(capturedValues[i], at);
    }
  }

  llvm::Function *thunk = thunkFor(e);

  llvm::Value *value = llvm::UndefValue::get(closureTy_);
  value = builder_.CreateInsertValue(value, thunk, 0, "closure.fn");
  value = builder_.CreateInsertValue(value, env == nullptr ? llvm::Constant::getNullValue(ptr_)
                                                         : builder_.CreateBitCast(env, ptr_),
                                     1, "closure.env");
  return value;
}

llvm::Function *Emitter::thunkFor(const Expr &closure) {
  auto it = thunks_.find(&closure);
  if (it != thunks_.end()) return it->second;

  const Ty sig = closure.ty;
  std::vector<llvm::Type *> params;
  params.push_back(ptr_);  // 环境永远在第一位,哪怕捕获清单是空的
  for (const Ty &p : sig.params) params.push_back(llvmType(p));
  llvm::Type *ret = (sig.ret != nullptr && !sig.ret->isUnit()) ? llvmType(*sig.ret) : voidTy_;
  const std::string name = "f__closure_" + std::to_string(closureCounter_++);
  llvm::FunctionType *ft = llvm::FunctionType::get(ret, params, false);
  llvm::Function *thunk = llvm::Function::Create(ft, llvm::GlobalValue::InternalLinkage, name,
                                                 mod_);
  thunks_[&closure] = thunk;

  llvm::BasicBlock *entry = llvm::BasicBlock::Create(ctx_, "entry", thunk);
  // 发 thunk 会搬走插入点,还回来靠 InsertPointGuard(它析构时恢复)。
  llvm::IRBuilderBase::InsertPointGuard guard(builder_);

  /* ---- 保存外层四个 map,thunk 里是干净的 ---- */
  auto savedScope = scope_;
  auto savedSlots = slots_;
  auto savedSlotTy = slotTy_;
  auto savedWritable = writable_;
  auto savedBreaks = breakStack_;
  auto savedContinues = continueStack_;
  const CtorIntended *savedIntended = intended_;
  auto savedResultSlot = resultSlot_;
  auto savedResultTy = resultTy_;
  const Ty savedReturnType = returnType_;
  // thunk 也是**函数**,所以它和 emitFunction 一样要有一个 owned 作用域:
  // 体里的 `let`(Text / List / 集合句柄)在这里登记,返回前统一释放。
  // 早先这里把三张表清空、不建作用域,于是闭包体里的 `let` 全部泄漏 ——
  // `?` 的提前返回也走 `releaseScopes(0)`,所以那条路径同样覆盖。
  auto savedOwned = std::move(owned_);
  auto savedOwnedLists = std::move(ownedLists_);
  auto savedOwnedHandles = std::move(ownedHandles_);
  auto savedLoopOwned = std::move(loopOwned_);
  owned_.assign(1, {});
  ownedLists_.assign(1, {});
  ownedHandles_.assign(1, {});
  loopOwned_.clear();
  scope_.clear();
  slots_.clear();
  slotTy_.clear();
  writable_.clear();
  breakStack_.clear();
  continueStack_.clear();
  resultSlot_ = nullptr;
  resultTy_ = nullptr;
  returnType_ = sig.ret ? *sig.ret : Ty();

  builder_.SetInsertPoint(entry);

  /* ---- 环境:bitcast 回自己的结构体,再按捕获清单填进名字 ---- */
  std::vector<llvm::Type *> envParts;
  if (closure.captureTypes.size() != closure.captures.size()) bug("闭包捕获类型与名字数量不一致");
  for (const Ty &type : closure.captureTypes) envParts.push_back(llvmType(type));
  if (!closure.captures.empty()) {
    llvm::StructType *envTy = llvm::StructType::get(ctx_, envParts);
    llvm::Value *env = thunk->arg_begin();
    for (size_t i = 0; i < closure.captures.size(); ++i) {
      const std::string &cap = closure.captures[i];
      llvm::Value *at = builder_.CreateStructGEP(envTy, env, static_cast<unsigned>(i),
                                                 cap + ".p");
      const Ty &ct = closure.captureTypes[i];
      scope_[cap] = builder_.CreateLoad(llvmType(ct), at, cap);
      slotTy_[cap] = ct;
    }
  }

  /* ---- 形参:闭包参数不可赋值,所以进 scope 而不是 slots ---- */
  auto arg = thunk->arg_begin();
  ++arg;  // 跳过环境
  for (size_t i = 0; i < closure.closureParams.size(); ++i, ++arg) {
    arg->setName(closure.closureParams[i].name);
    scope_[closure.closureParams[i].name] = &*arg;
    slotTy_[closure.closureParams[i].name] = sig.params[i];
  }

  /* ---- 函数体:闭包体就是 `children[0]` ---- */
  llvm::Value *body = emitExpr(closure.childAt(0));
  // 体里最后一条可能是循环,插入点因此不在 `entry` 上 —— 以插入点为准。
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) {
    // 返回值在释放本作用域**之前**求好:闭包体里若返回一个绑定名字,
    // 先 release 会让返回的指针悬垂。`ret` 是 Text/List/句柄时,返回值的
    // 所有权交给调用方(与 emitFunction 一致,由调用点决定是否 retain)。
    if (ret == voidTy_) {
      releaseScopes(0);
      builder_.CreateRetVoid();
    } else {
      llvm::Value *out = body == nullptr ? llvm::Constant::getNullValue(ret) : body;
      releaseScopes(0);
      builder_.CreateRet(out);
    }
  }

  /* ---- 还原 ---- */
  scope_ = std::move(savedScope);
  slots_ = std::move(savedSlots);
  slotTy_ = std::move(savedSlotTy);
  writable_ = std::move(savedWritable);
  breakStack_ = std::move(savedBreaks);
  continueStack_ = std::move(savedContinues);
  intended_ = savedIntended;
  resultSlot_ = savedResultSlot;
  resultTy_ = savedResultTy;
  returnType_ = savedReturnType;
  owned_ = std::move(savedOwned);
  ownedLists_ = std::move(savedOwnedLists);
  ownedHandles_ = std::move(savedOwnedHandles);
  loopOwned_ = std::move(savedLoopOwned);
  return thunk;
}

llvm::Value *Emitter::emitCtor(const Expr &e, bool isOk) {
  // The checker resolves constructor context before emission, including call arguments.
  const Ty &target = e.ty;
  if (target.kind != Ty::Result) bug("Ok / Err 的类型不是 Result");
  llvm::StructType *st = resultStruct(target);  // 半成品在这里报错
  const Ty branch = isOk ? *target.ok : *target.err;
  // 存进去的那一份自己占一份引用(R2):Result 会被返回、被存进别处。
  llvm::Value *v = ownValue(emitExpr(e.argAt(0)), branch);
  // 另一支的位置清零,而不是 undef:它是合法的「空」,以后按类型释放时读到的是 null。
  llvm::Value *out = llvm::Constant::getNullValue(st);
  // tag 1 = Ok,0 = Err。
  out = builder_.CreateInsertValue(out, llvm::ConstantInt::get(i8_, isOk ? 1 : 0), 0, "tag");
  if (!branch.isUnit()) {
    const unsigned lane = isOk ? 1 : 2;
    if (v == nullptr || v->getType() != st->getElementType(lane))
      bug("Result 这一支的值和声明的类型对不上:" + branch.displayName());
    out = builder_.CreateInsertValue(out, v, lane, isOk ? "ok" : "err");
  }
  return out;
}

llvm::Value *Emitter::emitCall(const Expr &e) {
  const Expr &callee = e.callee();
  if (callee.kind == ExprKind::Field) {
    const Expr &enumNode = callee.childAt(0);
    if (enumNode.kind != ExprKind::Ident) bug("枚举构造器的左边不是类型名");
    const EnumLayout &layout = layoutOf(enumNode.text);
    auto tag = layout.tags.find(callee.text);
    if (tag == layout.tags.end()) bug("没有编号的变体 " + enumNode.text + "." + callee.text);
    const std::vector<Ty> &fields = layout.fields.at(callee.text);
    if (fields.size() != e.argCount()) bug("枚举构造器字段数与声明不一致");
    llvm::Value *slot = llvm::Constant::getNullValue(slotType(enumNode.text));
    slot = builder_.CreateInsertValue(slot, llvm::ConstantInt::get(i64_, tag->second), 0);
    for (size_t i = 0; i < fields.size(); ++i) {
      auto *value = ownValue(emitExpr(e.argAt(i)), fields[i]);
      if (fields[i].isUnit()) value = llvm::ConstantInt::get(i8_, 0);
      slot = builder_.CreateInsertValue(slot, value, layout.indices.at(callee.text).at(i), "variant.field");
    }
    llvm::Value *out = llvm::Constant::getNullValue(layout.type);
    out = builder_.CreateInsertValue(out, llvm::ConstantInt::get(i64_, tag->second), 0, "variant.tag");
    out = builder_.CreateInsertValue(out, slot, 1, "variant.payload");
    return out;
  }
  if (callee.kind == ExprKind::Ident) {
    const std::string &name = callee.text;
    if (name == "Ok" || name == "Err") return emitCtor(e, name == "Ok");
    if (name == "path_join" || name == "path_name" || name == "env_get") {
      llvm::Value *a = emitExpr(e.argAt(0));
      if (name == "path_name") return builder_.CreateCall(mod_.getFunction("thesis_path_name"), {a}, "path.name");
      llvm::Value *b = emitExpr(e.argAt(1));
      return builder_.CreateCall(mod_.getFunction(name == "path_join" ? "thesis_path_join" : "thesis_env_get"), {a, b}, "stdlib.text");
    }
    // Text 操作。全部返回**新鲜**值(text_* 都走 textNew,
    // text_contains / text_len / text_to_int 是标量),所以调用方不用再 own
    // ——`ownText` 里那条「新鲜调用」清单要把它们列进去。
    if (name == "text_len" || name == "text_slice" || name == "text_contains" ||
        name == "text_from_int" || name == "text_to_int") {
      llvm::Value *a = emitExpr(e.argAt(0));
      if (name == "text_len")
        return builder_.CreateCall(mod_.getFunction("thesis_text_len"), {a}, "text.len");
      if (name == "text_from_int")
        return builder_.CreateCall(mod_.getFunction("thesis_text_from_int"), {a}, "text.of.int");
      if (name == "text_contains") {
        llvm::Value *b = emitExpr(e.argAt(1));
        return builder_.CreateCall(mod_.getFunction("thesis_text_contains"), {a, b}, "text.has");
      }
      llvm::Value *b = emitExpr(e.argAt(1));
      if (name == "text_to_int")
        return builder_.CreateCall(mod_.getFunction("thesis_text_int"), {a, b}, "text.to.int");
      llvm::Value *c = emitExpr(e.argAt(2));
      return builder_.CreateCall(mod_.getFunction("thesis_text_slice"), {a, b, c}, "text.slice");
    }
    if (name == "println") {
      for (size_t i = 0; i < e.argCount(); ++i) {
        llvm::Value *v = emitExpr(e.argAt(i));
        const Ty t = e.argAt(i).ty;
        llvm::Function *printfFn = mod_.getFunction("printf");
        if (t.kind == Ty::Option) {
      emitOptionValue(v, t);
      builder_.CreateCall(printfFn, {stringConstant(i + 1 == e.argCount() ? "\n" : " ")});
    } else if (t.kind == Ty::Text || t.kind == Ty::Path) {
          llvm::Value *fmt =
              stringConstant(i + 1 == e.argCount() ? "%s\n" : "%s");
          builder_.CreateCall(printfFn, {fmt, v});
        } else if (t.kind == Ty::Bool) {
          llvm::Value *fmt = stringConstant(i + 1 == e.argCount() ? "%s\n" : "%s ");
          llvm::Value *pick = builder_.CreateSelect(
              v, stringConstant("true"), stringConstant("false"), "bool.text");
          builder_.CreateCall(printfFn, {fmt, pick});
        } else {
          // Int 用 `%lld`:Int 是 i64,而 MSVC CRT 的 long 只有 32 位。
          llvm::Value *fmt = stringConstant(i + 1 == e.argCount() ? "%lld\n" : "%lld ");
          builder_.CreateCall(printfFn, {fmt, v});
        }
      }
      return nullptr;
    }
    if (name == "len" || name == "list_get" || name == "list_append" || name == "text") {
      return emitBuiltin(e, name);
    }
    if (name == "iter" || name == "_iterator_next" || name == "_iterator_collect") return emitIterator(e, name);
    if (collectionBuiltin(name) != nullptr) return emitBuiltin(e, name);

    // 调用作用域里的闭包值:`extractvalue; extractvalue; call` 三条,
    // 不需要知道这个闭包捕获了什么。
    auto closureIt = scope_.find(name);
    const bool closureInSlot = slots_.find(name) != slots_.end();
    if ((closureIt != scope_.end() || closureInSlot) && e.callee().ty.kind == Ty::Closure) {
      llvm::Value *calleeValue = closureInSlot ? emitIdentValue(callee) : closureIt->second;
      llvm::Value *fnPtr = builder_.CreateExtractValue(calleeValue, 0, "closure.call.fn");
      llvm::Value *envPtr = builder_.CreateExtractValue(calleeValue, 1, "closure.call.env");
      std::vector<llvm::Value *> args;
      args.push_back(envPtr);
      for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitExpr(e.argAt(i)));
      const Ty sig = e.callee().ty;
      std::vector<llvm::Type *> params{ptr_};
      for (const Ty &p : sig.params) params.push_back(llvmType(p));
      llvm::Type *ret = (sig.ret != nullptr && !sig.ret->isUnit()) ? llvmType(*sig.ret) : voidTy_;
      return builder_.CreateCall(llvm::FunctionType::get(ret, params, false), fnPtr, args, "call");
    }
    auto fnIt = fns_.find(name);
    if (fnIt != fns_.end()) {
      llvm::Value *v = emitFunctionCall(e, fnIt->second);
      return v;
    }
    bug("没有定义的函数 " + name);
  }
  if (callee.kind == ExprKind::Closure) {
    // 立刻调用一个刚写出来的闭包:`(|x: Int| → x + 1)(2)`。
    llvm::Value *closureValue = emitClosure(callee);
    llvm::Value *fnPtr = builder_.CreateExtractValue(closureValue, 0, "closure.call.fn");
    llvm::Value *envPtr = builder_.CreateExtractValue(closureValue, 1, "closure.call.env");
    std::vector<llvm::Value *> args{envPtr};
    for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitExpr(e.argAt(i)));
    const Ty sig = callee.ty;
    std::vector<llvm::Type *> params{ptr_};
    for (const Ty &p : sig.params) params.push_back(llvmType(p));
    llvm::Type *ret = (sig.ret != nullptr && !sig.ret->isUnit()) ? llvmType(*sig.ret) : voidTy_;
    return builder_.CreateCall(llvm::FunctionType::get(ret, params, false), fnPtr, args, "call");
  }
  bug("调用目标不是函数名");
}

llvm::Value *Emitter::emitFunctionCall(const Expr &e, llvm::Function *fn) {
  std::vector<llvm::Value *> args;
  const FnDecl *decl = nullptr;
  for (const Decl &d : program_.decls) {
    if (d.kind == Decl::Fn && d.fn.name == e.callee().text) {
      decl = &d.fn;
      break;
    }
  }
  for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitExpr(e.argAt(i)));
  if (decl && args.size() < decl->params.size()) {
    pushScope();
    scope_.clear();
    slots_.clear();
    slotTy_.clear();
    writable_.clear();
    const auto &params = typed_.fnParams.at(functionIndex(decl->name));
    for (size_t i = 0; i < decl->params.size(); ++i) {
      const Param &param = decl->params[i];
      if (i >= args.size()) {
        if (!param.hasDefault) bug("缺少必填参数 " + param.name);
        args.push_back(emitExpr(param.defaultExpr));
      }
      scope_[param.name] = args[i];
      slotTy_[param.name] = params[i];
    }
    popScope();
  }
  if (fn->getFunctionType()->getNumParams() != args.size()) {
    bug("调用 " + e.callee().text + " 的实参个数和签名不一致");
  }
  (void)decl;
  if (fn->getReturnType() == voidTy_) {
    builder_.CreateCall(fn, args);
    return nullptr;
  }
  return builder_.CreateCall(fn, args, "calltmp");
}

// Iterator state is heap-owned {count, typed buffer, cursor}; aliases share the cursor.
// ponytail: eager shallow snapshots; add streaming only after closure environments can escape.
llvm::Value *Emitter::emitIterator(const Expr &e, const std::string &name) {
  const Ty &input = e.argAt(0).ty;
  const Ty &element = name == "iter" ? e.ty.fields.at(0) : input.fields.at(0);
  llvm::Type *itemTy = llvmType(element);
  auto *stateTy = llvm::StructType::get(ctx_, {i64_, ptr_, i64_});
  auto constant = [&](uint64_t n) { return llvm::ConstantInt::get(i64_, n); };
  llvm::Value *source = emitExpr(e.argAt(0));
  if (name != "iter") {
    auto *count = builder_.CreateLoad(i64_, builder_.CreateStructGEP(stateTy, source, 0));
    auto *data = builder_.CreateLoad(ptr_, builder_.CreateStructGEP(stateTy, source, 1));
    auto *cursorPtr = builder_.CreateStructGEP(stateTy, source, 2);
    auto *cursor = builder_.CreateLoad(i64_, cursorPtr);
    if (name == "_iterator_collect") {
      // 返回「剩余元素」的列表。以前这是**指向原缓冲区中间的视图**
      // (`data + cursor`),长度是 `count - cursor`。那在新内存模型下不成立:
      // 引用计数把头放在 payload 前面,视图的「头」算出来是原缓冲区的第 cursor 个
      // 元素,减一读到的就是垃圾 —— release 会把任意字节当计数。
      // 而且 `count - cursor` 不是那个缓冲区原本的长度,无法靠偏移修正。
      // 所以改成拷贝:语义上仍然是「不推进游标的只读快照」,
      // 代价是多一次 malloc,换来所有权干净。
      auto *remaining = builder_.CreateSub(count, cursor, "collect.n");
      auto *copy = builder_.CreateCall(
          mod_.getFunction("thesis_list_new"),
          {remaining, llvm::ConstantExpr::getSizeOf(itemTy), listElemKind(element)},
          "collect.buf");
      auto *fn = builder_.GetInsertBlock()->getParent();
      auto *before = builder_.GetInsertBlock();
      auto *cond = llvm::BasicBlock::Create(ctx_, nextLabel("collect.cond"), fn);
      auto *body = llvm::BasicBlock::Create(ctx_, nextLabel("collect.body"), fn);
      auto *done = llvm::BasicBlock::Create(ctx_, nextLabel("collect.done"), fn);
      builder_.CreateBr(cond);
      builder_.SetInsertPoint(cond);
      auto *j = builder_.CreatePHI(i64_, 2);
      j->addIncoming(constant(0), before);
      builder_.CreateCondBr(builder_.CreateICmpULT(j, remaining), body, done);
      builder_.SetInsertPoint(body);
      auto *srcAt = builder_.CreateGEP(itemTy, data, builder_.CreateAdd(cursor, j));
      auto *dstAt = builder_.CreateGEP(itemTy, copy, j);
      // R2: 拷进新缓冲区的元素各持一份 —— 两个缓冲区会各自独立释放。
      // Text 直接 retain 字符串,List 要拆出内层的 `data` 再加一。
      llvm::Value *elem = builder_.CreateLoad(itemTy, srcAt);
      elem = ownValue(elem, element);
      builder_.CreateStore(elem, dstAt);
      // 自增必须在 `CreateBr` **之前**算好:IRBuilder 把新指令插在当前指令后面,
      // 先发 br 再发 add 就会把 add 放到终结指令后面 —— 那个块的 br 不再是指令列的
      // 最后一条,verifier 报 “does not have terminator”。
      auto *nextJ = builder_.CreateAdd(j, constant(1));
      builder_.CreateBr(cond);
      j->addIncoming(nextJ, body);
      builder_.SetInsertPoint(done);
      llvm::Value *list = llvm::Constant::getNullValue(listTy_);
      list = builder_.CreateInsertValue(list, remaining, 0);
      return builder_.CreateInsertValue(list, copy, 1);
    }
    auto *fn = builder_.GetInsertBlock()->getParent();
    auto *hit = llvm::BasicBlock::Create(ctx_, nextLabel("next.hit"), fn);
    auto *done = llvm::BasicBlock::Create(ctx_, nextLabel("next.done"), fn);
    auto *before = builder_.GetInsertBlock();
    builder_.CreateCondBr(builder_.CreateICmpULT(cursor, count), hit, done);
    builder_.SetInsertPoint(hit);
    auto *item = builder_.CreateLoad(itemTy, builder_.CreateGEP(itemTy, data, cursor));
    builder_.CreateStore(builder_.CreateAdd(cursor, constant(1)), cursorPtr);
    llvm::Value *some = llvm::Constant::getNullValue(llvmType(e.ty));
    some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0);
    some = builder_.CreateInsertValue(some, item, 1);
    builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
    auto *result = builder_.CreatePHI(llvmType(e.ty), 2);
    result->addIncoming(llvm::Constant::getNullValue(llvmType(e.ty)), before);
    result->addIncoming(some, hit);
    return result;
  }
  const bool listInput = input.kind == Ty::List;
  llvm::Value *count;
  if (listInput) count = builder_.CreateExtractValue(source, 0);
  else count = builder_.CreateCall(mod_.getFunction("thesis_collection_size"), {source});
  auto *allocate = mod_.getFunction("thesis_list_new");
  auto *buffer = builder_.CreateCall(
      allocate, {count, llvm::ConstantExpr::getSizeOf(itemTy), listElemKind(element)});
  auto *fn = builder_.GetInsertBlock()->getParent();
  auto *before = builder_.GetInsertBlock();
  auto *cond = llvm::BasicBlock::Create(ctx_, nextLabel("snapshot.cond"), fn);
  auto *body = llvm::BasicBlock::Create(ctx_, nextLabel("snapshot.body"), fn);
  auto *done = llvm::BasicBlock::Create(ctx_, nextLabel("snapshot.done"), fn);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(cond);
  auto *i = builder_.CreatePHI(i64_, 2);
  i->addIncoming(constant(0), before);
  builder_.CreateCondBr(builder_.CreateICmpULT(i, count), body, done);
  builder_.SetInsertPoint(body);
  llvm::Value *item;
  if (listInput) {
    auto *data = builder_.CreateExtractValue(source, 1);
    item = builder_.CreateLoad(itemTy, builder_.CreateGEP(itemTy, data, i));
  } else if (element.kind == Ty::Text) {
    item = builder_.CreateCall(mod_.getFunction("thesis_collection_read_text"),
        {source, constant(0), i, llvm::Constant::getNullValue(ptr_), stringConstant("")});
  } else {
    if (element.kind != Ty::Int && element.kind != Ty::Bool) bug("unsupported collection snapshot ABI");
    item = builder_.CreateCall(mod_.getFunction("thesis_collection_read_int"),
        {source, constant(0), i, llvm::Constant::getNullValue(ptr_), constant(0)});
    if (element.kind == Ty::Bool) item = builder_.CreateICmpNE(item, constant(0));
  }
  builder_.CreateStore(item, builder_.CreateGEP(itemTy, buffer, i));
  auto *next = builder_.CreateAdd(i, constant(1));
  builder_.CreateBr(cond);
  i->addIncoming(next, body);
  builder_.SetInsertPoint(done);
  // 迭代器状态本身也是堆对象,但它装的是 `{count, buffer, cursor}`,不是用户元素;
  // 它由 `iter()` 拥有、由 `next()` 共享,生命周期由 iterators.h 那层决定,
  // 不在本次 RC 范围内 —— 所以这里照样走 `thesis_list_new`,元素种类填 0
  // (即使被误放也不会误递归)。ponytail: give Iter its own refcount later.
  auto *state = builder_.CreateCall(
      allocate, {constant(1), llvm::ConstantExpr::getSizeOf(stateTy), constant(0)});
  builder_.CreateStore(count, builder_.CreateStructGEP(stateTy, state, 0));
  builder_.CreateStore(buffer, builder_.CreateStructGEP(stateTy, state, 1));
  builder_.CreateStore(constant(0), builder_.CreateStructGEP(stateTy, state, 2));
  return state;
}

llvm::Value *Emitter::emitBuiltin(const Expr &e, const std::string &name) {
  if (name == "text") {
    return emitExpr(e.argAt(0));
  }
  if (name == "len") {
    const Ty at = e.argAt(0).ty;
    llvm::Value *v = emitExpr(e.argAt(0));
    if (at.kind == Ty::Collection) {
      return builder_.CreateCall(mod_.getFunction("thesis_collection_size"), {v}, "size");
    }
    return builder_.CreateExtractValue(v, 0, "list.len");
  }
  if (name == "list_get") {
    // 越界由**调用者给的 fallback** 兜底:这正是「错误是值」那条语言立场
    // 在列表上的落点 —— 没有异常,没有 panic,没有 null。
    const Ty ty = e.argAt(0).ty;
    const Ty elem = (ty.element != nullptr && !ty.elementUnknown) ? *ty.element : e.ty;
    llvm::Value *list = emitExpr(e.argAt(0));
    llvm::Value *index = emitExpr(e.argAt(1));
    llvm::Value *fallback = emitExpr(e.argAt(2));
    llvm::Value *count = builder_.CreateExtractValue(list, 0, "list.len");
    llvm::Value *data = builder_.CreateExtractValue(list, 1, "list.data");
    llvm::Value *inRange = builder_.CreateICmpULT(index, count, "in.range");
    llvm::Function *fn = builder_.GetInsertBlock()->getParent();
    llvm::BasicBlock *hit = llvm::BasicBlock::Create(ctx_, nextLabel("get.hit"), fn);
    llvm::BasicBlock *miss = llvm::BasicBlock::Create(ctx_, nextLabel("get.miss"), fn);
    llvm::BasicBlock *join = llvm::BasicBlock::Create(ctx_, nextLabel("get.join"), fn);
    builder_.CreateCondBr(inRange, hit, miss);
    builder_.SetInsertPoint(hit);
    llvm::Value *at = builder_.CreateGEP(llvmType(elem), data, index, "get.at");
    llvm::Value *loaded = builder_.CreateLoad(llvmType(elem), at, "get.v");
    builder_.CreateBr(join);
    builder_.SetInsertPoint(miss);
    builder_.CreateBr(join);
    builder_.SetInsertPoint(join);
    llvm::PHINode *phi = builder_.CreatePHI(llvmType(elem), 2, "get");
    phi->addIncoming(loaded, hit);
    phi->addIncoming(fallback, miss);
    return phi;
  }
  if (name == "list_append") {
    // `list_append` 返回**新列表**,不修改旧值:列表是值语义,不是引用语义。
    const Ty ty = e.ty;
    const Ty elem = (ty.element != nullptr && !ty.elementUnknown) ? *ty.element : e.argAt(1).ty;
    llvm::Type *elemTy = llvmType(elem);
    llvm::Value *list = emitExpr(e.argAt(0));
    llvm::Value *item = ownValue(emitExpr(e.argAt(1)), elem);
    llvm::Value *count = builder_.CreateExtractValue(list, 0, "list.len");
    llvm::Value *data = builder_.CreateExtractValue(list, 1, "list.data");
    llvm::Value *newCount = builder_.CreateAdd(count, llvm::ConstantInt::get(i64_, 1), "list.n");
    llvm::Function *alloc = mod_.getFunction("thesis_list_new");
    llvm::Constant *elemSize = llvm::ConstantExpr::getSizeOf(elemTy);
    llvm::Value *buffer = builder_.CreateCall(alloc, {newCount, elemSize, listElemKind(elem)}, "list.buf");
    // 逐元素拷过去。这是 O(n),因为列表是连续的裸缓冲区 —— 换成 vector 的
    // 摊还 O(1) 需要「容量」这个概念,而列表的表示已经定为 `{ 个数, 指针 }`。
    llvm::Value *countIsZero = builder_.CreateICmpEQ(count, llvm::ConstantInt::get(i64_, 0));
    llvm::Function *fn = builder_.GetInsertBlock()->getParent();
    llvm::BasicBlock *copy = llvm::BasicBlock::Create(ctx_, nextLabel("append.copy"), fn);
    llvm::BasicBlock *put = llvm::BasicBlock::Create(ctx_, nextLabel("append.put"), fn);
    builder_.CreateCondBr(countIsZero, put, copy);
    builder_.SetInsertPoint(copy);
    {
      llvm::Value *i = createEntryAlloca(i64_, "append.i");
      builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), i);
      llvm::BasicBlock *cond = llvm::BasicBlock::Create(ctx_, nextLabel("append.cond"), fn);
      llvm::BasicBlock *body = llvm::BasicBlock::Create(ctx_, nextLabel("append.body"), fn);
      llvm::BasicBlock *done = llvm::BasicBlock::Create(ctx_, nextLabel("append.done"), fn);
      builder_.CreateBr(cond);
      builder_.SetInsertPoint(cond);
      llvm::Value *iv = builder_.CreateLoad(i64_, i, "i");
      builder_.CreateCondBr(builder_.CreateICmpULT(iv, count), body, done);
      builder_.SetInsertPoint(body);
      llvm::Value *src = builder_.CreateGEP(elemTy, data, iv, "src.at");
      llvm::Value *dst = builder_.CreateGEP(elemTy, buffer, iv, "dst.at");
      // R2: 逐元素拷过去时必须每个元素各持一份 —— 旧缓冲区和新缓冲区是两个
      // 独立的堆对象,会各自调 `thesis_list_release`。按位拷贝而不加一的话,
      // 同一份 Text / 内层列表会被降两次计数,变成双重释放。
      llvm::Value *moved = builder_.CreateLoad(elemTy, src);
      moved = ownValue(moved, elem);
      builder_.CreateStore(moved, dst);
      builder_.CreateStore(builder_.CreateAdd(iv, llvm::ConstantInt::get(i64_, 1)), i);
      builder_.CreateBr(cond);
      builder_.SetInsertPoint(done);
      builder_.CreateBr(put);
    }
    builder_.SetInsertPoint(put);
    llvm::Value *tailPtr = builder_.CreateGEP(elemTy, buffer, count, "append.at");
    builder_.CreateStore(item, tailPtr);
    llvm::Value *out = llvm::UndefValue::get(listTy_);
    out = builder_.CreateInsertValue(out, newCount, 0, "list.len");
    out = builder_.CreateInsertValue(out, buffer, 1, "list.data");
    return out;
  }
  // 集合:句柄 + 标量参数。类型参数只在推断层用到,运行期只传 tag。
  const CollectionBuiltin *b = collectionBuiltin(name);
  if (b == nullptr) bug("没有处理的内置函数 " + name);
  std::vector<Ty> argTys;
  for (size_t i = 0; i < e.argCount(); ++i) argTys.push_back(e.argAt(i).ty);

  auto i64c = [&](long long v) { return llvm::ConstantInt::get(i64_, v); };
  auto tyTag = [](const Ty &t) -> long long {
    return t.kind == Ty::Text ? 2 : t.kind == Ty::Bool ? 1 : 0;
  };
  if (b->action == 'n' || b->action == 'e') {
    llvm::Value *keyTag = i64c(b->kind == 0 ? tyTag(argTys[0])
                                            : tyTag(argTys.back()));
    llvm::Value *valueTag = i64c(tyTag(argTys.back()));
    llvm::Value *handle = builder_.CreateCall(mod_.getFunction("thesis_collection_new"),
                                              {i64c(b->kind), keyTag, valueTag}, "coll");
    // `*_new(sample)` 创建并插入样本；`*_empty(sample)` 只读取样本来确定类型。
    if (b->action == 'n') {
      llvm::Value *first = emitExpr(e.argAt(0));
      auto number = [&](llvm::Value *v, const Ty &t) -> llvm::Value * {
        if (t.kind == Ty::Text) return i64c(0);
        return t.kind == Ty::Bool ? builder_.CreateZExt(v, i64_, "new.bool") : v;
      };
      llvm::Value *a0 = number(first, argTys[0]);
      llvm::Value *at0 = argTys[0].kind == Ty::Text ? first : llvm::Constant::getNullValue(ptr_);
      llvm::Value *b0 = i64c(0);
      llvm::Value *bt0 = llvm::Constant::getNullValue(ptr_);
      if (b->kind == 0) {
        llvm::Value *second = emitExpr(e.argAt(1));
        b0 = number(second, argTys[1]);
        bt0 = argTys[1].kind == Ty::Text ? second : bt0;
      }
      builder_.CreateCall(mod_.getFunction("thesis_collection_write"),
                          {handle, i64c(0), a0, at0, b0, bt0});
    }
    return handle;
  }
  llvm::Value *handle = emitExpr(e.argAt(0));
  // 第一个参数之后的都按「(a, at, b, bt)」摊平:运行时的签名是这样,
  // 而具体哪几个是键、哪几个是值由 `builtin->action` 决定。
  llvm::Value *a = i64c(0);
  llvm::Value *at = llvm::Constant::getNullValue(ptr_);
  llvm::Value *bv = i64c(0);
  llvm::Value *bt = llvm::Constant::getNullValue(ptr_);
  auto setRuntimeValue = [&](size_t index, llvm::Value *value, const Ty &type) {
    llvm::Value *number = value;
    if (type.kind == Ty::Bool) number = builder_.CreateZExt(value, i64_, "bool.value");
    if (index == 1) {
      if (type.kind == Ty::Text) at = value; else a = number;
    } else {
      if (type.kind == Ty::Text) bt = value; else bv = number;
    }
  };
  for (size_t i = 1; i < e.argCount(); ++i)
    setRuntimeValue(i, emitExpr(e.argAt(i)), argTys[i]);
  if (b->action == 'r') {
    const Ty valueTy = argTys.back();
    if (valueTy.kind == Ty::Text) {
      // 读文本要一个非空 fallback —— 越界时原样返回它。
      llvm::Value *fb = emitExpr(e.argAt(e.argCount() - 1));
      return builder_.CreateCall(mod_.getFunction("thesis_collection_read_text"),
                                 {handle, i64c(b->op), a, at, fb}, "read.text");
    }
    llvm::Value *fb = emitExpr(e.argAt(e.argCount() - 1));
    if (valueTy.kind == Ty::Bool) fb = builder_.CreateZExt(fb, i64_, "fallback.bool");
    llvm::Value *raw = builder_.CreateCall(mod_.getFunction("thesis_collection_read_int"),
                                           {handle, i64c(b->op), a, at, fb}, "read.int");
    if (valueTy.kind == Ty::Bool) return builder_.CreateICmpNE(raw, i64c(0), "read.bool");
    return raw;
  }
  if (b->action == 'q') {
    llvm::Value *raw = builder_.CreateCall(mod_.getFunction("thesis_collection_query"),
                                           {handle, i64c(b->op), a, at, bv, bt}, "query");
    return builder_.CreateICmpNE(raw, i64c(0), "query.bool");
  }
  if (b->kind == 0 || b->kind == 1 || b->kind == 5 || b->kind == 6 || b->kind == 7) {
    builder_.CreateCall(mod_.getFunction("thesis_collection_write"),
                        {handle, i64c(b->op), a, at, bv, bt});
  } else {
    builder_.CreateCall(mod_.getFunction("thesis_collection_write"),
                        {handle, i64c(b->op), a, at, bv, bt});
  }
  return nullptr;
}

void Emitter::emitAssign(const Expr &e) {
  llvm::Value *v = emitExpr(e.childAt(0));
  auto slot = slots_.find(e.text);
  if (slot == slots_.end()) bug("给不在栈槽里的名字赋值 " + e.text);
  const Ty ty = slotTy_.count(e.text) ? slotTy_[e.text] : e.ty;
  if (ty.kind == Ty::Collection) {
    // 句柄是引用语义:重赋值只换名字持有哪个对象,不影响旧对象本身。
    // 所以 R2(retain 新值)+ R3(release 旧值)必须成对 —— `g = g` 也就自然平衡。
    llvm::Function *retain = mod_.getFunction("thesis_collection_retain");
    llvm::Function *release = mod_.getFunction("thesis_collection_release");
    builder_.CreateCall(retain, {v}, "coll.own");
    llvm::Value *old = builder_.CreateLoad(ptr_, slot->second, e.text + ".old");
    builder_.CreateStore(v, slot->second);
    builder_.CreateCall(release, {old});
    return;
  }
  if (ty.kind == Ty::List) {
    // 同上,但列表是**值语义** `{len,data}`:换的是整个结构体,
    // 而计数挂在它的 `data` 缓冲区上,所以两边都要拆出 `data` 再动。
    llvm::Value *owned = ownList(v, ty);
    llvm::Value *old = builder_.CreateLoad(llvmType(ty), slot->second, e.text + ".old");
    builder_.CreateStore(owned, slot->second);
    releaseList(old, ty);
    return;
  }
  if (!isText(ty)) {
    builder_.CreateStore(v, slot->second);
    return;
  }
  // R3: the slot owns its old value (every let store went through ownText), so drop it
  // after the new one is owned. `x = x` stays balanced: retain, then release.
  v = ownText(v, ty);
  llvm::Value *old = builder_.CreateLoad(ptr_, slot->second, e.text + ".old");
  builder_.CreateStore(v, slot->second);
  builder_.CreateCall(mod_.getFunction("thesis_release"), {old});
}

void Emitter::emitBind(const Expr &e) {
  // 块里的绑定:每轮重新绑定一次,名字的生命期是那一轮。
  llvm::Value *v = emitExpr(e.childAt(0));
  const Ty ty = e.hasTy ? e.ty : e.childAt(0).ty;
  llvm::Type *lt = llvmType(ty);
  if (lt == voidTy_) return;
  llvm::AllocaInst *slot = createEntryAlloca(lt, e.text);
  if (isText(ty)) ownSlot(slot);
  if (ty.kind == Ty::List) ownListSlot(slot);
  // `Iterator` 不是 registry 句柄(见 `ownValue`),不能登记到这个表里。
  if (ty.kind == Ty::Collection && ty.enumName != "Iterator") ownHandleSlot(slot);
  builder_.CreateStore(ownValue(v, ty), slot);
  slots_[e.text] = slot;
  slotTy_[e.text] = ty;
  writable_.insert(e.text);
}

/* ==================================================================== */
/* 语句与循环                                                          */
/* ==================================================================== */

void Emitter::emitStmt(const Expr &e) {
  if (e.kind == ExprKind::Break) {
    if (breakStack_.empty()) bug("break 不在循环里");
    releaseScopes(loopOwned_.back());
    builder_.CreateBr(breakStack_.back());
    return;
  }
  if (e.kind == ExprKind::Continue) {
    if (continueStack_.empty()) bug("continue 不在循环里");
    releaseScopes(loopOwned_.back());
    builder_.CreateBr(continueStack_.back());
    return;
  }
  if (isLoopExpr(e.kind)) {
    emitLoop(e);
    return;
  }
  emitExpr(e);
}

void Emitter::emitBlock(const Expr &block) {
  if (block.kind != ExprKind::Block) {
    emitStmt(block);
    return;
  }
  for (const Expr &item : block.children) {
    // 判「块有没有终结指令」只能用 `getTerminatorOrNull()`:空块上用裸
    // `getTerminator()` 会拿到垃圾指针,于是第一条语句被当成死码跳过,
    // 整个体一条指令也发不出来。
    if (builder_.GetInsertBlock()->getTerminatorOrNull() != nullptr) break;
    emitStmt(item);
  }
}

void Emitter::emitLoop(const Expr &e) {
  if (e.kind == ExprKind::While) {
    emitWhile(e);
  } else {
    emitFor(e);
  }
}

void Emitter::emitWhile(const Expr &e) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::BasicBlock *cond = llvm::BasicBlock::Create(ctx_, nextLabel("while.cond"), fn);
  llvm::BasicBlock *body = llvm::BasicBlock::Create(ctx_, nextLabel("while.body"), fn);
  llvm::BasicBlock *after = llvm::BasicBlock::Create(ctx_, nextLabel("while.end"), fn);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(cond);
  llvm::Value *test = emitExpr(e.childAt(0));
  // Short-circuit expressions leave the builder at their CFG exit.
  builder_.CreateCondBr(test, body, after);

  pushScope();
  owned_.emplace_back();
  loopOwned_.push_back(owned_.size() - 1);
  breakStack_.push_back(after);
  continueStack_.push_back(cond);
  builder_.SetInsertPoint(body);
  emitBlock(e.loopBody());
  // This round's bindings die here; break/continue released them on their own paths.
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) releaseScopes(loopOwned_.back());
  breakStack_.pop_back();
  continueStack_.pop_back();
  loopOwned_.pop_back();
  owned_.pop_back();
  popScope();

  closeTo(cond);
  builder_.SetInsertPoint(after);
}

void Emitter::emitFor(const Expr &e) {
  const std::string &name = e.text;
  const bool listLoop = e.boolValue;
  llvm::Value *source = emitExpr(e.childAt(0));
  llvm::Value *from = llvm::ConstantInt::get(i64_, 0);
  llvm::Value *to = nullptr;
  llvm::Value *listData = nullptr;
  Ty itemTy(Ty::Int);
  if (listLoop) {
    if (e.childAt(0).ty.kind != Ty::List || !e.childAt(0).ty.element)
      bug("列表循环缺少元素类型");
    itemTy = *e.childAt(0).ty.element;
    to = builder_.CreateExtractValue(source, 0, "for.list.len");
    listData = builder_.CreateExtractValue(source, 1, "for.list.data");
  } else {
    from = source;
    to = emitExpr(e.childAt(1));
  }

  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::BasicBlock *cond = llvm::BasicBlock::Create(ctx_, nextLabel("for.cond"), fn);
  llvm::BasicBlock *body = llvm::BasicBlock::Create(ctx_, nextLabel("for.body"), fn);
  llvm::BasicBlock *step = llvm::BasicBlock::Create(ctx_, nextLabel("for.step"), fn);
  llvm::BasicBlock *after = llvm::BasicBlock::Create(ctx_, nextLabel("for.end"), fn);
  llvm::Value *iv = createEntryAlloca(i64_, name + ".index");
  llvm::Value *itemSlot = createEntryAlloca(llvmType(itemTy), name);
  builder_.CreateStore(from, iv);
  builder_.CreateBr(cond);

  builder_.SetInsertPoint(cond);
  llvm::Value *cur = builder_.CreateLoad(i64_, iv, name + ".index.v");
  llvm::Value *more = listLoop ? builder_.CreateICmpULT(cur, to, "for.more")
                               : builder_.CreateICmpSLT(cur, to, "for.more");
  builder_.CreateCondBr(more, body, after);

  pushScope();
  owned_.emplace_back();
  loopOwned_.push_back(owned_.size() - 1);
  slots_[name] = itemSlot;
  slotTy_[name] = itemTy;
  breakStack_.push_back(after);
  continueStack_.push_back(step);
  builder_.SetInsertPoint(body);
  if (listLoop) {
    llvm::Value *itemPtr = builder_.CreateGEP(llvmType(itemTy), listData, cur, "for.item.ptr");
    builder_.CreateStore(builder_.CreateLoad(llvmType(itemTy), itemPtr, "for.item"), itemSlot);
  } else {
    builder_.CreateStore(cur, itemSlot);
  }
  emitBlock(e.loopBody());
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) releaseScopes(loopOwned_.back());
  breakStack_.pop_back();
  continueStack_.pop_back();
  loopOwned_.pop_back();
  owned_.pop_back();
  popScope();

  closeTo(step);
  builder_.SetInsertPoint(step);
  llvm::Value *last = builder_.CreateLoad(i64_, iv, name + ".last");
  builder_.CreateStore(builder_.CreateAdd(last, llvm::ConstantInt::get(i64_, 1), "for.inc"), iv);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(after);
}

/* ==================================================================== */
/* 函数体                                                              */
/* ==================================================================== */

void Emitter::emitBody(const FnDecl &fn, llvm::Function *fnLLVM, const CtorIntended &intended) {
  const Ty retTy = typed_.fnRet.count(functionIndex(fn.name))
                       ? typed_.fnRet.at(functionIndex(fn.name))
                       : Ty(Ty::Unit);
  resultTy_ = retTy.isUnit() ? nullptr : llvmType(retTy);
  if (resultTy_ != nullptr) {
    // 分支各自算出值,统一存进一个栈槽,出口块读一次 —— 这就是 phi 的
    // alloca 版本。用 alloca 而不是 phi,是因为 `prelude` 里的赋值也要
    // 参与「最后是什么值」,而赋值落在中间块里。
    resultSlot_ = createEntryAlloca(resultTy_, "result");
  }

  /* ---- prelude:let / const / 赋值 / 循环,按书写顺序 ---- */
  std::vector<const Stmt *> binds;
  for (const Stmt &s : fn.prelude) {
    if (s.kind == Stmt::Loop) {
      emitStmt(stmtToExpr(s));
      continue;
    }
    // let / const / 普通语句:先只登记名字,再按顺序发 store。
    emitExpr(stmtToExpr(s));
  }

  /* ---- 分支表 ---- */
  llvm::Function *f = builder_.GetInsertBlock()->getParent();
  (void)f;
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("fn.end"), fnLLVM);
  llvm::Value *lastValue = nullptr;
  llvm::BasicBlock *lastBlock = nullptr;
  for (const Clause &c : fn.clauses) {
    llvm::BasicBlock *hit = llvm::BasicBlock::Create(ctx_, nextLabel("when.hit"), fnLLVM);
    llvm::BasicBlock *next =
        c.kind == Clause::When ? llvm::BasicBlock::Create(ctx_, nextLabel("when.next"), fnLLVM)
                               : nullptr;
    if (c.kind == Clause::When) {
      llvm::Value *cond = emitExpr(c.cond);
      builder_.SetInsertPoint(hit->getPrevNode() != nullptr
                                  ? llvm::cast<llvm::BasicBlock>(hit->getPrevNode())
                                  : hit);
      builder_.CreateCondBr(cond, hit, next);
    } else {
      builder_.CreateBr(hit);
    }
    builder_.SetInsertPoint(hit);
    llvm::Value *v = emitExpr(c.body);
    llvm::BasicBlock *hitEnd = builder_.GetInsertBlock();
    if (hitEnd->getTerminatorOrNull() == nullptr) {
      if (retTy.isUnit()) {
        builder_.CreateBr(end);
      } else {
        // 每支的值先进结果槽,最后一个到达 `end` 的值就是返回值。
        llvm::Value *stored =
            v == nullptr ? llvm::Constant::getNullValue(resultTy_) : coerceSlot(v, c.body.ty, retTy);
        builder_.CreateStore(stored, resultSlot_);
        builder_.CreateBr(end);
      }
    }
    lastValue = v;
    lastBlock = hitEnd;
    if (next != nullptr) builder_.SetInsertPoint(next);
  }
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) builder_.CreateBr(end);

  builder_.SetInsertPoint(end);
  if (!retTy.isUnit()) {
    builder_.CreateRet(builder_.CreateLoad(resultTy_, resultSlot_, "result.v"));
  } else {
    builder_.CreateRetVoid();
  }
  (void)lastValue;
  (void)lastBlock;
  (void)binds;
}

void Emitter::emitFunction(const FnDecl &fn) {
  auto it = fns_.find(fn.name);
  if (it == fns_.end()) return;
  llvm::Function *f = it->second;
  llvm::BasicBlock *entry = llvm::BasicBlock::Create(ctx_, "entry", f);
  builder_.SetInsertPoint(entry);

  // 保存外层状态(闭包 thunk 会递归进这里,虽然拓扑上不会嵌套,
  // 但 `emitBody` 内部会调 `thunkFor`,那里自己保存)。
  auto savedScope = scope_;
  auto savedSlots = slots_;
  auto savedSlotTy = slotTy_;
  auto savedWritable = writable_;
  auto savedBreaks = breakStack_;
  auto savedContinues = continueStack_;
  auto savedResultSlot = resultSlot_;
  auto savedResultTy = resultTy_;
  auto savedOwned = std::move(owned_);
  auto savedOwnedLists = std::move(ownedLists_);
  auto savedOwnedHandles = std::move(ownedHandles_);
  auto savedLoopOwned = std::move(loopOwned_);
  scope_.clear();
  slots_.clear();
  slotTy_.clear();
  writable_.clear();
  owned_.assign(1, {});
  ownedLists_.assign(1, {});
  ownedHandles_.assign(1, {});
  loopOwned_.clear();

  // 形参不可赋值(T0427),所以进 `scope_` 而不是 `slots_`。
  auto arg = f->arg_begin();
  for (const Param &p : fn.params) {
    arg->setName(p.name);
    scope_[p.name] = &*arg;
    slotTy_[p.name] = resolveTypeRef(p.ty);
    ++arg;
  }

  /* ---- Ok / Err:先扫一遍函数体,把签名上的 Result 记进目标类型表 ---- */
  CtorIntended intended;
  const Ty ret = typed_.fnRet.count(functionIndex(fn.name))
                     ? typed_.fnRet.at(functionIndex(fn.name))
                     : Ty(Ty::Unit);
  const Ty savedReturnType = returnType_;
  returnType_ = ret;
  intended_ = &intended;

  /* ---- prelude ---- */
  for (const Stmt &s : fn.prelude) {
    Expr asExpr = stmtToExpr(s);
    if (s.kind == Stmt::Let || s.kind == Stmt::Const) {
      // 函数体顶层的 Stmt 保留初值在 `s.expr`；`stmtToExpr` 在非块上下文
      // 会有意只返回初值，不能再从它取 childAt(0)。
      llvm::Value *v = emitExpr(s.expr);
      const Ty ty = s.expr.hasTy ? s.expr.ty : s.expr.ty;
      llvm::Type *lt = llvmType(ty);
      if (lt == voidTy_) continue;
      llvm::AllocaInst *slot = createEntryAlloca(lt, s.name);
      if (isText(ty)) ownSlot(slot);
      if (ty.kind == Ty::List) ownListSlot(slot);
      if (ty.kind == Ty::Collection && ty.enumName != "Iterator") ownHandleSlot(slot);
      builder_.CreateStore(ownValue(v, ty), slot);
      slots_[s.name] = slot;
      slotTy_[s.name] = ty;
      writable_.insert(s.name);
      continue;
    }
    emitExpr(asExpr);
  }

  /* ---- 分支表 ---- */
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("fn.ret"), f);
  const bool unitRet = ret.isUnit();
  llvm::AllocaInst *resSlot = nullptr;
  if (!unitRet) {
    resSlot = createEntryAlloca(llvmType(ret), "fn.result");
  }
  for (const Clause &c : fn.clauses) {
    llvm::BasicBlock *hit = llvm::BasicBlock::Create(ctx_, nextLabel("when.hit"), f);
    if (c.kind == Clause::When) {
      llvm::BasicBlock *next = llvm::BasicBlock::Create(ctx_, nextLabel("when.next"), f);
      llvm::Value *cond = emitExpr(c.cond);
      // 条件求值可能自己开块 —— 插入点要钉回「刚发完条件的那个块」。
      llvm::BasicBlock *condEnd = builder_.GetInsertBlock();
      builder_.SetInsertPoint(condEnd);
      builder_.CreateCondBr(cond, hit, next);
      builder_.SetInsertPoint(hit);
      llvm::Value *v = emitExpr(c.body);
      if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) {
        if (!unitRet) {
          llvm::Value *stored = nullptr;
          if (ret.kind == Ty::Result && c.body.ty.kind != Ty::Result) {
            stored = llvm::Constant::getNullValue(llvmType(ret));
            stored = builder_.CreateInsertValue(stored, llvm::ConstantInt::get(i8_, 0), 0);
            stored = builder_.CreateInsertValue(stored,
                coerceSlot(v, c.body.ty, *ret.err), 2);
          } else {
            stored = ownValue(coerceSlot(v, c.body.ty, ret), ret);
          }
          builder_.CreateStore(stored, resSlot);
        }
        builder_.CreateBr(end);
      }
      builder_.SetInsertPoint(next);
      continue;
    }
    // otherwise
    builder_.CreateBr(hit);
    builder_.SetInsertPoint(hit);
    llvm::Value *v = emitExpr(c.body);
    if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) {
      if (!unitRet)
        builder_.CreateStore(ownValue(coerceSlot(v, c.body.ty, ret), ret), resSlot);
      builder_.CreateBr(end);
    }
  }
  if (builder_.GetInsertBlock()->getTerminatorOrNull() == nullptr) builder_.CreateBr(end);

  builder_.SetInsertPoint(end);
  // A Text result was owned above, so the caller gets its own reference (ownText trusts
  // user calls); every let of this function dies here.
  // ponytail: Text inside a returned Result/Option/enum, call results used only as
  // temporaries, list buffers and env are still not released (memory-design.md §3.6 steps 3-4).
  releaseScopes(0);
  if (unitRet) {
    builder_.CreateRetVoid();
  } else {
    builder_.CreateRet(builder_.CreateLoad(llvmType(ret), resSlot, "ret.v"));
  }

  scope_ = std::move(savedScope);
  slots_ = std::move(savedSlots);
  slotTy_ = std::move(savedSlotTy);
  writable_ = std::move(savedWritable);
  breakStack_ = std::move(savedBreaks);
  continueStack_ = std::move(savedContinues);
  resultSlot_ = savedResultSlot;
  resultTy_ = savedResultTy;
  returnType_ = savedReturnType;
  owned_ = std::move(savedOwned);
  ownedLists_ = std::move(savedOwnedLists);
  ownedHandles_ = std::move(savedOwnedHandles);
  loopOwned_ = std::move(savedLoopOwned);
  intended_ = nullptr;
}

/* ==================================================================== */
/* 测试驱动                                                            */
/* ==================================================================== */

void Emitter::emitTestScalar(llvm::Value *payload, const Ty &inner, const char *what) {
  // example 的结果里「一个值」怎么打印。Option、Result、列表互相嵌套时都走这里。
  llvm::Function *print = mod_.getFunction("printf");
  if (inner.kind == Ty::Option) emitOptionValue(payload, inner);
  else if (inner.kind == Ty::Result) emitResultValue(payload, inner);
  else if (inner.kind == Ty::List) emitListTestValue(payload, inner, "", false);
  else if (inner.kind == Ty::Unit) builder_.CreateCall(print, {stringConstant("()")});
  else if (inner.kind == Ty::Text || inner.kind == Ty::Path)
    builder_.CreateCall(print, {stringConstant("\"%s\""), payload});
  else if (inner.kind == Ty::Bool)
    builder_.CreateCall(print, {stringConstant("%s"), builder_.CreateSelect(payload, stringConstant("true"), stringConstant("false"))});
  else if (inner.kind == Ty::Int || inner.kind == Ty::Variant || inner.kind == Ty::Payload)
    builder_.CreateCall(print, {stringConstant("%lld"), coerceSlot(payload, inner, Ty(Ty::Int))});
  else throw ThesisError(std::string("不支持打印 ") + what + " " + inner.displayName())
      .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file);
}

void Emitter::emitResultValue(llvm::Value *value, const Ty &type) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *print = mod_.getFunction("printf");
  llvm::BasicBlock *ok = llvm::BasicBlock::Create(ctx_, nextLabel("result.ok"), fn);
  llvm::BasicBlock *err = llvm::BasicBlock::Create(ctx_, nextLabel("result.err"), fn);
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("result.print.end"), fn);
  llvm::Value *tag = builder_.CreateExtractValue(value, 0);
  builder_.CreateCondBr(builder_.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), ok, err);
  builder_.SetInsertPoint(ok);
  builder_.CreateCall(print, {stringConstant("Ok(")});
  emitTestScalar(builder_.CreateExtractValue(value, 1), *type.ok, "Result payload");
  builder_.CreateCall(print, {stringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(err);
  builder_.CreateCall(print, {stringConstant("Err(")});
  emitTestScalar(builder_.CreateExtractValue(value, 2), *type.err, "Result payload");
  builder_.CreateCall(print, {stringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(end);
}

void Emitter::emitOptionValue(llvm::Value *value, const Ty &type) {
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *print = mod_.getFunction("printf");
  llvm::BasicBlock *some = llvm::BasicBlock::Create(ctx_, nextLabel("option.some"), fn);
  llvm::BasicBlock *none = llvm::BasicBlock::Create(ctx_, nextLabel("option.none"), fn);
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("option.print.end"), fn);
  llvm::Value *tag = builder_.CreateExtractValue(value, 0);
  builder_.CreateCondBr(builder_.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), some, none);
  builder_.SetInsertPoint(none);
  builder_.CreateCall(print, {stringConstant("None")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(some);
  builder_.CreateCall(print, {stringConstant("Some(")});
  llvm::Value *payload = builder_.CreateExtractValue(value, 1);
  emitTestScalar(payload, *type.element, "Option payload");
  builder_.CreateCall(print, {stringConstant(")")});
  builder_.CreateBr(end);
  builder_.SetInsertPoint(end);
}

void Emitter::emitListTestValue(llvm::Value *list, const Ty &listTy,
                                  const std::string &prefix, bool newline) {
  const Ty elem = (listTy.element && !listTy.elementUnknown) ? *listTy.element : Ty(Ty::Int);
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  llvm::Function *printfFn = mod_.getFunction("printf");
  builder_.CreateCall(printfFn, {stringConstant(prefix + "[")});
  llvm::Value *count = builder_.CreateExtractValue(list, 0, "list.print.len");
  llvm::Value *data = builder_.CreateExtractValue(list, 1, "list.print.data");
  llvm::Value *i = createEntryAlloca(i64_, "list.print.i");
  builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), i);
  llvm::BasicBlock *cond = llvm::BasicBlock::Create(ctx_, nextLabel("list.print.cond"), fn);
  llvm::BasicBlock *body = llvm::BasicBlock::Create(ctx_, nextLabel("list.print.body"), fn);
  llvm::BasicBlock *end = llvm::BasicBlock::Create(ctx_, nextLabel("list.print.end"), fn);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(cond);
  llvm::Value *iv = builder_.CreateLoad(i64_, i, "list.print.index");
  builder_.CreateCondBr(builder_.CreateICmpULT(iv, count), body, end);
  builder_.SetInsertPoint(body);
  llvm::Value *at = builder_.CreateGEP(llvmType(elem), data, iv, "list.print.at");
  llvm::Value *v = builder_.CreateLoad(llvmType(elem), at, "list.print.value");
  llvm::Value *sep = builder_.CreateSelect(builder_.CreateICmpEQ(iv, llvm::ConstantInt::get(i64_, 0)),
                                           stringConstant(""), stringConstant(", "));
  builder_.CreateCall(printfFn, {stringConstant("%s"), sep});
  if (elem.kind == Ty::Option) {
    emitOptionValue(v, elem);
  } else if (elem.kind == Ty::List) {
    emitListTestValue(v, elem, "", false);
  } else if (elem.kind == Ty::Text || elem.kind == Ty::Path) {
    builder_.CreateCall(printfFn, {stringConstant("\"%s\""), v});
  } else if (elem.kind == Ty::Bool) {
    builder_.CreateCall(printfFn, {stringConstant("%s"), builder_.CreateSelect(v, stringConstant("true"), stringConstant("false"))});
  } else if (elem.kind == Ty::Int || elem.kind == Ty::Variant || elem.kind == Ty::Payload) {
    llvm::Value *n = v;
    if (elem.kind == Ty::Variant || elem.kind == Ty::Payload) n = builder_.CreateExtractValue(v, 0);
    builder_.CreateCall(printfFn, {stringConstant("%lld"), n});
  } else {
    throw ThesisError("不支持打印 List 元素 " + elem.displayName())
        .withCode(DiagCode::ArgTypeMismatch).withFile(program_.file);
  }
  builder_.CreateStore(builder_.CreateAdd(iv, llvm::ConstantInt::get(i64_, 1)), i);
  builder_.CreateBr(cond);
  builder_.SetInsertPoint(end);
  builder_.CreateCall(printfFn, {stringConstant(newline ? "]\n" : "]")});
}

void Emitter::emitTestDriver(const std::vector<const Expr *> &calls) {
  // `thesis test` 不能逐条求值 —— 程序只能整体编译、整体运行一次。
  // 做法是往同一个 Module 里多发一个驱动:每条 example 生成
  // 「调那个函数 → printf "<下标>\t<格式串>\n"」。
  llvm::FunctionType *ft = llvm::FunctionType::get(voidTy_, {}, false);
  llvm::Function *driver =
      llvm::Function::Create(ft, llvm::GlobalValue::InternalLinkage, "__thesis_test", mod_);
  llvm::BasicBlock *entry = llvm::BasicBlock::Create(ctx_, "entry", driver);
  builder_.SetInsertPoint(entry);
  llvm::Function *printfFn = mod_.getFunction("printf");
  for (size_t i = 0; i < calls.size(); ++i) {
    const Expr &call = *calls[i];
    const Ty ty = call.hasTy ? call.ty : Ty(Ty::Unit);
    llvm::Value *v = emitExpr(call);
    std::string fmt = std::to_string(i) + "\t";
    if (ty.kind == Ty::Option) {
      builder_.CreateCall(printfFn, {stringConstant(fmt)});
      emitOptionValue(v, ty);
      builder_.CreateCall(printfFn, {stringConstant("\n")});
    } else if (ty.kind == Ty::Int || ty.kind == Ty::Variant || ty.kind == Ty::Payload) {
      fmt += "%lld\n";
      builder_.CreateCall(printfFn, {stringConstant(fmt),
                                     coerceSlot(v, ty, Ty(Ty::Int))});
    } else if (ty.kind == Ty::Bool) {
      fmt += "%s\n";
      llvm::Value *pick =
          builder_.CreateSelect(v, stringConstant("true"), stringConstant("false"));
      builder_.CreateCall(printfFn, {stringConstant(fmt), pick});
    } else if (ty.kind == Ty::Text) {
      fmt += "%s\n";
      builder_.CreateCall(printfFn, {stringConstant(fmt), v});
    } else if (ty.kind == Ty::List) {
      emitListTestValue(v, ty, fmt);
    } else if (ty.kind == Ty::Result) {
      // `Ok(2)` / `Err(0)`:标签在运行期真的存在,所以打印要带上;
      // 括号里按那一支自己的类型打印。
      builder_.CreateCall(printfFn, {stringConstant(fmt)});
      emitResultValue(v, ty);
      builder_.CreateCall(printfFn, {stringConstant("\n")});
    } else {
      fmt += "\n";
      builder_.CreateCall(printfFn, {stringConstant(fmt)});
    }
  }
  builder_.CreateRetVoid();
}

void Emitter::emitCFunctions() {
  // `@main` 是 C 的入口:用户 `fn main` 叫 `@thesis_main`,这样
  // `thesis run` 出来的 exe 和普通程序一致(退出码 0)。
  llvm::FunctionType *mainTy = llvm::FunctionType::get(i32_, {}, false);
  if (mod_.getFunction("main") != nullptr) return;
  llvm::Function *main = llvm::Function::Create(mainTy, llvm::GlobalValue::ExternalLinkage,
                                                "main", mod_);
  llvm::BasicBlock *entry = llvm::BasicBlock::Create(ctx_, "entry", main);
  llvm::IRBuilderBase::InsertPointGuard guard(builder_);
  builder_.SetInsertPoint(entry);
  llvm::Function *target = mod_.getFunction("__thesis_test");
  if (target == nullptr) {
    const std::string name = program_.entryFunction.empty() ? "main" : program_.entryFunction;
    auto entry = fns_.find(name);
    if (entry != fns_.end()) target = entry->second;
  }
  if (target != nullptr) {
    builder_.CreateCall(target, {});
  }
  builder_.CreateRet(llvm::ConstantInt::get(i32_, 0));
}

void Emitter::emitGlobalConsts() {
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
      case ExprKind::Bool:
        return llvm::ConstantInt::get(i1_, e.boolValue ? 1 : 0);
      case ExprKind::Text:
        return llvm::cast<llvm::Constant>(stringConstant(e.text));
      case ExprKind::Call: {
        const Expr &callee = e.callee();
        if (callee.kind != ExprKind::Field) break;
        const auto &layout = layoutOf(callee.childAt(0).text);
        auto *slot = llvm::cast<llvm::StructType>(slotType(callee.childAt(0).text));
        std::vector<llvm::Constant *> payload;
        for (llvm::Type *field : slot->elements()) payload.push_back(llvm::Constant::getNullValue(field));
        payload[0] = llvm::ConstantInt::get(i64_, layout.tags.at(callee.text));
        for (size_t i = 0; i < e.argCount(); ++i) {
          llvm::Constant *value = constant(e.argAt(i));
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
        return base->getAggregateElement(1u)->getAggregateElement(fieldIndex(e, layout));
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
          if (e.text == "==") return llvm::ConstantInt::get(i1_, a == b);
          if (e.text == "!=") return llvm::ConstantInt::get(i1_, a != b);
          if (e.text == "<") return llvm::ConstantInt::get(i1_, a < b);
          if (e.text == "<=") return llvm::ConstantInt::get(i1_, a <= b);
          if (e.text == ">") return llvm::ConstantInt::get(i1_, a > b);
          if (e.text == ">=") return llvm::ConstantInt::get(i1_, a >= b);
        }
        break;
      }
      case ExprKind::List: {
        if (e.children.empty()) {
          return llvm::ConstantStruct::get(listTy_, {llvm::ConstantInt::get(i64_, 0),
                                                    llvm::Constant::getNullValue(ptr_)});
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
    llvm::Type *t = llvmType(d.co.value.ty);
    if (t == voidTy_) continue;
    llvm::Constant *c = constant(d.co.value);
    auto *gv = new llvm::GlobalVariable(mod_, t, true, llvm::GlobalValue::InternalLinkage,
                                        c, d.co.name);
    gv->setAlignment(mod_.getDataLayout().getABITypeAlign(t));
    globals_[d.co.name] = gv;
  }
}

/* ==================================================================== */
/* 入口                                                                */
/* ==================================================================== */

void Emitter::run(const std::vector<const Expr *> &calls) {
  emitRuntime();
  collectEnums();
  collectFunctions();
  // 顶层 const 要在函数体之前发:引用它们的地方可能在任何函数里。
  emitGlobalConsts();
  for (const Decl &d : program_.decls) {
    if (d.kind == Decl::Fn && d.fn.typeParams.empty()) emitFunction(d.fn);
  }
  if (!calls.empty()) emitTestDriver(calls);
  emitCFunctions();
}

}  // namespace

void emitProgram(const Program &program, const Typed &typed,
                 const std::vector<const Expr *> &calls, llvm::Module &module) {
  Emitter emitter(program, typed, module);
  emitter.run(calls);
}

}  // namespace thesis
