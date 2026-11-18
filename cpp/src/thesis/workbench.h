// ROADMAP 7.3 的交互环境：以 example 为中心，不做 REPL。
//
// 设计稿：specs/example-workbench-design.md。这里只留结论。
//
// 两条命令共用本文件：
//   `thesis workbench <文件>`  —— 常驻、监听、只重跑受影响的 example
//   `thesis example add <文件> <函数> "<调用>" [<期望值>]` —— 一键存成 example
//
// 关键约束：**不写 `.obj`、不起链接器**。`thesis test` 单文件 620–730 ms 里
// 有六百多毫秒花在出目标文件 + clang 链接 + 起子进程上；这一层改走进程内
// ORC JIT（7.1 的 `JitSession`），把那条路整个跳过。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "thesis/examples.h"
#include "thesis/run.h"

namespace thesis {

/// 一个文件里顶层函数（含 `impl` 方法）的形状摘要。
///
/// `digest` 只看**语义**：签名 + example + prelude + clause，加每个表达式节点
/// 推断出来的具体类型。注释、空行、缩进不进摘要 —— 只改注释不会触发重跑。
struct WorkbenchFunction {
  std::string name;        ///< 源码拼写（`F0123` 之类的特化名字不出现）
  std::string key;         ///< 前后两份里配对用的身份（优先 `canonicalIdentity`）
  uint64_t digest = 0;     ///< 语义摘要（FNV-1a 64）
  size_t line = 0;         ///< 1 起：`fn` 那一行
  size_t contentEnd = 0;   ///< 1 起：该函数自己 AST 节点里的最大行号
  size_t exampleCount = 0; ///< 名下 example 条数
  /// 正文里出现过的名字（`Ident` 的解析名与源码拼写，排序去重）。
  /// 「调用者」这个关系就是靠它算的 —— 被调函数改了，调用它的函数也要重跑。
  std::vector<std::string> refers;
};

/// 按 `program.decls` 顺序列出函数形状。`compiled` 必须**已经推断过类型**
/// （摘要里要带具体类型）。
std::vector<WorkbenchFunction> workbenchFunctions(Compiled &compiled);

/// 「相关的 example」是哪一批 —— 7.3 验收①的口径，实现与测试都按它走。
struct AffectedPlan {
  /// 第一次编译：文件里全部 example 都要跑。
  bool first = false;
  /// **函数行区间之外**的字节变了（顶层 const / enum / import / extern / trait）：
  /// 保守起见重跑全部。
  bool globalChanged = false;
  /// `true` 时重跑文件里全部 example（`first` 或 `globalChanged`）。
  bool all = false;
  /// 否则只重跑这些函数名下的 example，顺序同 `after`。
  std::vector<std::string> functions;
  /// `changed` 是本轮**摘要变了**的函数（`functions` 是它沿调用者关系的闭包）。
  std::vector<std::string> changed;

  bool empty() const { return !all && functions.empty(); }
  /// 这一轮要重跑的函数名（`all` 时为全部，由调用方填）。
  bool reruns(const std::string &fn) const;
};

/// 比较前后两份编译结果，算出要重跑哪些 example。
///
/// `before` 为空表示第一次编译。`beforeSource` / `afterSource` 用来算
/// 「函数行区间之外的字节」，那条路一旦变了就 `globalChanged = true`。
AffectedPlan affectedExamples(const std::vector<WorkbenchFunction> &before,
                              const std::vector<WorkbenchFunction> &after,
                              const std::string &beforeSource,
                              const std::string &afterSource);

/// 进程内跑 example 的结果。`totalMs` 含发 IR + JIT 出机器码 + 执行 + 读报告。
struct InProcessRun {
  std::vector<ExampleResult> results;
  double totalMs = 0.0;
};

/// 用进程内 ORC JIT 跑 `examples`，不落 `.obj`、不调 clang、不起子进程。
/// `examples` 必须指向 `compiled.program` 里的原始 AST 节点。
InProcessRun runExamplesInProcess(Compiled &compiled,
                                  const std::vector<ExampleSpec> &examples);

/// 「试一条调用」：拿到的显示值就是可以写进源码的期望值。
struct ProbeResult {
  std::string display;   ///< 真实返回值的显示文本
  std::string typeName;  ///< 具体返回类型（给人看）
};

/// 试一次调用。`callText` 是源码形态的一次调用（`greet("Ada")`）。
///
/// `functionName` 决定占位期望值怎么来的：它已有的 example 里随便借一条
/// （同一个函数的 example 返回类型相同，所以任何类型都通用）；一条都没有时
/// 按推断出的具体类型现造一个同型常量。
ProbeResult probeCall(Compiled &compiled, const std::string &functionName,
                      const std::string &callText);

/// 把 `example <调用> => <期望值>` 插到 `<函数>` 的 `intent` 之后。
///
/// 返回新源码（行尾风格跟随原文件）；`insertedLine` 非空时写回插入的行号（1 起）。
/// 找不到函数、或调用/期望值解析不了时抛 `ThesisError`。
std::string insertExample(const std::string &source, const Compiled &compiled,
                          const std::string &functionName, const std::string &callText,
                          const std::string &expectedText, size_t *insertedLine = nullptr);

}  // namespace thesis