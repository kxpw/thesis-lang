// Internal declarations and per-emission state shared by the emit_* translation units.
// Implementations stay in .cpp files; the public entry point remains in emit.h.
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/IR/DIBuilder.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/IRBuilder.h"

#include "thesis/emit.h"
#include "../../runtime/numeric_ops.h"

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

/// 一个 `extern fn`（4.1 调 C 库）在 IR 里的形态：C 侧符号名 + 已经声明好的
/// 外部函数。`Foreign` 形参不进 C 的调用约定，所以声明的参数类型从第二个形参起算。
struct ExternalFn {
  /// `symbol "crc32"` 里的 C 符号名（缺省就是 thesis 函数名）。
  std::string symbol;
  llvm::Function *fn = nullptr;
};

enum class Ownership { Trivial, Immortal, Borrowed, OwnedTemp };
using TempId = size_t;
struct EmitValue {
  llvm::Value *ir = nullptr;
  Ty type;
  Ownership ownership = Ownership::Trivial;
  TempId root = 0;
  bool stable = false;
};
struct OwnedRoot {
  llvm::AllocaInst *slot = nullptr;
  llvm::AllocaInst *active = nullptr;
  Ty type;
  size_t frame = 0;
};
struct ScopeFrame {
  std::vector<TempId> roots;
  bool temporary = false;
  bool releases = false;
  std::vector<llvm::AllocaInst *> networkResources;
};
struct EvalFrame { std::optional<EmitValue> result; };
struct AssignmentTransfer {
  const Expr *update = nullptr;
  llvm::AllocaInst *slot = nullptr;
  TempId root = 0;
};

class Emitter {
 public:
  Emitter(const Program &program, const Typed &typed, llvm::Module &module,
          const EmitScope *scope = nullptr);

  void run(const std::vector<ExampleSpec> &examples, const std::string &testResultPath, bool leakCheck);

 private:
  /* ---------- 模块级 ---------- */

  void emitRuntime();
  void collectEnums();
  void collectExternals();
  void emitGlobalConsts();
  void collectFunctions();
  void collectCallGraph();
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
  /// 当前正在发射的表达式所在行（标准 ⑤：后端诊断也要有源码行）。
  /// 1 起，永远 > 0；`emitValue` 进来一个表达式就更新它。
  size_t currentLine_ = 1;
  /// 正在发射的函数名（陷阱消息用）；用户可见名与 cli 同一规则。
  std::string currentFunction_;
  /// 当前函数是否可能回到自己：它在调用图上真的处在环里（SCC 大小 > 1，
  /// 或自环）。不在环上的函数永远不探栈——每函数都探会改变所有函数的 IR 形状。
  std::set<std::string> inCycle_;
  /// 每个函数所属的 SCC 编号（只用来回答「两个函数在不在同一个环上」）。
  /// 键是内部名（`d.fn.name`），不是展示用的 `currentFunction_`。
  std::map<std::string, size_t> sccOf_;
  std::string currentFnKey_;
  /// 正在发射的 LLVM 函数；直接递归的调用点靠它识别（栈探针）。
  llvm::Function *currentLlvmFn_ = nullptr;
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
  /// 能不能做 Map 的键 / Set 的元素：可比较、且里面没有 Float（`emit_hash.cpp`）。
  bool valueHashable(const Ty &type);
  /// 与 `equalityFor` 逐项对应的结构哈希：相等的值一定同值。
  llvm::Function *hashFor(const Ty &type);
  /// `hashed` 只在集合的键/值位置为真：描述符多带一个 `hash` 回调。别处
  /// （example 报告、`Err` 打印）用不到它，不为它多发一个函数。
  llvm::GlobalVariable *valueDescriptor(const Ty &type, bool hashed = false);
  llvm::Function *valueOwnershipFor(const Ty &type, bool retain);
  llvm::Function *valuePrinterFor(const Ty &type);
  /// 6.4 派生：`derive Eq` / `derive Show` 生成的方法没有 AST 函数体，
  /// 这里按结构直接发：Eq 转调 `equalityFor`（和 `==` 同一套），Show 转调
  /// `valuePrinterFor`（和 example 报告同一个渲染器），结果收成 `Text`。
  void emitDerivedFunction(const FnDecl &fn);
  std::string enumDisplayName(const Ty &type) const;
  llvm::Value *emitBoxedBuiltin(const Expr &e, const std::string &name);
  llvm::GlobalVariable *collectionDescriptor(const Ty &type);
  llvm::Constant *emptyCollection(const Ty &type);
  llvm::AllocaInst *valueAddress(const EmitValue &value, const std::string &name);
  llvm::Value *takeUpdateSource(const Expr &call, const EmitValue &source);
  static bool isCollectionUpdate(const Expr &e);

