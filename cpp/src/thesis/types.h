// 类型推断:把每个表达式钉到一个机器类型。
//
// 解释器可以让值自己知道类型,编译到 LLVM 不行:每条指令的位宽必须固定。
// 所以在发射之前先推一遍。
//
// | thesis 类型 | LLVM 表示 |
// |---|---|
// | Unit | 不产生值 |
// | Int | i64 |
// | Bool | i1 |
// | Text | ptr(NUL 结尾) |
// | 枚举变体 E.V | i64,每个变体一个全局唯一编号 |
// | 带字段的变体 E.V(f: Int) | { i64, … }:编号 + 字段 |
// | Result<A, B> | A、B 同表示就用它,否则 { i8, i64 } |
//
// v0.1 的一处结构性变化:**Result 不再被抹掉**。它作为独立类型活到检查层,
// 所以 `when` 能验证「成功/失败两支都处理了」,推断也能对分支做真正的相容判断
// (`Result<Int, E>` 不能当 `Int` 用,反过来也不行)。
//
// 保持不变的一条:带字段的变体在 `when` 里没法解构(v0.1 还没有 `match`),
// 所以它们只能当值传来传去;要读字段得等 `match`。
#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "thesis/ast.h"
#include "thesis/error.h"
#include "thesis/generics.h"
#include "thesis/ty.h"

namespace thesis {

/// 变体编号表:(枚举, 变体) 到全局编号,从 0 开始,顺序就是声明顺序。
///
/// 单独拿出来是因为 `check` 之外的命令(比如 `test` 拼期望值)也要同一套编号,
/// 两边各算一次就必须保证顺序一致,所以只有这一处实现。
class Variants {
 public:
  static Variants fromProgram(const Program &program);

  std::optional<long long> indexOf(const std::string &enumName,
                                   const std::string &variant) const;
  bool contains(const std::string &enumName, const std::string &variant) const;
  const std::vector<std::pair<std::string, std::string>> &all() const { return order_; }

  /// 登记一个变体,返回它的编号(已登记过就返回原编号)。
  long long intern(const std::string &enumName, const std::string &variant);

