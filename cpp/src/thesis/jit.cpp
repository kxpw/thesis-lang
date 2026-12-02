#include "thesis/jit.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#include <limits>

#include "../../runtime/memory.h"
#include "../../runtime/json.h"
#include "../../runtime/text_ops.h"
#include "../../runtime/list_ops.h"
#include "../../runtime/bytes.h"
#include "../../runtime/numeric.h"
#include "../../runtime/clock.h"
#include "../../runtime/process.h"
#include "../../runtime/path_match.h"
#include "../../runtime/env.h"
#include "../../runtime/net.h"
#include "../../runtime/http.h"
#include "../../runtime/http_service.h"
#include "../../runtime/tls.h"
#include "../../runtime/compression.h"
#include "../../runtime/crypto.h"

#include "../../runtime/regex.h"
#include "../../runtime/float.h"
#include "../../runtime/collections.h"
#include "../../runtime/capability.h"
#include "../../runtime/test_report.h"
#include "../../runtime/task.h"
#include "../../runtime/sched.h"
#include "../../runtime/channel.h"
#include "../../runtime/trap.h"
#include "thesis/runtime_types_host.h"

#include "llvm/ADT/StringMap.h"
#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/ExecutionEngine/Orc/AbsoluteSymbols.h"
#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/ExecutionUtils.h"
#include "llvm/ExecutionEngine/Orc/LLJIT.h"
#include "llvm/ExecutionEngine/Orc/RTDyldObjectLinkingLayer.h"
#include "thesis/jit_unwind.h"
#include "llvm/ExecutionEngine/Orc/ThreadSafeModule.h"
#include "llvm/ExecutionEngine/JITSymbol.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include "thesis/codegen.h"
#include "thesis/error.h"

// Runtime declarations come from the same authoritative headers as the AOT
// archive. Its native calls use the executor-owned TLS provider, not an ORC
// replacement of a native function's already-linked internal relocation.