  /* ---------- 最后使用转移（ROADMAP 2.10） ---------- */

  /// 一次读的捐赠者：可写绑定的槽 root，或者本函数收养的形参 root。
  /// 闭包捕获没有槽也没有 root，返回 0（退回避让）。
  TempId donorRoot(const std::string &name) const;
  /// 这个表达式是可转移读、且捐赠者确实拥有一份引用时，返回它的 root。
  TempId movableDonor(const Expr &e) const;
  /// 把捐赠者的那一份引用交出去：槽清空、`active` 清零，于是作用域退出与
  /// 后续赋值的 `dropValue(old)` 都不会再释放它。这正是三元组的第三项。
  void takeDonor(TempId root);
  /// 实参位置（被调方形参已收养）：交出一份真正属于被调方的引用。
  llvm::Value *handOverArgument(const Expr &e);

  /* ---------- 表达式 ---------- */

  /// `match` 的被匹配值是不是「本函数的按值形参」：是的话 match 只要借它，
  /// 不必再拷一份（见 `emitMatch`）。
  bool borrowableMatchSubject(const Expr &e) const;
  llvm::Value *emitExpr(const Expr &e);
  llvm::Value *emitExprRaw(const Expr &e);
  EmitValue emitValue(const Expr &e);
  EmitValue emitArgument(const Expr &e);
  llvm::Value *emitCallRaw(const Expr &e);
  llvm::Value *emitFloatBuiltin(const Expr &e, const std::string &name);
  /// ROADMAP 7.4 的三个数值类型的全部内建（`emit_numeric.cpp`）。
  llvm::Value *emitNumericBuiltin(const Expr &e, const std::string &name);
  /// ROADMAP 2.4 的文本算法（`emit_text.cpp`）。
  llvm::Value *emitTextOp(const Expr &e, const std::string &name);
  /// 位运算内建（`int_and` 等）。实现在 `emit_bit.cpp`。
  llvm::Value *emitBitOp(const Expr &e, const std::string &name);
  /// 定宽类型的转换内建（`u8_from_int` 等）。实现在 `emit_sized.cpp`。
  llvm::Value *emitSizedConversion(const Expr &e, const std::string &name);
  /// `Some(载荷)` / `None` 组成 `Option<T>`。
  llvm::Value *wrapOptionValue(llvm::Value *condition, llvm::Value *payload,
                               const Ty &resultType, const char *label);
  /// ROADMAP 2.5 的列表与映射算法（`emit_list_ops.cpp`）。
  llvm::Value *emitListOp(const Expr &e, const std::string &name);
  /// 线性时间正则的三个内建（`emit_regex.cpp`）。
  llvm::Value *emitRegex(const Expr &e, const std::string &name);
  llvm::Value *emitRegexResult(const Expr &e, llvm::Value *invalid, llvm::Value *atSlot,
                               llvm::Value *pattern, const std::string &label, llvm::Value *ok);
  llvm::Value *emitRegexMatchResult(const Expr &e);
  llvm::Value *emitRegexFindResult(const Expr &e);
  llvm::Value *emitRegexReplaceResult(const Expr &e);
  /// Mature gzip/zstd/crypto value operations with typed Result errors.
  llvm::Value *emitServiceBuiltin(const Expr &e, const std::string &name);
  /// `Result<Text, TextError>` 的组装（`emit_text.cpp`）。
  llvm::Value *emitTextErrorResult(const Expr &e, llvm::Value *payload, llvm::Value *atSlot,
                                   const std::string &label);
  llvm::Constant *foldFloatBinary(const std::string &op, llvm::Constant *left, llvm::Constant *right);
  llvm::Constant *foldFloatCall(const Expr &e, llvm::Constant *argument);
  /// ROADMAP 7.4：`Decimal` 常量的编译期值（`emit_numeric_const.cpp`）。
  /// 返回缩放整数；算不出来时 `nullopt`（调用方给一条诊断，不是崩溃）。
  std::optional<thesis_runtime::numeric::Int128> foldDecimalConstant(const Expr &e);
  bool needsRc(const Ty &type) const;
  llvm::Value *ownedResult(llvm::Value *value, const Ty &type);
  llvm::Value *borrowedResult(llvm::Value *value, const Ty &type, bool stable = false);
  llvm::Value *immortalResult(llvm::Value *value, const Ty &type);
  llvm::Value *publish(const EmitValue &value);
  EmitValue trackOwned(llvm::Value *value, const Ty &type);
  llvm::Value *take(const EmitValue &value);
  llvm::Value *copyValue(llvm::Value *value, const Ty &type);
  void dropValue(llvm::Value *value, const Ty &type);
  size_t beginLifetime(bool temporary = false);
  /// Register a new network handle in its evaluation or designated binding frame.
  void registerNetworkResource(const Expr &expression, llvm::Value *handle);
  /// Emit an initializer with resource-producing result paths owned by its binding.
  EmitValue emitBindingInitializer(const Expr &expression);
  void endLifetime();
  void unwindLifetimes(size_t from);
  TempId registerRoot(llvm::AllocaInst *slot, const Ty &type, size_t frame);
  TempId createJoinRoot(const Ty &type);
  void storeRoot(TempId root, const EmitValue &value);
  EmitValue loadRoot(TempId root);
  void storeOwned(llvm::AllocaInst *slot, const Ty &type, const EmitValue &value);
  void registerOwnedSlot(llvm::AllocaInst *slot, const Ty &type);
  void cleanupRoots(const ScopeFrame &frame);
  llvm::Value *prepareReturn(const EmitValue &value, const Ty &type);
  void noteReleaseEffect();
  llvm::Value *listCount(llvm::Value *list);
  // `CollectionPayload::count` 的偏移。emit_collections.cpp 的 `emptyCollection`
  // 已经按 runtime/collections.h 的字段顺序逐位构造这份布局，所以这里读同一个
  // 偏移不算新增耦合。字段序（64 位平台上）：kind 0, keyType 8, valueType 16,
  // entries 24, index 32, count 40。
  static constexpr uint64_t kCollectionCountOffset = 40;
  llvm::Value *collectionCount(llvm::Value *collection);
  llvm::Value *listData(llvm::Value *list);
  llvm::Value *listAt(llvm::Value *list, llvm::Type *element, llvm::Value *index);
  void setListCount(llvm::Value *list, llvm::Value *count);
  llvm::Constant *emptyListConstant();
  llvm::Constant *rawStringConstant(const std::string &text);
  /// 产物里嵌的源文件名（陷阱位置 / 调用链帧 / FFI 入口帧 / 闭包帧共用）。
  ///
  /// 用 `Program::emitFile`（相对项目根、和构建目录无关）而不是 `Program::file`
  /// （诊断用的绝对路径）：后者一旦进 IR 就会被链进 exe，同一份源码在不同
  /// checkout 路径下产出的产物字节就不同了。字段没填时退回 `file`，行为和
  /// 加这个字段之前完全一致。
  const std::string &embeddedFile() const {
    return program_.emitFile.empty() ? program_.file : program_.emitFile;
  }
  llvm::Value *textData(llvm::Value *text);
  llvm::Function *valueVisitFor(const Ty &type);
  llvm::Function *rcVisitor(bool retain);
  unsigned listHeapType(const Ty &element);
  unsigned environmentHeapType(const std::vector<Ty> &captures);
  bool boxedField(const std::string &enumName, const std::string &variant, size_t index) const;
  llvm::Type *fieldStorageType(const std::string &enumName, const std::string &variant, size_t index);
  llvm::Value *fieldValue(llvm::IRBuilder<> &out, llvm::Value *value,
                          const std::string &enumName, const std::string &variant, size_t index);
  llvm::Value *fieldAddress(llvm::IRBuilder<> &out, llvm::Value *address,
                            const std::string &enumName, const std::string &variant, size_t index);
  unsigned boxHeapType(const Ty &type);
  llvm::Value *boxValue(const EmitValue &value);
  llvm::Constant *boxConstant(llvm::Constant *value, const Ty &type);
  llvm::Constant *unboxConstant(llvm::Constant *value) const;
  void emitModuleTypes();
  llvm::Value *emitIdentValue(const Expr &e);
  llvm::Value *emitBinary(const Expr &e);
  llvm::Value *emitUnary(const Expr &e);
  llvm::Value *emitCall(const Expr &e);
  llvm::Value *emitFunctionCall(const Expr &e, llvm::Function *fn);
  /// `extern fn` 的调用发射（4.1）：把跨界的实参映射成 C 的表示，跳过 `Foreign` 形参。
  llvm::Value *emitExternalCall(const Expr &e, const ExternalFn &ext);
  llvm::Value *emitBuiltin(const Expr &e, const std::string &name);
  /// `fs_*` 的 `Result<…, IoError>` 发射：五个函数只用参数表和目标类型区分，
  /// 所以归一到一个地方 —— 否则就是五份不可能一致的 PHI 拼装。
  llvm::Value *emitFsResult(const Expr &e, const std::string &name);
  /// 流式文件 I/O（`emit_fs_stream.cpp`）：文件句柄的打开/读块/读行/写块/关闭，
  /// 以及 `fs_remove` / `fs_rename` / `fs_mkdir` / `fs_stat`。
  llvm::Value *emitFsStream(const Expr &e, const std::string &name);
  /// ROADMAP 4.5（`emit_stdlib2.cpp`）：`run_process` 的
  /// `Result<ProcessOutput, ProcessError>` 组装，以及假 `Process` 的两个构造器。
  llvm::Value *emitProcessResult(const Expr &e);
  llvm::Value *emitFakeProcess(const Expr &e, const std::string &name);
  /// ROADMAP 4.5：时钟的四个内建（`now_seconds` / `now_millis` / `sleep_seconds` /
  /// `format_time`）与假时钟的构造器。
  llvm::Value *emitClockBuiltin(const Expr &e, const std::string &name);
  llvm::Value *emitClockFormat(const Expr &e);
  /// ROADMAP 6.2（`emit_net.cpp`）：七个 `net_*` 的 `Result<…, NetError>` 组装
  /// （`net_close` 没有 Result），以及四个假 `Net` 构造器。
  llvm::Value *emitNetBuiltin(const Expr &e, const std::string &name);
  llvm::Value *emitFakeNet(const Expr &e, const std::string &name);
  /// 6.2 之后的 HTTP 客户端（`emit_http.cpp`）：`http_get` / `http_post` 的
  /// `Result<HttpResponse, HttpError>` 组装，以及假网络的第三个构造器
  /// `fake_net_response`（接口形状见 specs/stdlib2-design.md §4）。
  llvm::Value *emitHttpBuiltin(const Expr &e, const std::string &name);
  /// Emits the scoped server callback and its Result<Int, NetError> bridge.
  llvm::Value *emitHttpServe(const Expr &e);
  /// ROADMAP 7.6（`emit_automation.cpp`）：路径匹配是**纯**内建（两个 Text 进、
  /// Bool 出，不碰外部世界）；`env_get(env, name)` 与假 `Env` 的两个构造器
  /// 走能力那一侧。设计见 specs/automation-design.md §2 / §3。
  llvm::Value *emitPathMatch(const Expr &e);
  llvm::Value *emitEnvGet(const Expr &e);
  llvm::Value *emitFakeEnv(const Expr &e, const std::string &name);
  /// 装一个单字段变体（`emit_stdlib2.cpp`）：`{ i64 编号, 负载槽 }`。
  llvm::Value *variantFor(const std::string &enumName, const std::string &variant,
                          llvm::Value *value, unsigned lane);
  /// `fprintf(stderr, fmt, 一个参数)`：给 `eprintln` 用。
  void emitFprintfStderr(const std::string &format, llvm::Value *argument);
  llvm::Value *emitCtor(const Expr &e, bool isOk);
  llvm::Value *emitField(const Expr &e);
  llvm::Value *emitProj(const Expr &e);
  llvm::Value *emitList(const Expr &e);
  llvm::Value *emitTemplate(const Expr &e);
  llvm::Value *emitWhen(const Expr &e);
  llvm::Value *emitMatch(const Expr &e);
  llvm::Value *emitClosure(const Expr &e);
  void emitAssign(const Expr &e);
  void emitBind(const Expr &e);