 private:
  using Key = std::pair<std::string, std::string>;
  std::vector<Key> order_;
  std::map<Key, long long> index_;
};

/// 推断结果:可以拿去发 IR 的信息。表达式自身的类型直接写在 AST 节点里。
struct Typed {
  std::map<size_t, Ty> fnRet;
  std::map<size_t, std::vector<Ty>> fnParams;
  Variants variants;
  // Concrete nominal enum identities that participate in an owned-value SCC.
  std::set<std::string> recursiveEnums;
  // (concrete enum, variant) -> declaration field indices boxed as a whole value.
  // Canonical pointer containers are already indirect and do not need another box.
  std::map<std::pair<std::string, std::string>, std::set<size_t>> boxedFields;
  /// 推断期间收集的非阻断提示（多余标注、遮蔽等）；`check` 逐条打印。
  std::vector<Warning> warnings;
};

/// 推断并把结果写回 AST 节点;推不出来就抛 `ThesisError`。
///
/// `requireExhaustive` 打开时会额外检查:返回 `Result` 的函数,它的 `when`
/// 分支必须同时给出 `Ok` 和 `Err`(或者用 `otherwise` 兜底)。默认关,
/// 因为现有样例里 `Result` 被当成「整数或错误编号」直接写在 `example` 里,
/// 打开会把它们判错。`check` 会用打开的那一次。
Typed inferTypes(Program &program, bool requireExhaustive = false, const ConstraintCheck &constraints = {}, const Source *src = nullptr);

/// 两个 Result 分支合并成一个表示;合不了返回 nullopt。
std::optional<Ty> mergeResultBranches(const Ty &a, const Ty &b);

/// 两个类型是否相容。除了 `==`,同一枚举的不同变体也算相容
/// (声明 `-> E` 只知道枚举,不知道是哪个变体)。
///
/// v0.1 删掉了「Int 和变体算相容」这一条:Result 现在是独立类型,
/// 变体编号不再冒充 Int。
bool tyMatches(const Ty &a, const Ty &b);

/// 判断一个表达式是不是 `Ok(x)` / `Err(x)`。类型层用它给 Result 标分支。
bool resultTagOf(const Expr &e, bool &isOk);

/// 哪些内建要碰外部世界，以及各自归哪个能力（ROADMAP 2.1 的表）。
/// 2.1 只实现演示能力机制所需的那一片：`println` 归 `Console`，`fs_read` 归 `Fs`。
/// 其余（写文件、目录、环境变量、时钟）随 2.3/2.4 补，补的时候**只在这里加名字** ——
/// 两条能力规则都从这张表读。
inline bool isIoBuiltinName(const std::string &name) {
  return name == "crypto_random_bytes" || name == "crypto_password_hash" ||
      name == "println" || name == "fs_read" || name == "fs_read_bytes" ||
      name == "fs_write" || name == "fs_append" || name == "fs_list" || name == "fs_exists" ||
      // 流式文件 I/O：句柄的打开/读块/读行/写块/关闭，以及三个文件系统变更。
      name == "fs_open_read" || name == "fs_open_write" || name == "fs_open_append" ||
      name == "fs_read_chunk" || name == "fs_read_line" || name == "fs_write_bytes" ||
      name == "fs_close" || name == "fs_remove" || name == "fs_rename" ||
      name == "fs_mkdir" || name == "fs_stat" ||
      name == "read_line" || name == "eprintln" ||
      // ROADMAP 4.5：子进程（`Process`）。名字早就占在能力表里
      // （capability-design.md §1、ROADMAP-DETAIL §9），这里把它接上真实现。
      name == "run_process" ||
      // ROADMAP 4.5：时钟（`Clock`）。读时间和睡觉都是碰外部世界，
      // 所以和 `fs_*` 一样要能力形参。
      name == "now_seconds" || name == "now_millis" || name == "sleep_seconds" ||
      name == "format_time" ||
      // ROADMAP 7.6：环境变量（`Env`）。这是 2.1 那条规则**唯一**的例外补丁 ——
      // 1.9 的 `env_get(name)` 读进程环境却不要能力，等于「纯函数不碰外部世界」
      // 有一个反例。从 7.6 起 `Env` 有真消费者，例外消失
      // （specs/automation-design.md §3.3）。
      name == "env_get" ||
      // ROADMAP 6.7：重放构造器读磁带文件，是 I/O，所以和解构入参一样要
      // 对应的能力形参（`replay_fs` 要 `Fs`，`replay_console` 要 `Console`）。
      // 这样「纯函数的例子一定可重放」没有被开一个后门。
      name == "replay_fs" || name == "replay_console" ||
      // ROADMAP 6.2：网络（`Net`）。七个内建全部碰外部世界：监听、接受、连接、
      // 收发、关句柄。`net_close` 也算 —— 它释放的是内核对象，不是纯计算。
      name == "net_listen" || name == "net_local_port" || name == "net_accept" ||
      name == "net_connect" || name == "net_send" || name == "net_recv" ||
      name == "net_close" ||
      // 6.2 的 HTTP 客户端（specs/stdlib2-design.md §4）：一次请求就要连一次
      // 外网，所以和 `net_*` 一样是 `Net` 下的 I/O 内建。
      // `fake_net_response` 也在这一张表里：它预置的是**真请求**的回答，
      // 调用点没有 `Net` 形参时写出来只会让人以为「不用网络也能发请求」。
      name == "http_get" || name == "http_post" || name == "fake_net_response" || name == "http_serve" || name == "http_serve_with_fs" || name == "http_serve_tls" || name == "http_serve_tls_with_fs";
}

/// 6.2 的 HTTP 客户端：`http_get` / `http_post` / `fake_net_response`。
/// 签名表在 `types_call.cpp`，发射在 `emit_http.cpp`，运行期在 `runtime/http.cpp`。
/// 集中成一个谓词，是为了让这三处读同一张名单。
inline bool isHttpBuiltinName(const std::string &name) {
  return name == "http_get" || name == "http_post" || name == "fake_net_response" || name == "http_serve" || name == "http_serve_with_fs" || name == "http_serve_tls" || name == "http_serve_tls_with_fs";
}

/// ROADMAP 6.2：七个网络内建。它们同时是 `Net` 能力下的 I/O 内建，签名表在
/// `types_call.cpp` 的 `inferNetBuiltin`，发射在 `emit_net.cpp`，运行期在
/// `runtime/net.cpp`。集中成一个谓词，是为了让这三处读同一张名单。
inline bool isNetBuiltinName(const std::string &name) {
  return name == "net_listen" || name == "net_local_port" || name == "net_accept" ||
      name == "net_connect" || name == "net_send" || name == "net_recv" ||
      name == "net_close";
}

/// 四个假 `Net` 构造器（specs/net-design.md §4）。它们不是 I/O：不碰外部世界，
/// 只造一个句柄或往假队列里排一条来料，所以纯函数也能调用。
inline bool isFakeNetBuiltin(const std::string &name) {
  return name == "fake_net" || name == "fake_net_incoming" ||
      name == "fake_net_listener" || name == "fake_net_connection";
}

/// 两个**造资源句柄**的假构造器，返回的是 `Listener` / `Connection` 而不是 `Net`。
/// 类型层必须把它们和 `fake_net` 分开：资源句柄只能出现在 let / 形参 / 实参 /
/// match 绑定位置，而假网络句柄是能力。
inline bool isFakeNetHandleBuiltin(const std::string &name) {
  return name == "fake_net_listener" || name == "fake_net_connection";
}

/// 假能力的构造器（只能用在 example 的输入里）。
/// 它们**不是** I/O：不碰外部世界，只造一个句柄，所以纯函数也能造，
/// 也不需要能力形参——这正是 example 能拿假能力的原因。
inline bool isFakeCapabilityBuiltin(const std::string &name) {
  return name == "fake_console" || name == "fake_console_input" || name == "fake_fs" ||
      name == "fake_fs_file" || name == "fake_fs_bytes" || name == "fake_env" ||
      name == "fake_clock" || name == "fake_foreign" ||
      // 4.5：假 `Process`。`fake_process()` 造一个空的假句柄（任何命令都 Denied），
      // `fake_process_result(proc, 命令, 退出码, stdout, stderr)` 预置一条记录。
      name == "fake_process" || name == "fake_process_result" ||
      // 7.6：`fake_env_var(env, 名字, 值)` 预置一条环境变量。名字来自
      // ROADMAP-DETAIL §9 的能力表第四列（`fake_env()`、`fake_env_var(e, 名字, 值)`）。
      name == "fake_env_var" ||
      // ROADMAP 6.2：假 `Net`。`fake_net()` 造一个空的假网络（接受就 Closed），
      // `fake_net_incoming(net, 请求)` 预置一条来料；`fake_net_listener(端口)` 和
      // `fake_net_connection(请求)` 造两个**独立的**假资源句柄，example 可以只造出
      // 句柄、不经过 listen/accept 就调用 `serve_once`。
      name == "fake_net" || name == "fake_net_incoming" ||
      name == "fake_net_listener" || name == "fake_net_connection";
}

inline std::string capabilityOfFakeBuiltin(const std::string &name) {
  if (name == "fake_fs" || name == "fake_fs_file" || name == "fake_fs_bytes") return "Fs";
  if (name == "fake_env" || name == "fake_env_var") return "Env";
  if (name == "fake_clock") return "Clock";
  if (name == "fake_foreign") return "Foreign";
  if (name == "fake_process" || name == "fake_process_result") return "Process";
  if (name == "fake_net" || name == "fake_net_incoming") return "Net";
  return "Console";
}

inline std::string capabilityOfIoBuiltin(const std::string &name) {
  if (name == "crypto_random_bytes" || name == "crypto_password_hash") return "Foreign";
  if (name == "fs_read" || name == "fs_read_bytes" || name == "fs_write" ||
      name == "fs_append" || name == "fs_list" || name == "fs_exists" ||
      name == "fs_open_read" || name == "fs_open_write" || name == "fs_open_append" ||
      name == "fs_read_chunk" || name == "fs_read_line" || name == "fs_write_bytes" ||
      name == "fs_close" || name == "fs_remove" || name == "fs_rename" ||
      name == "fs_mkdir" || name == "fs_stat")
    return "Fs";
  // ROADMAP 6.7：`replay_fs` 碰文件系统（读磁带），所以它自己也要 `Fs`；
  // `replay_console` 要 `Console`。它们返回的是能力值，但在能力规则里
  // 按「用到了哪个能力」算。
  if (name == "replay_fs") return "Fs";
  // ROADMAP 4.5：子进程要 `Process` 能力，理由和 `fs_*` 要 `Fs` 一样——
  // 「这个函数会不会起进程」必须在签名上看得见。
  if (name == "run_process") return "Process";
  // ROADMAP 7.6：读环境变量要 `Env` 能力（「这个函数会不会看机器的环境」）。
  if (name == "env_get") return "Env";
  if (name == "now_seconds" || name == "now_millis" || name == "sleep_seconds" ||
      name == "format_time")
    return "Clock";
  // ROADMAP 6.2：网络内建要 `Net` 能力。「这个函数会不会开端口、连出去」
  // 必须在签名上看得见（specs/net-design.md §6）。
  if (name == "net_listen" || name == "net_local_port" || name == "net_accept" ||
      name == "net_connect" || name == "net_send" || name == "net_recv" ||
      name == "net_close")
    return "Net";
  // 6.2 的 HTTP 客户端：一次请求就是一次往外连，能力同样是 `Net`。
  if (name == "http_get" || name == "http_post" || name == "fake_net_response" || name == "http_serve" || name == "http_serve_with_fs" || name == "http_serve_tls" || name == "http_serve_tls_with_fs")
    return "Net";
  return "Console";
}

/// 这个形参表里有没有名为 `capability` 的能力形参。
inline bool fnHasCapability(const FnDecl &fn, const std::string &capability) {
  for (const Param &p : fn.params)
    if (p.ty.name == capability && p.ty.args.empty()) return true;
  return false;
}

}  // namespace thesis