namespace thesis {
namespace {

std::string takeMessage(llvm::Error err) {
  std::string text;
  llvm::raw_string_ostream out(text);
  llvm::logAllUnhandledErrors(std::move(err), out, "JIT: ");
  out.flush();
  return text;
}

/// 把 `@main` 取出来当 `int(int, char **)` 调用。
///
/// 名字必须是 C 的 `@main`:emit.cpp 的 emitCFunctions 已经把入口发成它
/// (用户写的 `fn main` 叫 `@thesis_main`,被 `@main` 转调)。
/// 签名是 `i32 @main(i32 argc, ptr argv)`(ROADMAP 2.2):JIT 路径不经过 CRT,
/// 所以自己递 `(0, nullptr)` —— 测试路径不需要真的命令行参数。
using MainFn = int (*)(int32_t, const char *const *);
using ModuleTypesFn = const ThesisModuleTypes *(*)();

class RuntimeTypeDomain {
 public:
  explicit RuntimeTypeDomain(const ThesisModuleTypes *types, bool strict)
      : strict_(strict) {
    thesis_drain();
    beforeObjects_ = thesis_live_objects();
    beforeBytes_ = thesis_live_bytes();
    previous_ = setRuntimeTypes(types);
  }
  RuntimeTypeDomain(const RuntimeTypeDomain &) = delete;
  RuntimeTypeDomain &operator=(const RuntimeTypeDomain &) = delete;
  ~RuntimeTypeDomain() {
    // The LLJIT and its read-only descriptors are still alive during this drain.
    thesis_drain();
    const auto objects = thesis_live_objects();
    const auto bytes = thesis_live_bytes();
    if (strict_ && (objects != beforeObjects_ || bytes != beforeBytes_)) {
      std::fprintf(stderr,
          "thesis JIT memory domain leaked: objects %lld -> %lld, bytes %llu -> %llu\n",
          static_cast<long long>(beforeObjects_), static_cast<long long>(objects),
          static_cast<unsigned long long>(beforeBytes_), static_cast<unsigned long long>(bytes));
      // No unowned dynamic object may outlive its type table. Do not silently
      // restore the dispatcher or unload code while a leaked object still needs it.
      std::abort();
    }
    // `thesis run` 允许有界泄漏（ROADMAP §1.1）：不中止，但仍然把类型表还回去。
    // 泄漏的对象和机器码都在进程退出时一起回收，这里不再碰它们。
    setRuntimeTypes(previous_);
  }
 private:
  bool strict_ = true;
  const ThesisModuleTypes *previous_ = nullptr;
  int64_t beforeObjects_ = 0;
  uint64_t beforeBytes_ = 0;
};

const void *exchangeTaskTypes(const void *types) noexcept {
  return setRuntimeTypes(static_cast<const ThesisModuleTypes *>(types));
}

void *spawnJitTask(ThesisTaskEntry entry, void *context, int64_t resultSize,
                   ThesisTaskDrop drop) noexcept {
  // JIT heap 类型编号只在当前模块中有意义。任务在每次执行或恢复时用这份表。
  // 结构化任务的句柄在函数退出前销毁，因此表和 JIT 代码仍然存活。
  return thesis_spawn_in_domain(entry, context, resultSize, drop, getRuntimeTypes(), exchangeTaskTypes);
}

int64_t serveHttpJit(void *net, const void *host, int64_t port, int64_t maximum,
                     ThesisHttpHandler handler, void *context, uint32_t heap,
                     int64_t *error) noexcept {
  return thesis_http_serve_in_domain(net, host, port, maximum, handler, context,
                                     heap, error, getRuntimeTypes(), exchangeTaskTypes);
}

int64_t serveHttpWithFsJit(void *net, void *fs, const void *host, int64_t port,
                          int64_t maximum, ThesisHttpHandler handler, void *context,
                          uint32_t heap, int64_t *error) noexcept {
  return thesis_http_serve_in_domain(net, host, port, maximum, handler, context,
                                     heap, error, getRuntimeTypes(), exchangeTaskTypes,
                                     fs ? 1 : 32);
}

int64_t serveHttpTlsJit(void *net, const void *cert, const void *key, const void *host,
                       int64_t port, int64_t maximum, ThesisHttpHandler handler,
                       void *context, uint32_t heap, int64_t *error) noexcept {
  return thesis_http_serve_tls_in_domain(net, cert, key, host, port, maximum, handler,
                                        context, heap, error, getRuntimeTypes(), exchangeTaskTypes);
}
int64_t serveHttpTlsWithFsJit(void *net, void *fs, const void *cert, const void *key,
                             const void *host, int64_t port, int64_t maximum,
                             ThesisHttpHandler handler, void *context, uint32_t heap,
                             int64_t *error) noexcept {
  return thesis_http_serve_tls_in_domain(net, cert, key, host, port, maximum, handler,
                                        context, heap, error, getRuntimeTypes(), exchangeTaskTypes,
                                        fs ? 1 : 32);
}

/// 把宿主进程里的运行时函数按名字注册进 JIT。
///
/// 为什么必须这一步:程序里的 `printf` / `thesis_concat` / `thesis_collection_*`
/// 在 IR 里是外部声明,JIT 要在宿主的符号空间里找。而 thesis.exe 是 /MT 静态
/// 链接的可执行文件,这些符号只在它自己的符号表里,**不在 DLL 导出表里**,
/// 所以 DynamicLibrarySearchGenerator 一个也找不到(实测 thesis.exe 只导出
/// `__jit_debug_descriptor` 和 `__jit_debug_register_code` 两个 JIT 自己的符号)。
///
/// 以前这一步是链接器干的;现在链接器不在了,这份名单就是链接器当年做的事。
llvm::orc::SymbolMap runtimeSymbols(llvm::orc::ExecutionSession &es,
                                    const llvm::DataLayout &dl) {
  llvm::orc::MangleAndInterner mangle(es, dl);
  llvm::orc::SymbolMap symbols;

  auto add = [&](const char *name, void *addr) {
    symbols[mangle(name)] = llvm::orc::ExecutorSymbolDef(
        llvm::orc::ExecutorAddr::fromPtr(addr),
        llvm::JITSymbolFlags(llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable));
  };

  // C 标准库:程序用它打印。宿主自己也是静态 CRT,所以这就是那份实现。
  add("printf", reinterpret_cast<void *>(&std::printf));
  // `println` 写完就 flush（`emit_calls.cpp`）。必须绑到**宿主这份** CRT：
  // 静态 CRT 下未登记的符号会被 DynamicLibrarySearchGenerator 从 ucrtbase.dll
  // 里找到，那是另一份 FILE* 表，flush 不到程序的 stdout（实测：管道里看不到
  // 服务器打印的端口）。
  add("fflush", reinterpret_cast<void *>(&std::fflush));
  add("memcpy", reinterpret_cast<void *>(&std::memcpy));
  add("memmove", reinterpret_cast<void *>(&std::memmove));
  add("memset", reinterpret_cast<void *>(&std::memset));

  // thesis 运行时(runtime/collections.cpp)。
  add("thesis_concat", reinterpret_cast<void *>(&thesis_concat));
  add("thesis_retain", reinterpret_cast<void *>(&thesis_retain));
  add("thesis_release", reinterpret_cast<void *>(&thesis_release));
  add("thesis_text_equal", reinterpret_cast<void *>(&thesis_text_equal));
  add("thesis_text_compare", reinterpret_cast<void *>(&thesis_text_compare));
  add("thesis_text_len", reinterpret_cast<void *>(&thesis_text_len));
  add("thesis_text_slice", reinterpret_cast<void *>(&thesis_text_slice));
  add("thesis_text_contains", reinterpret_cast<void *>(&thesis_text_contains));
  add("thesis_text_from_int", reinterpret_cast<void *>(&thesis_text_from_int));
  add("thesis_text_from_float", reinterpret_cast<void *>(&thesis_text_from_float));
  add("thesis_text_parse_float", reinterpret_cast<void *>(&thesis_text_parse_float));
  add("thesis_format_float", reinterpret_cast<void *>(&thesis_format_float));
  add("thesis_text_parse_int", reinterpret_cast<void *>(&thesis_text_parse_int));
  // 文本算法（ROADMAP 2.4）：切分、拼接、修剪、前后缀、查找、替换、大小写、
  // 码点、字节转换，以及 `s = s + x` 的摊销追加。
  add("thesis_text_split", reinterpret_cast<void *>(&thesis_text_split));
  add("thesis_text_join", reinterpret_cast<void *>(&thesis_text_join));
  add("thesis_text_trim", reinterpret_cast<void *>(&thesis_text_trim));
  add("thesis_text_starts_with", reinterpret_cast<void *>(&thesis_text_starts_with));
  add("thesis_text_ends_with", reinterpret_cast<void *>(&thesis_text_ends_with));
  add("thesis_text_find", reinterpret_cast<void *>(&thesis_text_find));
  add("thesis_text_replace", reinterpret_cast<void *>(&thesis_text_replace));
  add("thesis_text_upper", reinterpret_cast<void *>(&thesis_text_upper));
  add("thesis_text_lower", reinterpret_cast<void *>(&thesis_text_lower));
  add("thesis_text_chars", reinterpret_cast<void *>(&thesis_text_chars));
  add("thesis_text_bytes", reinterpret_cast<void *>(&thesis_text_bytes));
  add("thesis_text_from_bytes", reinterpret_cast<void *>(&thesis_text_from_bytes));
  add("thesis_text_from_bytes_range", reinterpret_cast<void *>(&thesis_text_from_bytes_range));
  add("thesis_bytes_from_list", reinterpret_cast<void *>(&thesis_bytes_from_list));
  add("thesis_text_append_take", reinterpret_cast<void *>(&thesis_text_append_take));
  add("thesis_text_capacity", reinterpret_cast<void *>(&thesis_text_capacity));
  // `Bytes` 上的按字节访问（ROADMAP 2.6）。
  add("thesis_bytes_at", reinterpret_cast<void *>(&thesis_bytes_at));
  add("thesis_bytes_length", reinterpret_cast<void *>(&thesis_bytes_length));
  add("thesis_bytes_slice", reinterpret_cast<void *>(&thesis_bytes_slice));
  // `Bytes` 的结构相等与 example 打印（`==` 与值打印 thunk 都会调到）。
  add("thesis_bytes_equal", reinterpret_cast<void *>(&thesis_bytes_equal));
  add("thesis_format_bytes", reinterpret_cast<void *>(&thesis_format_bytes));
  add("thesis_text_from_codepoint", reinterpret_cast<void *>(&thesis_text_from_codepoint));
  // 列表与映射的读侧算法（ROADMAP 2.5）。
  add("thesis_list_slice", reinterpret_cast<void *>(&thesis_list_slice));
  add("thesis_list_concat", reinterpret_cast<void *>(&thesis_list_concat));
  add("thesis_list_reverse", reinterpret_cast<void *>(&thesis_list_reverse));
  add("thesis_list_has", reinterpret_cast<void *>(&thesis_list_has));
  add("thesis_list_sort", reinterpret_cast<void *>(&thesis_list_sort));
  add("thesis_list_sort_by", reinterpret_cast<void *>(&thesis_list_sort_by));
  add("thesis_list_sort_by_key", reinterpret_cast<void *>(&thesis_list_sort_by_key));
  add("thesis_map_keys", reinterpret_cast<void *>(&thesis_map_keys));
  add("thesis_map_values", reinterpret_cast<void *>(&thesis_map_values));
  // 数值原语（ROADMAP 7.4）：`Decimal`（值进出，两个机器字）、`BigInt` 与
  // `FloatArray`（托管指针，走统一对象头）。JIT 是链接器的替代品，所以这条
  // 名单必须和 `runtime/numeric.h` 的导出逐条对齐——漏一条的表现是
  // 「Symbols not found」，不是构建期错误。
  add("thesis_decimal_parse", reinterpret_cast<void *>(&thesis_decimal_parse));
  add("thesis_decimal_from_int", reinterpret_cast<void *>(&thesis_decimal_from_int));
  add("thesis_decimal_to_int", reinterpret_cast<void *>(&thesis_decimal_to_int));
  add("thesis_text_from_decimal", reinterpret_cast<void *>(&thesis_text_from_decimal));
  add("thesis_format_decimal", reinterpret_cast<void *>(&thesis_format_decimal));
  add("thesis_decimal_add", reinterpret_cast<void *>(&thesis_decimal_add));
  add("thesis_decimal_sub", reinterpret_cast<void *>(&thesis_decimal_sub));
  add("thesis_decimal_mul", reinterpret_cast<void *>(&thesis_decimal_mul));
  add("thesis_decimal_div", reinterpret_cast<void *>(&thesis_decimal_div));
  add("thesis_decimal_negate", reinterpret_cast<void *>(&thesis_decimal_negate));
  add("thesis_decimal_compare", reinterpret_cast<void *>(&thesis_decimal_compare));
  add("thesis_decimal_round", reinterpret_cast<void *>(&thesis_decimal_round));
  add("thesis_bigint_from_int", reinterpret_cast<void *>(&thesis_bigint_from_int));
  add("thesis_bigint_from_text", reinterpret_cast<void *>(&thesis_bigint_from_text));
  add("thesis_text_from_bigint", reinterpret_cast<void *>(&thesis_text_from_bigint));
  add("thesis_format_bigint", reinterpret_cast<void *>(&thesis_format_bigint));
  add("thesis_bigint_compare", reinterpret_cast<void *>(&thesis_bigint_compare));
  add("thesis_bigint_equal", reinterpret_cast<void *>(&thesis_bigint_equal));
  add("thesis_bigint_add", reinterpret_cast<void *>(&thesis_bigint_add));
  add("thesis_bigint_sub", reinterpret_cast<void *>(&thesis_bigint_sub));
  add("thesis_bigint_mul", reinterpret_cast<void *>(&thesis_bigint_mul));
  add("thesis_bigint_negate", reinterpret_cast<void *>(&thesis_bigint_negate));
  add("thesis_bigint_div", reinterpret_cast<void *>(&thesis_bigint_div));
  add("thesis_bigint_rem", reinterpret_cast<void *>(&thesis_bigint_rem));
  add("thesis_bigint_to_int", reinterpret_cast<void *>(&thesis_bigint_to_int));
  add("thesis_floatarray_new", reinterpret_cast<void *>(&thesis_floatarray_new));
  add("thesis_floatarray_from_list", reinterpret_cast<void *>(&thesis_floatarray_from_list));
  add("thesis_floatarray_to_list_typed",
      reinterpret_cast<void *>(&thesis_floatarray_to_list_typed));
  add("thesis_floatarray_len", reinterpret_cast<void *>(&thesis_floatarray_len));
  add("thesis_floatarray_get", reinterpret_cast<void *>(&thesis_floatarray_get));
  add("thesis_floatarray_set_take", reinterpret_cast<void *>(&thesis_floatarray_set_take));
  add("thesis_floatarray_slice", reinterpret_cast<void *>(&thesis_floatarray_slice));
  add("thesis_floatarray_sum", reinterpret_cast<void *>(&thesis_floatarray_sum));
  add("thesis_floatarray_mean", reinterpret_cast<void *>(&thesis_floatarray_mean));
  add("thesis_format_floatarray", reinterpret_cast<void *>(&thesis_format_floatarray));
  add("thesis_floatarray_bytes_view", reinterpret_cast<void *>(&thesis_floatarray_bytes_view));
  // 浮点数学（`float_sqrt` 等）：JIT 里没有 libm 的符号表，得逐个登记。
  add("thesis_float_sqrt", reinterpret_cast<void *>(&thesis_float_sqrt));
  add("thesis_float_sin", reinterpret_cast<void *>(&thesis_float_sin));
  add("thesis_float_cos", reinterpret_cast<void *>(&thesis_float_cos));
  add("thesis_float_tan", reinterpret_cast<void *>(&thesis_float_tan));
  add("thesis_float_log", reinterpret_cast<void *>(&thesis_float_log));
  add("thesis_float_exp", reinterpret_cast<void *>(&thesis_float_exp));
  add("thesis_float_floor", reinterpret_cast<void *>(&thesis_float_floor));
  add("thesis_float_ceil", reinterpret_cast<void *>(&thesis_float_ceil));
  add("thesis_float_round", reinterpret_cast<void *>(&thesis_float_round));
  add("thesis_float_abs", reinterpret_cast<void *>(&thesis_float_abs));
  add("thesis_float_pow", reinterpret_cast<void *>(&thesis_float_pow));
  // 标准库第二层（ROADMAP 4.5）：子进程与时间。同样是「JIT 就是链接器」的一部分。
  add("thesis_process_run_raw", reinterpret_cast<void *>(&thesis_process_run_raw));
  add("thesis_clock_now_seconds", reinterpret_cast<void *>(&thesis_clock_now_seconds));
  add("thesis_clock_now_millis", reinterpret_cast<void *>(&thesis_clock_now_millis));
  add("thesis_clock_sleep_seconds", reinterpret_cast<void *>(&thesis_clock_sleep_seconds));
  add("thesis_clock_format_raw", reinterpret_cast<void *>(&thesis_clock_format_raw));
  add("thesis_trap", reinterpret_cast<void *>(&thesis_trap));
  add("thesis_stack_init", reinterpret_cast<void *>(&thesis_stack_init));
  add("thesis_stack_check", reinterpret_cast<void *>(&thesis_stack_check));
  // 调用链（ROADMAP 4.6 / 6.5）：AOT 与 JIT 必须注册同一份名单。
  add("thesis_frame_push", reinterpret_cast<void *>(&thesis_frame_push));
  add("thesis_frame_pop", reinterpret_cast<void *>(&thesis_frame_pop));
  add("thesis_frame_line", reinterpret_cast<void *>(&thesis_frame_line));
  add("thesis_err_note", reinterpret_cast<void *>(&thesis_err_note));
  add("thesis_err_chain_print", reinterpret_cast<void *>(&thesis_err_chain_print));
  add("thesis_test_only", reinterpret_cast<void *>(&thesis_test_only));
  add("thesis_alloc", reinterpret_cast<void *>(&thesis_alloc));
  add("thesis_is_unique", reinterpret_cast<void *>(&thesis_is_unique));
  // 6.1：三态计数与结构化任务。JIT 就是链接器，漏一条就是「AOT 能跑、run 不能」。
  add("thesis_share", reinterpret_cast<void *>(&thesis_share));
  add("thesis_task_context_new", reinterpret_cast<void *>(&thesis_task_context_new));
  add("thesis_spawn", reinterpret_cast<void *>(&spawnJitTask));
  add("thesis_http_serve_raw", reinterpret_cast<void *>(&serveHttpJit));
  add("thesis_http_serve_with_fs_raw", reinterpret_cast<void *>(&serveHttpWithFsJit));
  add("thesis_http_serve_tls_raw", reinterpret_cast<void *>(&serveHttpTlsJit));
  add("thesis_http_serve_tls_with_fs_raw", reinterpret_cast<void *>(&serveHttpTlsWithFsJit));
  add("thesis_join", reinterpret_cast<void *>(&thesis_join));
  add("thesis_task_destroy", reinterpret_cast<void *>(&thesis_task_destroy));
  // 6.3 B 期：函数入口 + 循环回边的安全点（编译器发射，runtime/sched.cpp 实现）。
  add("thesis_safepoint", reinterpret_cast<void *>(&thesis_safepoint));
  // 并发 B 期切片：有界通道与带截止时刻的等待。AOT 侧这些符号跟着
  // `thesis_collections` 里的 runtime/channel.cpp 一起静态链接进来，JIT 侧
  // 必须在这里逐条登记，否则 `thesis run` 会在物化时找不到符号。
  add("thesis_join_until", reinterpret_cast<void *>(&thesis_join_until));
  add("thesis_task_cancel", reinterpret_cast<void *>(&thesis_task_cancel));
  add("thesis_task_cancelled", reinterpret_cast<void *>(&thesis_task_cancelled));
  add("thesis_channel_new", reinterpret_cast<void *>(&thesis_channel_new));
  add("thesis_channel_send", reinterpret_cast<void *>(&thesis_channel_send));
  add("thesis_channel_recv", reinterpret_cast<void *>(&thesis_channel_recv));
  add("thesis_channel_close", reinterpret_cast<void *>(&thesis_channel_close));
  add("thesis_channel_destroy", reinterpret_cast<void *>(&thesis_channel_destroy));
  add("thesis_drain", reinterpret_cast<void *>(&thesis_drain));
  add("thesis_live_objects", reinterpret_cast<void *>(&thesis_live_objects));
  add("thesis_live_bytes", reinterpret_cast<void *>(&thesis_live_bytes));
  add("thesis_builtin_type_info", reinterpret_cast<void *>(&thesis_builtin_type_info));
  add("thesis_list_alloc", reinterpret_cast<void *>(&thesis_list_alloc));
  add("thesis_empty_list", reinterpret_cast<void *>(&thesis_empty_list));
  add("thesis_text_data", reinterpret_cast<void *>(&thesis_text_data));
  add("thesis_text_byte_length", reinterpret_cast<void *>(&thesis_text_byte_length));
  add("thesis_text_from_utf8", reinterpret_cast<void *>(&thesis_text_from_utf8));
  add("thesis_env_get", reinterpret_cast<void *>(&thesis_env_get));
  add("thesis_path_join", reinterpret_cast<void *>(&thesis_path_join));
  add("thesis_path_name", reinterpret_cast<void *>(&thesis_path_name));
  // ROADMAP 7.6：路径匹配（纯）与 `Env` 能力。JIT 就是链接器 —— 名单要和
  // `runtime/path_match.h` / `runtime/env.h` 逐条对齐，漏一条就是
  // 「AOT 能跑、`thesis run` 不能」（4.5 的进程/时钟原语刚踩过一次）。
  add("thesis_path_match", reinterpret_cast<void *>(&thesis_path_match));
  add("thesis_env_lookup", reinterpret_cast<void *>(&thesis_env_lookup));
  add("thesis_fake_env_new", reinterpret_cast<void *>(&thesis_fake_env_new));
  add("thesis_fake_env_var", reinterpret_cast<void *>(&thesis_fake_env_var));
  // ROADMAP 6.2：网络。JIT 就是链接器 —— 名单要和 `runtime/net.h` 逐条对齐，
  // 漏一条就是「AOT 能跑、`thesis run` 不能」。
  add("thesis_fake_net_new", reinterpret_cast<void *>(&thesis_fake_net_new));
  add("thesis_fake_net_incoming", reinterpret_cast<void *>(&thesis_fake_net_incoming));
  add("thesis_fake_net_listener", reinterpret_cast<void *>(&thesis_fake_net_listener));
  add("thesis_fake_net_connection", reinterpret_cast<void *>(&thesis_fake_net_connection));
  add("thesis_net_listen_raw", reinterpret_cast<void *>(&thesis_net_listen_raw));
  add("thesis_net_local_port_raw", reinterpret_cast<void *>(&thesis_net_local_port_raw));
  add("thesis_net_accept_raw", reinterpret_cast<void *>(&thesis_net_accept_raw));
  add("thesis_net_connect_raw", reinterpret_cast<void *>(&thesis_net_connect_raw));
  add("thesis_net_send_raw", reinterpret_cast<void *>(&thesis_net_send_raw));
  add("thesis_net_recv_raw", reinterpret_cast<void *>(&thesis_net_recv_raw));
  add("thesis_net_close_raw", reinterpret_cast<void *>(&thesis_net_close_raw));
  add("thesis_net_live_handles", reinterpret_cast<void *>(&thesis_net_live_handles));
  add("thesis_net_live_storage", reinterpret_cast<void *>(&thesis_net_live_storage));
  add("thesis_net_set_deadline_ms", reinterpret_cast<void *>(&thesis_net_set_deadline_ms));
  add("thesis_net_connect_timeout_raw", reinterpret_cast<void *>(&thesis_net_connect_timeout_raw));
  // 6.2 的 HTTP 客户端（runtime/http.h）：和上面同一张表的同一套理由。
  add("thesis_fake_net_response_put", reinterpret_cast<void *>(&thesis_fake_net_response_put));
  add("thesis_http_request_raw", reinterpret_cast<void *>(&thesis_http_request_raw));
  // ROADMAP 6.2 的 TLS 客户端（`runtime/tls.h`，设计见 `specs/tls-design.md`）。
  // 语言层的 `https` 还没接（设计稿 §4 写清了接入点），但 JIT 就是链接器：
  // 先把名字注册上去，下一步接发射时不用再改 `jit.cpp`，也不会出现
  // 「AOT 能跑、`thesis run` 不能」这类只在运行期才炸的缺口。
  // `thesis_tls_set_recv_timeout_ms` 是测试接缝，和
  // `thesis_net_set_recv_timeout_ms` 一样**不注册**：语言层拿不到它。
  add("thesis_tls_connect", reinterpret_cast<void *>(&thesis_tls_connect));
  add("thesis_tls_send", reinterpret_cast<void *>(&thesis_tls_send));
  add("thesis_tls_recv", reinterpret_cast<void *>(&thesis_tls_recv));
  add("thesis_tls_close", reinterpret_cast<void *>(&thesis_tls_close));
  add("thesis_tls_peer_subject", reinterpret_cast<void *>(&thesis_tls_peer_subject));

  // 独立工作包：线性时间正则（解析 + Thompson 构造 + Pike VM）。
  add("thesis_regex_match_raw", reinterpret_cast<void *>(&thesis_regex_match_raw));
  add("thesis_gzip_compress_raw", reinterpret_cast<void *>(&thesis_gzip_compress_raw));
  add("thesis_gzip_decompress_raw", reinterpret_cast<void *>(&thesis_gzip_decompress_raw));
  add("thesis_zstd_compress_raw", reinterpret_cast<void *>(&thesis_zstd_compress_raw));
  add("thesis_zstd_decompress_raw", reinterpret_cast<void *>(&thesis_zstd_decompress_raw));
  add("thesis_crypto_sha256_raw", reinterpret_cast<void *>(&thesis_crypto_sha256_raw));
  add("thesis_crypto_seal_raw", reinterpret_cast<void *>(&thesis_crypto_seal_raw));
  add("thesis_crypto_open_raw", reinterpret_cast<void *>(&thesis_crypto_open_raw));
  add("thesis_crypto_random_bytes_raw", reinterpret_cast<void *>(&thesis_crypto_random_bytes_raw));
  add("thesis_crypto_password_hash_raw", reinterpret_cast<void *>(&thesis_crypto_password_hash_raw));
  add("thesis_crypto_password_verify_raw", reinterpret_cast<void *>(&thesis_crypto_password_verify_raw));
  add("thesis_regex_find_raw", reinterpret_cast<void *>(&thesis_regex_find_raw));
  add("thesis_regex_replace_raw", reinterpret_cast<void *>(&thesis_regex_replace_raw));
  // thesis_type_info is defined by IR for AOT. Native runtime calls in this host
  // resolve through runtime_types_host.cpp; never absolute-register its name.
  add("thesis_collection_singleton_typed", reinterpret_cast<void *>(&thesis_collection_singleton_typed));
  add("thesis_collection_update_take", reinterpret_cast<void *>(&thesis_collection_update_take));
  add("thesis_collection_has", reinterpret_cast<void *>(&thesis_collection_has));
  add("thesis_collection_read_copy", reinterpret_cast<void *>(&thesis_collection_read_copy));
  add("thesis_collection_at_copy", reinterpret_cast<void *>(&thesis_collection_at_copy));
  add("thesis_collection_reset_copy_stats", reinterpret_cast<void *>(&thesis_collection_reset_copy_stats));
  add("thesis_collection_copy_count", reinterpret_cast<void *>(&thesis_collection_copy_count));
  add("thesis_collection_copy_bytes", reinterpret_cast<void *>(&thesis_collection_copy_bytes));
  add("thesis_list_append_take", reinterpret_cast<void *>(&thesis_list_append_take));
  add("thesis_list_set_take", reinterpret_cast<void *>(&thesis_list_set_take));
  // 能力参数（ROADMAP 2.1）的运行期原语。
  add("thesis_fake_fs_new", reinterpret_cast<void *>(&thesis_fake_fs_new));
  add("thesis_fake_fs_put", reinterpret_cast<void *>(&thesis_fake_fs_put));
  // ROADMAP 6.7：磁带重放构造器（和假能力一样走「非 null = 假」通道）。
  add("thesis_replay_fs_new", reinterpret_cast<void *>(&thesis_replay_fs_new));
  add("thesis_replay_console_new", reinterpret_cast<void *>(&thesis_replay_console_new));
  add("thesis_fs_read_raw", reinterpret_cast<void *>(&thesis_fs_read_raw));
  add("thesis_text_lines", reinterpret_cast<void *>(&thesis_text_lines));
  // 文件与流（ROADMAP 2.3）：字节、写/追加、列目录、存在、读行、假控制台、stderr。
  add("thesis_fs_read_bytes_raw", reinterpret_cast<void *>(&thesis_fs_read_bytes_raw));
  add("thesis_fs_write_raw", reinterpret_cast<void *>(&thesis_fs_write_raw));
  add("thesis_fs_append_raw", reinterpret_cast<void *>(&thesis_fs_append_raw));
  add("thesis_fs_list_raw", reinterpret_cast<void *>(&thesis_fs_list_raw));
  add("thesis_fs_exists_raw", reinterpret_cast<void *>(&thesis_fs_exists_raw));
  // 流式文件 I/O：文件句柄的打开/读块/读行/写块/关闭与三个变更 + stat。
  // 和上面同一条规矩 —— 名单要和 `runtime/capability.h` 逐条对齐。
  add("thesis_fake_fs_put_bytes", reinterpret_cast<void *>(&thesis_fake_fs_put_bytes));
  add("thesis_fs_open_raw", reinterpret_cast<void *>(&thesis_fs_open_raw));
  add("thesis_fs_read_chunk_raw", reinterpret_cast<void *>(&thesis_fs_read_chunk_raw));
  add("thesis_fs_read_line_raw", reinterpret_cast<void *>(&thesis_fs_read_line_raw));
  add("thesis_fs_write_bytes_raw", reinterpret_cast<void *>(&thesis_fs_write_bytes_raw));
  add("thesis_fs_close_raw", reinterpret_cast<void *>(&thesis_fs_close_raw));
  add("thesis_fs_handle_path", reinterpret_cast<void *>(&thesis_fs_handle_path));
  add("thesis_fs_remove_raw", reinterpret_cast<void *>(&thesis_fs_remove_raw));
  add("thesis_fs_rename_raw", reinterpret_cast<void *>(&thesis_fs_rename_raw));
  add("thesis_fs_mkdir_raw", reinterpret_cast<void *>(&thesis_fs_mkdir_raw));
  add("thesis_fs_stat_raw", reinterpret_cast<void *>(&thesis_fs_stat_raw));
  add("thesis_read_line_raw", reinterpret_cast<void *>(&thesis_read_line_raw));
  add("thesis_fake_console_new", reinterpret_cast<void *>(&thesis_fake_console_new));
  add("thesis_fake_console_input", reinterpret_cast<void *>(&thesis_fake_console_input));
  add("thesis_stderr_stream", reinterpret_cast<void *>(&thesis_stderr_stream));
  add("fprintf", reinterpret_cast<void *>(&std::fprintf));
  // 程序入口（ROADMAP 2.2）的两个原语：`@main` 的 `args` 列表和 `Err(e)` 的 stderr 渲染。
  add("thesis_args_list", reinterpret_cast<void *>(&thesis_args_list));
  add("thesis_print_value_stderr", reinterpret_cast<void *>(&thesis_print_value_stderr));
  add("thesis_collection_size", reinterpret_cast<void *>(&thesis_collection_size));
  add("thesis_collection_equal", reinterpret_cast<void *>(&thesis_collection_equal));
  // 哈希索引：遍历用的游标，以及编译器生成的键哈希要调的四个原语
  // （`emit_hash.cpp`）。漏一条就是「AOT 能跑、`thesis run` 不能」。
  add("thesis_collection_next_copy", reinterpret_cast<void *>(&thesis_collection_next_copy));
  add("thesis_collection_hash", reinterpret_cast<void *>(&thesis_collection_hash));
  add("thesis_text_hash", reinterpret_cast<void *>(&thesis_text_hash));
  add("thesis_bytes_hash", reinterpret_cast<void *>(&thesis_bytes_hash));
  add("thesis_bigint_hash", reinterpret_cast<void *>(&thesis_bigint_hash));
  add("thesis_collection_singleton_typed", reinterpret_cast<void *>(&thesis_collection_singleton_typed));
  add("thesis_collection_update_take", reinterpret_cast<void *>(&thesis_collection_update_take));
  add("thesis_collection_has", reinterpret_cast<void *>(&thesis_collection_has));
  add("thesis_collection_read_copy", reinterpret_cast<void *>(&thesis_collection_read_copy));
  add("thesis_collection_at_copy", reinterpret_cast<void *>(&thesis_collection_at_copy));
  add("thesis_collection_reset_copy_stats", reinterpret_cast<void *>(&thesis_collection_reset_copy_stats));
  add("thesis_collection_copy_count", reinterpret_cast<void *>(&thesis_collection_copy_count));
  add("thesis_collection_copy_bytes", reinterpret_cast<void *>(&thesis_collection_copy_bytes));
  add("thesis_list_append_take", reinterpret_cast<void *>(&thesis_list_append_take));
  add("thesis_list_set_take", reinterpret_cast<void *>(&thesis_list_set_take));
  add("thesis_format_raw", reinterpret_cast<void *>(&thesis_format_raw));
  // P0-3 派生：`derive Json` 的编码原语（`runtime/json.cpp`）。
  add("thesis_json_sink_raw", reinterpret_cast<void *>(&thesis_json_sink_raw));
  add("thesis_json_sink_int", reinterpret_cast<void *>(&thesis_json_sink_int));
  add("thesis_json_sink_bool", reinterpret_cast<void *>(&thesis_json_sink_bool));
  add("thesis_json_sink_double", reinterpret_cast<void *>(&thesis_json_sink_double));
  add("thesis_json_sink_text", reinterpret_cast<void *>(&thesis_json_sink_text));
  // P0-3 派生：`json_decode::<T>(text)` 的解析与节点访问（`runtime/json.cpp`）。
  add("thesis_json_node_parse", reinterpret_cast<void *>(&thesis_json_node_parse));
  add("thesis_json_node_free", reinterpret_cast<void *>(&thesis_json_node_free));
  add("thesis_json_node_kind", reinterpret_cast<void *>(&thesis_json_node_kind));
  add("thesis_json_node_int", reinterpret_cast<void *>(&thesis_json_node_int));
  add("thesis_json_node_bool", reinterpret_cast<void *>(&thesis_json_node_bool));
  add("thesis_json_node_double", reinterpret_cast<void *>(&thesis_json_node_double));
  add("thesis_json_node_text_dup", reinterpret_cast<void *>(&thesis_json_node_text_dup));
  add("thesis_json_node_array_len", reinterpret_cast<void *>(&thesis_json_node_array_len));
  add("thesis_json_node_array_at", reinterpret_cast<void *>(&thesis_json_node_array_at));
  add("thesis_json_node_object_get", reinterpret_cast<void *>(&thesis_json_node_object_get));
  add("thesis_json_node_variant_tag", reinterpret_cast<void *>(&thesis_json_node_variant_tag));
  add("thesis_json_node_unknown_key", reinterpret_cast<void *>(&thesis_json_node_unknown_key));
  add("thesis_json_node_first_key", reinterpret_cast<void *>(&thesis_json_node_first_key));
  add("thesis_json_last_error_text", reinterpret_cast<void *>(&thesis_json_last_error_text));
  // 6.4 派生：`derive Show` 的 Text sink。
  add("thesis_format_sink_new", reinterpret_cast<void *>(&thesis_format_sink_new));
  add("thesis_format_sink_finish", reinterpret_cast<void *>(&thesis_format_sink_finish));
  add("thesis_format_text", reinterpret_cast<void *>(&thesis_format_text));
  add("thesis_format_int", reinterpret_cast<void *>(&thesis_format_int));
  add("thesis_format_collection", reinterpret_cast<void *>(&thesis_format_collection));
  add("thesis_test_open", reinterpret_cast<void *>(&thesis_test_open));
  add("thesis_test_open_leak", reinterpret_cast<void *>(&thesis_test_open_leak));
  add("thesis_test_leaks", reinterpret_cast<void *>(&thesis_test_leaks));
  add("thesis_test_record", reinterpret_cast<void *>(&thesis_test_record));
  add("thesis_test_close", reinterpret_cast<void *>(&thesis_test_close));

  return symbols;
}

}  // namespace

struct JitSession::Impl {
  std::unique_ptr<llvm::orc::LLJIT> jit;
  bool hasModule = false;