  /* ---------- 6.1 结构化并发（emit_tasks.cpp） ---------- */

  /// `spawn 调用`：把实参按值拷进堆上的上下文，标共享，启动一个线程。
  /// 返回值是不透明句柄（`Task<T>`）。
  llvm::Value *emitSpawn(const Expr &e);
  /// `join(句柄)`：等待任务结束，取回结果的一份引用。
  llvm::Value *emitJoin(const Expr &e);
  /// `join_until(句柄, clock, 截止毫秒)`：等到结束（`Some`）或到点（`None`）。
  /// 到点之前运行期会置取消位并等任务真的收尾，边界见运行期 `task.h`。
  llvm::Value *emitJoinUntil(const Expr &e);
  /// `channel::<T>(容量)` / `send` / `recv` / `close`（并发 B 期切片）。
  llvm::Value *emitChannelNew(const Expr &e);
  llvm::Value *emitChannelSend(const Expr &e);
  llvm::Value *emitChannelRecv(const Expr &e);
  llvm::Value *emitChannelClose(const Expr &e);
  /// 通道里元素类型的一份「原地释放」函数（`void(ptr)`）：`thesis_channel_destroy`
  /// 对缓冲里残留的值逐个调用它。元素不需要 RC 时返回 null。
  llvm::Function *channelDropFor(const Ty &element);
  std::map<std::string, llvm::Function *> channelDrops_;
  /// 每条托管边调一次 `thesis_share` 的 visitor（`__thesis_edge_share`）。
  llvm::Function *shareVisitor();
  /// 把一个值（地址）的对象图标成共享。
  void markShared(llvm::Value *address, const Ty &type);
  /// 某个 `spawn` 结点的工作线程入口 thunk。
  llvm::Function *taskBodyFor(const Expr &spawn);
  /// 某个 `spawn` 结点的缓存结果析构（没有托管结果时返回 null）。
  llvm::Function *taskResultDropFor(const Expr &spawn);
  std::map<const Expr *, llvm::Function *> taskBodies_;
  std::map<const Expr *, llvm::Function *> taskDrops_;
  llvm::Function *shareVisitor_ = nullptr;
  size_t taskCounter_ = 0;
  /// 当前函数里由 `spawn` 绑出来的任务句柄槽 → 句柄销毁时的结果析构函数。
  /// 句柄的寿命就是函数体：出口逐条 `thesis_task_destroy`（规则三/五）。
  std::vector<std::pair<llvm::AllocaInst *, llvm::Function *>> taskHandleSlots_;
  /// 当前函数里由 `channel(...)` 绑出来的通道槽（类型是 `Channel<T>`）。
  /// 寿命同样等于函数体：出口先 `close` 再 `thesis_channel_destroy`
  /// （规则九：只有创建它的函数能关）。
  std::vector<std::pair<llvm::AllocaInst *, Ty>> channelSlots_;

