// 把前面几段串起来:源码 → 编译 → IR → 目标文件 → 可执行文件。
//
// 和 Rust 版最大的结构差别:IR 不再是字符串,而是内存里的 `llvm::Module`。
// 所以「编译一次」的产物是一个用完即弃的模块,`compileIR` 只在真要打印时
// 才把模块序列化成文本。
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "thesis/ast.h"
#include "thesis/lexer.h"
#include "thesis/examples.h"
#include "thesis/package.h"

namespace thesis {

struct Compiled {
  std::string file;
  std::vector<std::string> lines;
  std::vector<Token> tokens;
  Program program;
  // 警告也是结构化的一条：位置、提示、以及（可选）一个能直接应用的修复。
  // 形状统一之后，JSON 输出不需要另开一路。
  std::vector<Warning> warnings;
  // 编译缓存（7.1）的输入文件清单：包入口（单文件时就是它自己）。
  // 由 `load()` 填；缓存键要覆盖全部入口及其传递 import 的字节。
  std::vector<std::filesystem::path> inputFiles;
};

/// 词法 + 语法 + 规则检查。任何一步失败都抛带位置的 `ThesisError`。
/// 到这里为止不碰类型,也不碰 LLVM。
Compiled compileFrontend(const std::string &source, const std::string &file);

/// 类型推断 + IR 生成 + 序列化成文本。不碰磁盘。
///
/// 会原地把推断出来的类型写进 AST 节点(`Expr::ty`),所以参数不是 const。
std::string compileIR(Compiled &compiled);

/// `thesis check` 的后半段:推断 + 发射 + 校验,不出码、不链接,所以不需要 clang。
///
/// `check` 和 `test` 必须拒绝同一批程序(ROADMAP.md 阶段 0)。以前 `check` 只跑推断,
/// 发射器才会发现的问题(递归枚举的布局、顶层 const 的初值、没有输出格式的 example)
/// 要等到 `test` 才报 —— 而「check 通过」本来应该意味着「能编译」。
/// `examples` 包含同一批原始调用、期望值与所属函数,和 `runExamples` 使用同一顺序。
void checkBackend(Compiled &compiled, const std::vector<ExampleSpec> &examples);

/// 类型推断 + IR 生成 + 优化 + 出 `.obj`,再交给 clang 链成可执行文件。
/// 返回可执行文件的路径。`build` 和默认的 `run` 都走这条原生路径。
///
/// `staticLink` 为真时产物用静态 CRT（ROADMAP 6.6）：`thesis build --static`
/// 的唯一差别就在这里，缓存键也随之分开（`exe` / `exe-static`）。
std::string buildExecutable(Compiled &compiled, bool staticLink = false);

/* ---------- 按包增量构建（ROADMAP 6.8） ---------- */

/// 一个包的构建结果，`build --stats` 直接打印它。
struct PackageBuildInfo {
  std::filesystem::path root;  ///< `thesis.toml` 所在目录
  std::string entry;           ///< 包入口 `.ths`
  std::string key;             ///< 包的缓存键（内容 + 依赖接口 + 全局符号集）
  bool hit = false;            ///< 命中 = 跳过这个包的 IR 生成 / 优化 / 出码
};

struct PackageBuildResult {
  std::string exe;  ///< 链好的可执行文件（缓存里，或本次构建的临时目录里）
  /// 与 `PackageGraph::entries` 同序（依赖在前，入口包在最后）。
  std::vector<PackageBuildInfo> packages;
};

/// 多包项目的按包构建：每个包单独发一个 LLVM 模块、出一个 `.obj`，最后
/// 用一次 `linkObjects` 链起来。**未变包跳过 IR 生成和出码**，直接复用缓存
/// 里的目标文件；类型推断仍然整程序跑一遍（它是前端，且泛型特化 / trait
/// 降级 / 形参收养都是全程序性质）。
///
/// 缓存键 = 包内容哈希 + 拓扑序里不晚于自己的包的接口哈希 + 全局符号集合 +
/// 编译器自检 / 平台 / 链接参数。全部包命中且整个 exe 的缓存也在时直接返回
/// 那个 exe，连链接都跳过。`THESIS_CACHE=off` 时全部当未命中（不查也不写
/// 缓存），行为和不装缓存一致。
///
/// 已知取舍（写进 specs/verifications/PHASE-6.8.md）：
///   - 跨包不内联、不删死代码：用户函数按外部链接发，每个包只认识其余包的声明；
///   - 依赖判定用「拓扑序里更早的包」近似（依赖一定更早，反过来不一定）；
///   - 接口哈希覆盖签名 / 默认值 / 枚举形状 / 常量初值 / 收养集合，函数体不进
///     接口（改了只重编自己那个包）；
///   - 每个包各自维护自己的堆类型编号区间（`EmitScope::heapBase`），入口包发
///     一张覆盖全部包的分派表。
PackageBuildResult buildExecutablePackages(Compiled &compiled, const PackageGraph &graph,
                                           bool staticLink = false);

/// `thesis run` 的执行器：进程内的 ORC JIT（ROADMAP 7.1）。
///
/// 类型推断 + IR 生成,然后把模块交给**本进程**的 LLJIT 执行。不起链接器、不起
/// clang、不起子进程——`kJitHostCommand` / IPC 那条路完全不经由这里。返回程序的
/// 退出码：`Unit`/`Ok` → 0，`Err` → 1，陷阱 → 70（入口包装负责，specs/entry-design.md §2）。
///
/// `programArgs` 是文件之后的用户参数。JIT 没有 argv[0] 可以继承，所以拿
/// `compiled.file` 当代替品；运行期会跳过 argv[0]（specs/entry-design.md §3）。
int runInJit(Compiled &compiled, const std::vector<std::string> &programArgs);

/// 跑完之后的清理:成功就把临时目录删掉,非 0 退出留着当现场。
void discardBuild(const std::string &exePath, int64_t exitCode);

/// 运行带类型的测试驱动。比较结果从独立二进制文件读取,stdout/stderr 保留为输出。
/// `examples` 必须引用原始 AST,发射器使用推断后的具体类型；不得按输出文本判等。
ExampleRun runExamples(Compiled &compiled, const std::vector<ExampleSpec> &examples,
                       bool leakCheck = false);

/// 先探一次工具链:没装 clang 是**环境问题**,不是这份程序的例子错了。
/// 命令入口在动手之前调这个,失败就直接整体退出。
void requireToolchain();

/* ---------- 编译缓存（ROADMAP 7.1 / 2.9） ---------- */

/// 编译缓存命中与否。
///
/// 缓存按「源文件字节 + 编译器版本 + 目标平台 + 链接参数 + 命令模式」算 key，
/// 命中就跳过 IR 生成和链接，直接复用上次的产物。`THESIS_CACHE=off` 整体关闭
/// （测试与排障要用）；关闭后行为与没有缓存完全一致。
///
/// 缓存目录默认在 `%LOCALAPPDATA%\thesis\cache`（POSIX 上 `$XDG_CACHE_HOME/thesis`
/// 或 `~/.cache/thesis`），可用 `THESIS_CACHE_DIR` 覆盖。目录可被 `thesis cache
/// --clear` 清空，清空后下次运行自动重建。
struct CacheStats {
  std::size_t entries = 0;
  std::uint64_t bytes = 0;
};

/// 缓存是否启用（`THESIS_CACHE=off` 时返回 false）。
bool cacheEnabled();

/// 缓存目录（不保证存在；调用方需要时自己创建）。
std::filesystem::path cacheDirectory();

/// 清空缓存目录。不存在时不报错。
void cacheClear();

/// 缓存统计：条目数与总字节数。
CacheStats cacheStats();

/// 算一个编译单元的缓存键。
///
/// `mode` 是命令模式（`run` / `test` / `build`），`leakCheck` 只对 `test` 有意义
/// （它改变测试驱动的 IR）。键覆盖 `inputFiles` 里每个文件的字节、编译器版本、
/// 平台和链接参数，任何一项变了键就变，命中就失效。
std::string cacheKeyFor(const Compiled &compiled, const std::string &mode, bool leakCheck);

/// 收集一个编译单元的全部输入文件（入口 + 传递 import），规范路径、去重。
///
/// 缓存键要覆盖每个文件的字节，所以需要这个清单。解析失败时返回已经找到的
/// 文件（入口一定在列表里）。
std::vector<std::filesystem::path> collectInputFiles(const std::filesystem::path &entry);

/// 查缓存：命中返回缓存里的产物路径，未命中返回空串。
///
/// 只在 `cacheEnabled()` 为真时查。返回的路径在缓存目录里，调用方决定怎么用
/// （直接跑，或复制到临时目录）。
std::string cacheLookup(const std::string &key);

/// 写缓存：把 `artifact` 复制进缓存目录，键为 `key`。
///
/// 只在 `cacheEnabled()` 为真时写。写失败不抛，只返回 false（缓存是优化，
/// 不是正确性依赖）。
bool cacheStore(const std::string &key, const std::filesystem::path &artifact);

}  // namespace thesis
