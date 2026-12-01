// 类型模型:thesis 的标量类型、带字段的枚举变体,以及 Result。
//
// v0.1 起有两处和 v0 不同(理由写在 INTERPRETER.md §2.4):
//
//   1. **Result 是独立类型**,不再在 resolve() 里融化成「分支 A」。
//      它记着成功和失败两个类型,运行期是 `{ i8 标签, 成功值, 失败值 }`:
//      两支各有自己带类型的位置,所以负载可以是任何类型(ROADMAP.md 阶段 1)。
//      `Ok(x)` / `Err(x)` 在上下文给出另一支之前是「半成品」(`resultPartial`),
//      半成品没有运行期表示 —— 走到发射之前必须被上下文补全。
//
//   2. **枚举变体可以带字段**。变体本身仍是一个 i64 编号(全程序唯一),但
//      「变体 + 字段」的组合(`Payload`)是第一个需要内存布局的类型:tag 加
//      n 个字。同构的负载共用同一个 LLVM 结构体类型(见 emit.cpp 的 `payloadType`)。
//
// 全标量这条不变量到此为止破了:凡是带字段的变体,IR 里就有了结构体。
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace thesis {

struct Ty {
  enum Kind {
    Unit,    ///< 没有值,不进调用约定
    Int,     ///< i64
    Float,   ///< IEEE 754 binary64 (LLVM double)
    Bool,    ///< i1
    Text,    ///< ptr,NUL 结尾
    Variant, ///< 枚举变体,本身就是编号(i64),没有字段
    Result,  ///< Result<Ok, Err>,运行期用一个 tag 加一个值(见 llvmName)
    Option,  ///< Option<T>: explicit presence tag and a typed payload
    Payload, ///< 带字段的变体实例:编号 + 字段({ i64, … })
    Sized,   ///< 定宽标量（`U8` / `I32` / `F32` …）。名字在 `enumName` 里，
                ///< 位宽与有无符号查 `sized_types.h` 的那张表。运行期就是一个
                ///< 对应宽度的标量（i8 / i32 / i64 / float），没有对象头。
    Tuple,   ///< 元组 `(Int, Text)`：运行期是**不带标签**的结构体 `{ i64, ptr }`。
                ///< 字段类型在 `fields` 里，顺序就是书写顺序。和 `Payload` 的区别
                ///< 只在「有没有变体编号」——所以相等、打印、所有权都能走同一套
                ///< 逐字段扫描。
    Closure, ///< Fn<…> -> R,运行期是 { 函数指针, 环境指针 } 两个机器字
    List,    ///< List<T>,运行期是 { 长度, 元素指针 } —— 元素在堆上连续存放
    Path,    ///< UTF-8 path represented as text at runtime
    Collection, ///< 有类型参数的可变集合；运行期为受运行时管理的句柄
    Capability, ///< 能力参数（`Console` / `Fs` / `Env` / `Clock` / `Net` / `Process`）：
                ///< 运行期是一个 `ptr` —— null 是真的 OS 能力，非 null 是假能力句柄。
                ///< 真假编码在值里而不是在编译期标志里，因为同一个函数在 example 里
                ///< 拿假值、在 `thesis run` 里拿真值（见 specs/capability-design.md §4）。
    Bytes,   ///< 任意字节序，可含 NUL（ROADMAP 2.3 / §10 第 1 条）。运行期和 `Text`
                ///< 一样是一个 `ptr`：8 字节长度 + 字节 + 结尾 NUL。和 `Text` 的差别只在
                ///< **语义**：`Text` 是合法 UTF-8，`Bytes` 什么都不保证。2.4 再给两者的
                ///< 转换（`text_bytes` / `text_from_bytes`）。
    Decimal, ///< 十进制定点数（ROADMAP 7.4）：scale 固定 4 位、i128 缩放整数。
                ///< 运行期是 `{ i64, i64 }` 两个机器字，**不产生引用计数边**——
                ///< 它是纯值，和 `Float` 同性质。表示唯一，所以 `==` 是良定义的
                ///< 等价关系，可以做 `Map` 的键（见 specs/numeric-design.md §2）。
    BigInt,  ///< 任意精度整数（ROADMAP 7.4）：运行期是一个 `ptr`，指向
                ///< `{ i64 limb 个数, i64 符号, uint32_t limbs[] }`。大小不定，只能
                ///< 上堆，所以走 1.4 的统一对象头（`THESIS_HEAP_BIGINT`）。
    FloatArray, ///< 定型数值数组（ROADMAP 7.4）：连续的 `double`。运行期是一个
                ///< `ptr`，指向 `{ i64 个数, i64 容量, double 元素[] }`
                ///< （`THESIS_HEAP_FLOATARRAY`）。元素是裸 `double`，不是装箱的
                ///< `Float`——这就是它单独存在的理由（一次遍历没有一次引用计数）。
    Resource, ///< 资源句柄（ROADMAP 6.2）：`Listener` / `Connection`。运行期是
                ///< 一个不透明 `ptr`，**不参与引用计数**，只能由 `net_close` 显式
                ///< 释放。资源是「第二类值」：可以出现在 `let`、形参、实参和 match
                ///< 绑定位置，不能作为返回值/容器元素/闭包捕获逃逸（T0475）。
                ///< 见 specs/net-design.md §1。
    Task,    ///< `Task<T>`（6.1）：`spawn` 的结果类型。运行期是一个不透明句柄
                ///< （`ptr`），不是引用计数对象——它的寿命就是创建它的函数，
                ///< 由函数出口序列 join + 销毁（concurrency-syntax-design 规则三/五）。
                ///< `element` 就是 `T`：`join` 返回它。
    ForeignHandle, ///< C 侧的不透明句柄（specs/foreign-handle-design.md）：
                ///< 运行期是一个 `ptr`，thesis 侧**不可解引用、不可比较、不可打印**。
                ///< 它不是引用计数对象，也不由运行时释放——谁分配谁释放，释放的办法
                ///< 是再把它传回一个 `extern fn`（例如 `free`）。只能裸露地出现：
                ///< `let` 绑定、形参、返回类型、实参；装进容器 / 枚举字段 / 闭包都是
                ///< `T0480`。出现在签名里就要求该函数带 `Foreign` 形参（`T0479`）。
  };

  Kind kind = Unit;

  /// Variant / Payload:枚举名。
  std::string enumName;
  /// Variant / Payload:变体名。
  std::string variantName;
  /// Payload:字段类型,顺序就是声明顺序。
  std::vector<Ty> fields;
  /// Result:成功分支的类型。
  Ty *ok = nullptr;
  /// Result:失败分支的类型。通常是枚举变体。
  Ty *err = nullptr;
  /// Closure:参数类型,顺序就是声明顺序。
  std::vector<Ty> params;
  /// Closure:返回类型。闭包的返回值不能省略,所以这里永远有值。
  std::shared_ptr<Ty> ret;
  /// List:元素类型。空列表时这个值没有意义(见 `List::element`)。
  std::shared_ptr<Ty> element;
  /// List:空列表 `[]` 还没有元素类型。它要等到上下文给出类型才能定下来,
  /// 判断相容时要认这种「半成品」—— 和 `isPlaceholderResult` 是同一类处理。
  bool elementUnknown = false;
  bool pendingArgs = false;  // Inference-only zero-argument Map/Set construction.
  /// Result:`Ok(x)` / `Err(x)` 只知道自己那一支。这时 `ok` 和 `err` 都装着 `x` 的
  /// 类型,哪一支是真的由表达式节点上的 `resultTag` 说。以前靠「两支类型相同」来认
  /// 半成品,于是声明出来的 `Result<E, E>` 和半成品分不开,也没有标签 —— 现在显式记。
  bool resultPartial = false;

  Ty() = default;
  explicit Ty(Kind k) : kind(k) {}
  ~Ty();

  Ty(const Ty &o);
  Ty &operator=(const Ty &o);
  Ty(Ty &&o) noexcept;
  Ty &operator=(Ty &&o) noexcept;

  bool isUnit() const { return kind == Unit; }
  /// 能力类型：只允许出现在形参位置，且不能逃逸（见 `CapabilityEscapes`）。
  bool isCapability() const { return kind == Capability; }
  /// 资源句柄类型（ROADMAP 6.2）：`Listener` / `Connection`。第二类值，
  /// 不逃逸出所在函数（见 `ResourceEscapes`）。
  bool isResource() const { return kind == Resource; }
  /// C 侧不透明句柄（specs/foreign-handle-design.md）。和资源句柄的区别：
  /// 它**可以**作为返回值（C 侧分配的对象能活过创建它的函数），但只能裸露出现。
  bool isForeignHandle() const { return kind == ForeignHandle; }
  /// `Channel<T>`（并发 B 期切片）：有界通道，也是资源句柄。运行期是一个
  /// 不透明指针，由创建它的函数在出口关闭并销毁。
  bool isChannel() const { return kind == Resource && enumName == "Channel"; }
  /// Collection reuses enumName for its name and fields for type arguments.
  static Ty collection(std::string name, std::vector<Ty> args);
  static bool isCollectionName(const std::string &name);

  /// 七种能力的名字。`Net` 先占住名字（6.2 才实现）。
  /// 这张表是 specs/reserved-words.md §5 的机器镜像：测试会拿它和文档逐词核对。
  static const std::vector<std::string> &capabilityNames();
  static bool isCapabilityName(const std::string &name);
  /// 能力类型。名字存在 `enumName` 里（和 Collection 同一处）。
  static Ty capability(std::string name);

  /// 资源句柄的名字：`Listener` / `Connection` / `FileReader` / `FileWriter`。
  /// 这张表同样是 specs/reserved-words.md §5 的机器镜像。
  static const std::vector<std::string> &resourceNames();
  static bool isResourceName(const std::string &name);
  /// 资源句柄类型。名字存在 `enumName` 里（和能力同一处）。
  static Ty resource(std::string name);

  static Ty sized(std::string name);
  static Ty tuple(std::vector<Ty> fields);
  static Ty variant(std::string enumName, std::string variantName);
  /// 带字段的变体实例。字段为空时退化成 `variant`(不带字段的变体就是一个编号),
  /// 这样「`-> Request` 声明 + `Request.Stop`」在签名上仍然是同一个 i64。
  static Ty variant(std::string enumName, std::string variantName, std::vector<Ty> fields);
  static Ty payload(std::string enumName, std::string variantName, std::vector<Ty> fields);
  static Ty result(Ty okTy, Ty errTy);
  /// `Ok(x)` / `Err(x)` 的半成品:只知道 `x` 的类型。
  static Ty partialResult(Ty known);
  static Ty option(Ty value);
  static Ty none();
  static Ty closure(std::vector<Ty> params, Ty ret);
  /// `List<T>`。元素类型未知时用 `elementUnknown` 标出来。
  static Ty list(Ty elem);
  /// `Task<T>`：`spawn` 的结果类型（6.1）。
  static Ty task(Ty result);
  /// `Channel<T>`：有界通道（并发 B 期切片）。`element` 是 `T`。
  static Ty channel(Ty element);
  /// `[]` —— 还没有元素类型的空列表。
  static Ty emptyList();

  /// 这个 Result 是不是「还不知道另一支是什么」的半成品(见 `resultPartial`)。
  /// 参数和返回值判断相容时只认它。
  bool isPlaceholderResult() const { return kind == Result && resultPartial; }

  /// LLVM 类型名。Payload 打印成 `{ i64, … }` 的形状摘要,只给诊断用;
  /// 真正的结构体由发射器按同构规则建(名字里带别的信息会误导)。
  const char *llvmName() const;

  /// 给错误信息用的名字。枚举级类型的 Rust 写法是 `format!("{e}.{v}")`,
  /// 变体名留空时会得到 `S.` —— 快照钉住了这个形状。
  std::string displayName() const;

  bool operator==(const Ty &o) const;
  bool operator!=(const Ty &o) const { return !(*this == o); }

 private:
  void copyResultFrom(const Ty &o);
  void freeResult();
};

}  // namespace thesis