  /* ---------- 语句与循环 ---------- */

  void emitBlock(const Expr &block);
  void emitLoop(const Expr &e);
  void emitWhile(const Expr &e);
  void emitFor(const Expr &e);
  void emitStmt(const Expr &e);

  /* ---------- 辅助 ---------- */

  /// 闭包 thunk 和普通函数共用它,区别只在参数怎么进作用域。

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
  llvm::Function *runtimeFn(const std::string &name, llvm::FunctionType *type);

  [[noreturn]] void bug(const std::string &what) const;

  const Program &program_;
  const Typed &typed_;
  llvm::Module &mod_;
  llvm::LLVMContext &ctx_;
  /// 6.8 按包发射的边界；空表示单模块（旧）路径。
  /// 注意名字不能叫 `scope_`：那是函数体内的名字作用域表（见 emit_calls.cpp）。
  const EmitScope *package_ = nullptr;
  llvm::IRBuilder<> builder_{ctx_};

  llvm::Type *i64_ = nullptr;
  llvm::Type *doubleTy_ = nullptr;
  llvm::Type *i1_ = nullptr;
  llvm::Type *i8_ = nullptr;
  llvm::Type *i32_ = nullptr;
  llvm::Type *ptr_ = nullptr;
  llvm::Type *voidTy_ = nullptr;
  llvm::Type *listTy_ = nullptr;
  /// `Decimal` 的运行期形状 `{ i64, i64 }`（ROADMAP 7.4）。和 `runtime/numeric.h`
  /// 的 `ThesisDecimal` 一字不差，所以原语之间直接按值传。
  llvm::StructType *decimalTy_ = nullptr;
  llvm::StructType *closureTy_ = nullptr;