  Impl() = default;
};

JitSession::JitSession() : impl_(std::make_unique<Impl>()) {}

JitSession::~JitSession() = default;

int JitSession::runModule(std::unique_ptr<llvm::LLVMContext> contextArgument,
                          std::unique_ptr<llvm::Module> moduleArgument,
                          int32_t argc, const char *const *argv, bool strictMemory) {
  // Own the pair before any throwing validation. Module must be destroyed before
  // its context even when an old or malformed ABI is rejected before ORC takes it.
  struct OwnedUnit {
    std::unique_ptr<llvm::LLVMContext> context;
    std::unique_ptr<llvm::Module> module;
  } unit{std::move(contextArgument), std::move(moduleArgument)};
  auto &ctx = unit.context;
  auto &module = unit.module;
  ensureTargetsInitialized();
  lastError_.clear();
  if (!ctx || !module) {
    lastError_ = "没有可执行模块或LLVM上下文";
    throw ThesisError("JIT 入口无效：" + lastError_);
  }
  if (impl_->hasModule) {
    lastError_ = "一个 JitSession 只支持一个闭合程序模块";
    throw ThesisError(lastError_);
  }

  // 和 emitObjectFile 一样,校验放在优化之前:非法 IR 进优化管线是未定义行为。
  {
    std::string err;
    llvm::raw_string_ostream check(err);
    if (llvm::verifyModule(*module, &check)) {
      check.flush();
      lastError_ = "生成的 IR 没通过校验:\n" + err;
      throw ThesisError("后端 bug:" + lastError_ + "\n\n--- 生成的 IR ---\n" + moduleToIR(*module));
    }
  }

  const auto *getterDecl = module->getFunction("__thesis_module_types");
  const auto *providerDecl = module->getFunction("thesis_type_info");
  const auto *mainDecl = module->getFunction("main");
  if (!getterDecl || getterDecl->isDeclaration() || getterDecl->arg_size() != 0 ||
      getterDecl->isVarArg() || !getterDecl->getReturnType()->isPointerTy() ||
      getterDecl->getCallingConv() != llvm::CallingConv::C ||
      !providerDecl || providerDecl->isDeclaration() || providerDecl->arg_size() != 1 ||
      providerDecl->isVarArg() || !providerDecl->getReturnType()->isPointerTy() ||
      !providerDecl->getFunctionType()->getParamType(0)->isIntegerTy(32) ||
      !mainDecl || mainDecl->isDeclaration() || mainDecl->arg_size() != 2 ||
      mainDecl->isVarArg() || !mainDecl->getReturnType()->isIntegerTy(32) ||
      !mainDecl->getFunctionType()->getParamType(0)->isIntegerTy(32) ||
      !mainDecl->getFunctionType()->getParamType(1)->isPointerTy() ||
      mainDecl->getCallingConv() != llvm::CallingConv::C) {
    lastError_ = "模块缺少兼容的内存ABI getter/provider或int main(int32, ptr)入口；请重新编译旧bitcode";
    throw ThesisError("JIT 内存ABI无效：" + lastError_);
  }

  if (!impl_->jit) {
    // JIT 代码的 unwind 表注册：见 `jit_unwind.h`。注册之后 `longjmp` 才能跨过
    // JIT 帧；不注册时 MSVC 的展开会死在 `STATUS_UNWIND_CONSOLIDATE`。
    //
    // 自己造层时必须把 LLJIT 默认层的两项配置补齐，否则 `.rdata` 里的常量
    // （`__ymm@…`）不会被认领，JIT 报 `Failed to materialize symbols`。
    // `setProcessAllSections` 也要开：`.pdata` 没有符号指向它，不开就不分配，
    // `registerEHFrames` 也就不会被调用。
    llvm::orc::LLJITBuilder builder;
    builder.setObjectLinkingLayerCreator(
        [](llvm::orc::ExecutionSession &ES, llvm::jitlink::JITLinkMemoryManager &) {
          auto layer = std::make_unique<llvm::orc::RTDyldObjectLinkingLayer>(
              ES, [](const llvm::MemoryBuffer &) { return thesis::makeUnwindAwareMemoryManager(); });
          layer->setProcessAllSections(true);
          layer->setAutoClaimResponsibilityForObjectSymbols(true);
          layer->setOverrideObjectFlagsWithResponsibilityFlags(true);
          return llvm::Expected<std::unique_ptr<llvm::orc::ObjectLayer>>(std::move(layer));
        });
    auto built = builder.create();
    if (!built) {
      lastError_ = takeMessage(built.takeError());
      throw ThesisError("无法创建 JIT:\n" + lastError_);
    }
    impl_->jit = std::move(*built);

    // 程序里调用的 printf / thesis_concat / thesis_collection_* 都住在宿主进程里。
    // 先试 DLL 导出(宿主将来可能变成 DLL 时有用),再把静态链接进来的运行时
    // 显式注册一遍——后者才是现在这条路真正起作用的那一步。
    llvm::orc::JITDylib &jd = impl_->jit->getMainJITDylib();
    jd.addGenerator(llvm::cantFail(llvm::orc::DynamicLibrarySearchGenerator::GetForCurrentProcess(
        impl_->jit->getDataLayout().getGlobalPrefix())));

    if (auto err = jd.define(llvm::orc::absoluteSymbols(
            runtimeSymbols(impl_->jit->getExecutionSession(), impl_->jit->getDataLayout())))) {
      lastError_ = takeMessage(std::move(err));
      throw ThesisError("注册运行时符号失败:\n" + lastError_);
    }
  }

  llvm::orc::ThreadSafeModule tsm(std::move(module), std::move(ctx));
  if (auto err = impl_->jit->addIRModule(std::move(tsm))) {
    lastError_ = takeMessage(std::move(err));
    throw ThesisError("JIT 编译失败:\n" + lastError_);
  }

  impl_->hasModule = true;
  auto getterSymbol = impl_->jit->lookup("__thesis_module_types");
  if (!getterSymbol) {
    lastError_ = takeMessage(getterSymbol.takeError());
    throw ThesisError("JIT 里找不到内存类型表：" + lastError_);
  }
  const auto getter = reinterpret_cast<ModuleTypesFn>(getterSymbol->getValue());
  const auto *types = getter ? getter() : nullptr;
  if (!types || types->abi_version != THESIS_MEMORY_ABI_VERSION ||
      types->first_dynamic != THESIS_FIRST_DYNAMIC_HEAP || types->reserved != 0 ||
      types->count > std::numeric_limits<uint32_t>::max() - THESIS_FIRST_DYNAMIC_HEAP ||
      (types->count != 0 && !types->entries)) {
    lastError_ = "类型表版本、动态索引范围或布局不兼容";
    throw ThesisError("JIT 内存ABI无效：" + lastError_);
  }
  RuntimeTypeDomain domain(types, strictMemory);
  auto sym = impl_->jit->lookup("main");
  if (!sym) {
    lastError_ = takeMessage(sym.takeError());
    throw ThesisError("JIT 里找不到入口 main:\n" + lastError_);
  }

  auto *fn = reinterpret_cast<MainFn>(sym->getValue());
  if (fn == nullptr) {
    lastError_ = "入口 main 的地址是空的";
    throw ThesisError("JIT 入口无效:" + lastError_);
  }
  // argc/argv 原样递给入口（`i32 @main(i32, ptr)`，ROADMAP 2.2）。`argv[0]` 是
  // 程序名，运行期 `thesis_args_list` 会跳过它。
  return fn(argc, argv);
}

std::string moduleToBitcode(llvm::Module &module) {
  std::string bytes;
  llvm::raw_string_ostream out(bytes);
  llvm::WriteBitcodeToFile(module, out);
  out.flush();
  return bytes;
}

std::unique_ptr<llvm::Module> bitcodeToModule(llvm::LLVMContext &ctx, const std::string &bytes,
                                              std::string &err) {
  llvm::MemoryBufferRef ref(llvm::StringRef(bytes.data(), bytes.size()), "<thesis-bitcode>");
  auto mod = llvm::parseBitcodeFile(ref, ctx);
  if (!mod) {
    err = takeMessage(mod.takeError());
    return nullptr;
  }
  return std::move(*mod);
}

}  // namespace thesis
