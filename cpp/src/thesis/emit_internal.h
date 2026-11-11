// Internal declarations and per-emission state shared by the emit_* translation units.
// Implementations stay in .cpp files; the public entry point remains in emit.h.
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/IRBuilder.h"

#include "thesis/emit.h"

namespace thesis::emit_detail {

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
  Emitter(const Program &program, const Typed &typed, llvm::Module &module);

  void run(const std::vector<ExampleSpec> &examples, const std::string &testResultPath);

 private:
  /* ---------- 模块级 ---------- */

  void emitRuntime();
  void collectEnums();
  void emitGlobalConsts();
  void collectFunctions();
  size_t functionIndex(const std::string &name) const;
  void emitFunction(const FnDecl &fn);
  void emitTestDriver(const std::vector<ExampleSpec> &examples, const std::string &testResultPath);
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

  // Semantic keys distinguish types with identical LLVM representations.
  std::string valueTypeKey(const Ty &type) const;
  bool valueComparable(const Ty &type);
  llvm::Function *equalityFor(const Ty &type);
  llvm::GlobalVariable *valueDescriptor(const Ty &type);
  llvm::Function *valueOwnershipFor(const Ty &type, bool retain);
  llvm::Function *valuePrinterFor(const Ty &type);
  std::string enumDisplayName(const Ty &type) const;
  static bool usesBoxedCollection(const Ty &type);
  llvm::Value *emitBoxedBuiltin(const Expr &e, const std::string &name);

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
  std::map<std::string, llvm::Function *> equalityFns_;
  std::map<std::string, llvm::GlobalVariable *> valueDescriptors_;
  std::map<std::string, llvm::Function *> valueRetains_;
  std::map<std::string, llvm::Function *> valueReleases_;
  std::map<std::string, llvm::Function *> valuePrinters_;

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

}  // namespace thesis::emit_detail