  std::map<std::string, EnumLayout> enums_;
  /// P0-4：DWARF 调试信息（`THESIS_DEBUG_INFO` 开着时才有内容）。
  ///
  /// 三件事：每个用户函数一份 `DISubprogram`，每条指令挂一个 `DILocation`，
  /// 每个本地 `let` 槽位一条 `dbg.declare`，`lldb` 的 `frame variable` 才有值。
  /// 作用域只到函数级（不给每个块建 `DILexicalBlock`）：变量在块外也能看到，
  /// 但断点、单步、看值都对。形参不进 DWARF —— 它们大多是 SSA 值而不是槽位。
  bool debugInfo_ = false;
  std::unique_ptr<llvm::DIBuilder> diBuilder_;
  llvm::DICompileUnit *diUnit_ = nullptr;
  llvm::DIFile *diFile_ = nullptr;
  std::map<const llvm::Function *, llvm::DISubprogram *> diSubprograms_;
  /// DIType 按源码类型名缓存：同一个类型重复声明只会让 DWARF 变胖。
  std::map<std::string, llvm::DIType *> diTypes_;
  llvm::DIType *diType(const Ty &type);
  /// 给一个本地槽位挂 `DILocalVariable` + `dbg.declare`。
  void declareLocal(const std::string &name, llvm::AllocaInst *slot, const Ty &type,
                    size_t line);
  void initDebugInfo();
  void finalizeDebugInfo();
  /// 给一个已经建好的 IR 函数挂上 `DISubprogram`（同一个函数只挂一次）。
  void attachSubprogram(llvm::Function *function, const std::string &name, size_t line);
  /// 把当前插入点之后生成的指令标成源码 `line` 行。
  void setDebugLoc(size_t line);

  // P0-3：derive Json（`emit_json.cpp`）。每个复合类型一份编码函数；标量内联。
  std::map<std::string, llvm::Function *> jsonEncoders_;
  llvm::Function *jsonEncodeFor(const Ty &type);
  void emitJsonEncodeBody(const Ty &type, llvm::Value *slot, llvm::Value *sink);
  void emitJsonEncodeValue(const Ty &type, llvm::Value *slot, llvm::Value *sink);
  std::vector<std::string> jsonFieldNames(const std::string &enumName, const std::string &variant);
  // 解码：`json_decode::<T>(text)`。每个复合类型一份 `i32(ptr 节点, ptr 输出, ptr 错误上下文)`。
  std::map<std::string, llvm::Function *> jsonDecoders_;
  llvm::Function *jsonDecodeFor(const Ty &type);
  void emitJsonDecodeBody(const Ty &type, llvm::Function *fn);
  llvm::Value *emitJsonDecodeCall(const Ty &type, llvm::Value *node, llvm::Value *slot,
                                  llvm::Value *context);
  llvm::Value *emitJsonDecode(const Expr &e);
  llvm::StructType *jsonErrorContextType();

  /// 用户函数名 → IR 函数(名字已经过 `llvmName`)。
  std::map<std::string, llvm::Function *> fns_;
  /// `extern fn` 名 → 外部 C 符号的声明（4.1 调 C 库）。
  std::map<std::string, ExternalFn> externalFns_;
  /// 顶层 `const` 名 → 全局变量。
  std::map<std::string, llvm::GlobalVariable *> globals_;
  /// 闭包节点地址 → 已经发过的 thunk。同一份源码里的同一个闭包节点只发一次,
  /// 否则模块里会出现两个同名 thunk。
  std::map<const Expr *, llvm::Function *> thunks_;
  std::map<std::string, llvm::Function *> runtimeFns_;
  std::map<std::string, llvm::Type *> slotCache_;
  std::map<std::string, llvm::Constant *> stringPool_;
  std::map<std::string, llvm::Function *> equalityFns_;
  std::map<std::string, llvm::Function *> hashFns_;
  std::map<std::string, llvm::GlobalVariable *> valueDescriptors_;
  std::map<std::string, llvm::GlobalVariable *> collectionDescriptors_;
  std::map<std::string, llvm::Constant *> emptyCollections_;
  std::map<std::string, llvm::Function *> valueRetains_;
  std::map<std::string, llvm::Function *> valueReleases_;
  std::map<std::string, llvm::Function *> valuePrinters_;
  std::map<std::string, llvm::Function *> valueVisits_;
  std::map<std::string, unsigned> heapTypeIds_;
  std::vector<llvm::GlobalVariable *> heapTypes_;
  std::map<llvm::Constant *, llvm::Constant *> constantBoxValues_;
  llvm::Function *retainVisitor_ = nullptr;
  llvm::Function *releaseVisitor_ = nullptr;
  llvm::Constant *emptyList_ = nullptr;
  std::map<std::string, llvm::Constant *> rawStringPool_;
  std::map<TempId, OwnedRoot> roots_;
  std::vector<ScopeFrame> lifetimeFrames_;
  std::unordered_map<const Expr *, size_t> resourceOwnerFrames_;
  std::vector<EvalFrame> evalFrames_;
  std::map<llvm::AllocaInst *, TempId> ownedSlots_;
  TempId nextRoot_ = 1;
  bool leakCheck_ = false;
  /// 程序里出现过 `spawn`：函数入口 + 循环回边要发 `thesis_safepoint`（6.3）。
  bool tasksUsed_ = false;
  /// 每个函数的回边采样计数器（入口块里的 i32 槽，惰性创建并初始化为 0）。
  /// 按 `llvm::Function*` 存：闭包 thunk / 任务入口是**另外的函数**，发射期
  /// 来回切换，用一个成员变量会拿到别的函数里的 alloca。
  std::map<llvm::Function *, llvm::AllocaInst *> safepointCounters_;

  /// 函数入口的安全点：每次调用都查一次（递归不让出也靠它）。
  void emitFunctionSafepoint();
  /// 循环回边的安全点：**采样**，每 kSafepointStride 次回边查一次。
  /// 逐次调用实测把纯循环拖慢 26%（超过 §4 的 2% 门），采样把它压回噪声级。
  void emitBackedgeSafepoint();
  AssignmentTransfer assignmentTransfer_;
  /// 当前函数的可转移读（`last_use.h` 的 `movableReads`）。
  std::set<const Expr *> movableReads_;
  /// 当前函数收养的形参名 → 拥有其引用的 root（帧退出时释放）。
  std::map<std::string, TempId> paramRoots_;
  /// 全程序收养的形参：`(函数 IR 名, 形参下标)`（`last_use.h` 的 `ownedParams`）。
  std::set<std::pair<std::string, size_t>> adoptedParams_;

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
  // Cleanup frame depths for continue and break.
  std::vector<size_t> loopOwned_;
  std::vector<size_t> breakOwned_;
  std::vector<llvm::BasicBlock *> breakStack_;
  std::vector<llvm::BasicBlock *> continueStack_;
  std::vector<std::string> labelStack_;
  size_t labelCounter_ = 0;
  size_t closureCounter_ = 0;
  size_t stringCounter_ = 0;
  /// 正在发的是不是一个用户函数的函数体（闭包 thunk 用它判断要不要挂到外层名下）。
  bool emittingFunctionBody_ = false;
  Ty returnType_;
};

}  // namespace thesis::emit_detail