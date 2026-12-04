cmake_minimum_required(VERSION 3.20)
project(thesis VERSION 1.0.0 LANGUAGES C CXX)
# `thesis --version` prints this. Keep the tag and this in step when tagging.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# LLVM 23 macOS archives are bitcode; Xcode 16's libLTO (17) cannot parse them.
# Keep Apple's classic linker but point it at LLVM 23's libLTO so it can read
# the archives. Using lld here produced a binary whose libc++ containers were
# corrupted, so the system linker + matching LTO library is the safer pair.
if(APPLE)
  if(DEFINED ENV{LLVM_ROOT})
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-ld_classic -Wl,-lto_library,$ENV{LLVM_ROOT}/lib/libLTO.dylib")
  else()
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-ld_classic")
  endif()
endif()

# LLVM 21+ 的官方 Windows 预编译包是静态库,导出 LLVMConfig.cmake。
# 两种指定方式:-DLLVM_DIR=<pkg>/lib/cmake/llvm,或 LLVM_ROOT 环境变量。
if(NOT LLVM_DIR AND DEFINED ENV{LLVM_ROOT})
  set(LLVM_DIR "$ENV{LLVM_ROOT}/lib/cmake/llvm")
endif()

# Windows 预编译包把 zlib/zstd/libxml2 静态吸收进了 LLVMSupport.lib,
# 但导出的 LLVMExports.cmake 仍然引用这些 imported target,占位补齐。
# POSIX 的静态 LLVM 包**不**吸收它们：必须先用真实包定义这些 target，
# 否则下面的占位会先占住名字，后续 find_package 看到 target 已存在就不再
# 提供真正的库（表现是链接时 `uncompress`/`compress2` 未定义）。
if(NOT WIN32)
  find_package(ZLIB REQUIRED)
endif()
foreach(_dep ZLIB::ZLIB zstd::libzstd_shared zstd::libzstd_static LibXml2::LibXml2)
  if(NOT TARGET ${_dep})
    add_library(${_dep} INTERFACE IMPORTED GLOBAL)
  endif()
endforeach()

find_package(LLVM REQUIRED CONFIG)
message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION} at ${LLVM_DIR}")

separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
add_definitions(${LLVM_DEFINITIONS_LIST})

set(THESIS_FRONTEND_SOURCES
  src/thesis/ast.cpp
  src/thesis/ast_json.cpp
  src/thesis/checker.cpp
  src/thesis/cli.cpp
  src/thesis/cmd_new.cpp
  src/thesis/cmd_docs.cpp
  src/thesis/cmd_package.cpp
  src/thesis/cmd_test.cpp
  src/thesis/builtin_enums.cpp
  src/thesis/package_hash.cpp
  src/thesis/parser_decl.cpp
  src/thesis/semver.cpp
  src/thesis/registry.cpp
  src/thesis/types_bit.cpp
  src/thesis/types_sized.cpp
  src/thesis/types_io_call.cpp
  src/thesis/emit_bit.cpp
  src/thesis/emit_sized.cpp
  src/thesis/codegen.cpp
  src/thesis/codes.cpp
  src/thesis/emit.cpp
  src/thesis/emit_types.cpp
  src/thesis/emit_runtime.cpp
  src/thesis/emit_expr.cpp
  src/thesis/emit_calls.cpp
  src/thesis/emit_functions.cpp
src/thesis/emit_json.cpp
  src/thesis/emit_test.cpp
  src/thesis/emit_equality.cpp
  src/thesis/emit_hash.cpp
  src/thesis/emit_values.cpp
  src/thesis/emit_boxed.cpp
  src/thesis/emit_format.cpp
  src/thesis/emit_ownership.cpp
  src/thesis/emit_tasks.cpp
  src/thesis/emit_heap.cpp
  src/thesis/emit_closure.cpp
  src/thesis/emit_recursive.cpp
  src/thesis/emit_collections.cpp
  src/thesis/emit_float.cpp
  src/thesis/emit_numeric.cpp
  src/thesis/emit_numeric_const.cpp
  src/thesis/emit_text.cpp
  src/thesis/emit_list_ops.cpp
  src/thesis/examples.cpp
  src/thesis/error.cpp
  src/thesis/format.cpp
  src/thesis/source_format.cpp
  src/thesis/host.cpp
  src/thesis/jit.cpp
  src/thesis/jit_unwind.cpp
  src/thesis/imports.cpp
  src/thesis/last_use.cpp
  src/thesis/lexer.cpp
  src/thesis/out.cpp
  src/thesis/parser.cpp
  src/thesis/parser_expr.cpp
  src/thesis/package.cpp
  src/thesis/supply.cpp
  src/thesis/run.cpp
  src/thesis/toolchain.cpp
  src/thesis/ty.cpp
  src/thesis/types.cpp
  src/thesis/types_resolve.cpp
  src/thesis/types_generics.cpp
  src/thesis/types_compat.cpp
  src/thesis/types_check.cpp
  src/thesis/types_infer.cpp
  src/thesis/types_call.cpp
  src/thesis/types_equality.cpp
  src/thesis/types_examples.cpp
  src/thesis/types_example_constants.cpp
  src/thesis/types_collections.cpp
  src/thesis/types_numeric.cpp
  src/thesis/types_recursive.cpp
  src/thesis/generics.cpp
  src/thesis/utf8.cpp)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# 官方 Windows 预编译包不带 zlib / zstd,LLVMSupport.lib 却仍然引用它们的 C 符号
# （压缩只在写 bitcode / 调试信息时才用到）。占位实现里 crc32 是真的
# ——COFF 出码要拿它算 checksum,其余一律 abort,好过静默走错分支。
set(THESIS_COMPAT_SOURCES "")
# Real, pinned zlib/zstd provider objects now satisfy LLVM's compression symbols.
# Do not link the former aborting compression stubs beside real providers.

# `/utf-8` 挂在**目录级**,不是逐个目标挂。
#
# 这个项目所有源码的注释都是中文。没有这个选项时 cl 按系统页(936/GBK)
# 解字节,把中文尾字节误当成 `"`、`{`、`}` 或行尾,于是编译器看到的语法
# 和文件里写的完全不是一回事 —— 报的错会指向根本不存在的成员。
# 逐个目标挂过一次就漏一次(new 出来的测试目标又踩同一个坑),
# 所以这里一次性覆盖本目录下所有目标。
if(MSVC)
  add_compile_options(/utf-8)
endif()

# AOT runtime deliberately excludes compiler TLS providers and native test resolvers.
# 纤程切换是手写汇编：macOS arm64 的 ucontext 不可用，POSIX 上只能自己切。
if(NOT WIN32)
  enable_language(ASM)
  set(THESIS_FIBER_ASM runtime/fiber_switch.S)
endif()

add_library(thesis_collections STATIC ${THESIS_FIBER_ASM} runtime/fiber_switch.cpp runtime/memory.cpp runtime/task.cpp runtime/sched.cpp runtime/poller.cpp runtime/poller_posix.cpp runtime/text.cpp runtime/text_ops.cpp runtime/list_ops.cpp runtime/bytes.cpp runtime/float.cpp runtime/collections.cpp runtime/test_report.cpp runtime/trap.cpp runtime/capability.cpp runtime/tape.cpp runtime/numeric.cpp runtime/json.cpp)
add_executable(collections_runtime_tests tests/collections_runtime.cpp tests/value_collections_runtime.cpp
  tests/collection_semantics.cpp tests/runtime_type_resolver.cpp tests/memory_runtime.cpp tests/float_runtime.cpp
  tests/text_runtime.cpp tests/list_runtime.cpp)
find_package(Threads REQUIRED)
target_link_libraries(thesis_collections PUBLIC Threads::Threads)
include(cmake/ServiceCodecs.cmake)
target_link_libraries(collections_runtime_tests PRIVATE thesis_collections)

# ROADMAP 2.3：文件与流的运行时契约（含 NUL / 非 UTF-8 / 原子写 / 行尾）。
# 单开一个目标而不是塞进上面那个：这些用例只碰 `runtime/` 的几个新原语，
# 跟集合/浮点的语义没有关系，失败时能一眼看出是哪一块坏了。
add_executable(fs_stream_tests tests/fs_stream.cpp tests/runtime_type_resolver.cpp)
target_link_libraries(fs_stream_tests PRIVATE thesis_collections)

# ---- 独立工作包：线性时间正则（`regex_match` / `regex_find` / `regex_replace`）----
#
# 和 4.5 / 7.6 同一个追加方式：新文件用 `target_sources` 追加。
#   * `runtime/regex.cpp`：解析 + Thompson 构造 + Pike VM（O(n·m)，无 ReDoS）；
#   * `src/thesis/emit_regex.cpp`：三个内建的 `Result<…, RegexError>` 组装。
# 测试只碰运行期原语（匹配/查找/替换/捕获/非法 pattern 的位置/码点下标/
# 10 万字符的 ReDoS 回归）；语法层的端到端在 `examples/regex.ths`。
target_sources(thesis_collections PRIVATE runtime/regex.cpp)
add_executable(regex_tests tests/regex.cpp tests/runtime_type_resolver.cpp)
target_link_libraries(regex_tests PRIVATE thesis_collections)
add_test(NAME regex COMMAND regex_tests)
set_tests_properties(regex PROPERTIES TIMEOUT 120)

add_executable(service_codecs_tests tests/service_codecs.cpp tests/runtime_type_resolver.cpp)
target_link_libraries(service_codecs_tests PRIVATE thesis_collections)
add_test(NAME service_codecs COMMAND service_codecs_tests)
set_tests_properties(service_codecs PROPERTIES TIMEOUT 120)

add_library(thesis_lib STATIC ${THESIS_FRONTEND_SOURCES} ${THESIS_COMPAT_SOURCES})
# LLVM 是 `-fno-rtti` 构建的：继承它的 `SectionMemoryManager` 会引用一个没人导出的 `typeinfo`。这个文件只做适配，不碰 `llvm::cast`，所以单独关掉 RTTI；别的文件保持开启。
if(MSVC)
  set_source_files_properties(src/thesis/jit_unwind.cpp PROPERTIES COMPILE_OPTIONS "/GR-")
else()
  set_source_files_properties(src/thesis/jit_unwind.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")
endif()
target_compile_definitions(thesis_lib PUBLIC THESIS_VERSION="${PROJECT_VERSION}")
add_dependencies(thesis_lib thesis_collections)
# 独立工作包：三个正则内建的 `Result<…, RegexError>` 组装（见上文注释）。
target_sources(thesis_lib PRIVATE src/thesis/emit_regex.cpp)
target_sources(thesis_lib PRIVATE src/thesis/emit_service.cpp src/thesis/types_service.cpp)
# 运行时(.lib)同时以两种身份存在:
#   1. 链接期给**产物**用的路径(THESIS_COLLECTIONS_RUNTIME,给 toolchain 的 clang 链接);
#   2. 链进 thesis_lib 本身 —— jit.cpp 要拿运行时函数的地址注册给 JIT,
#      这一步必须在链接期就有符号,而不是靠外部链接器事后挂上去。
target_link_libraries(thesis_lib PUBLIC thesis_collections)

# host 侧的 `thesis_type_info` 提供者：`runtime/memory.cpp`、`runtime/collections.cpp`、
# `runtime/list_ops.cpp` 只**声明**它，定义在 `src/thesis/runtime_types_host.cpp`
# （该文件末尾写明了「只链进编译器/host，不进 AOT 运行期归档」）。
#
# 它单独成一个库、而不是留在 `thesis_lib` 的源码列表里，是因为这里是一个
# **静态库循环**：`thesis_collections` 引用 `thesis_type_info`，而定义它的是
# host 侧目标文件。MSVC 的链接器会在所有库里反复解析，所以 Windows 一直没暴露；
# GNU ld 与 ld64 都是**单趟**扫描：可执行文件如果没有引用
# `thesis::getRuntimeTypes` / `thesis::setRuntimeTypes`，`thesis_lib` 里那个
# 目标文件就不会被取出来；等排在后面的 `thesis_collections` 提出
# 「要 thesis_type_info」时，`thesis_lib` 已经扫过去了 → undefined reference。
# （`typed_example_tests` 就是这么在 Linux 上挂的：它只起 thesis 子进程，
# 从不调用运行期原语，于是恰好一个来自 `thesis_lib` 的符号都不需要。）
#
# 把提供者做成独立库并排在 `thesis_collections` **之后**，解析顺序就与
# 「链接器是否回扫」无关；Windows 上只是多扫一个库（符号已解析，不会被取出），
# 目标文件集合与语义都不变。
add_library(thesis_host_types STATIC src/thesis/runtime_types_host.cpp)
target_include_directories(thesis_host_types PRIVATE src)
# 这里**故意**不写 `target_link_libraries(thesis_host_types PRIVATE thesis_collections)`：
# 那个声明会让 CMake 把 `thesis_collections` 排到提供者**之后**（被依赖者排在后面），
# 正好和 GNU ld 单趟扫描需要的顺序相反。提供者只在 `thesis_collections` 已经
# 提出符号需求之后才需要被扫到；它引用的 `thesis_builtin_type_info` 由
# `runtime/memory.cpp`（同一批被拉起的运行期目标文件）定义，顺序天然成立。
target_link_libraries(thesis_lib INTERFACE thesis_host_types)

target_compile_definitions(thesis_lib PRIVATE THESIS_COLLECTIONS_RUNTIME="$<TARGET_FILE:thesis_collections>")
target_include_directories(thesis_lib PUBLIC src ${LLVM_INCLUDE_DIRS})
target_compile_definitions(thesis_lib PUBLIC ${LLVM_DEFINITIONS_LIST})

# 只链代码生成真正需要的组件:core/irbuilder + 优化管线 + 目标码生成。
llvm_map_components_to_libnames(llvm_libs
  core support target passes analysis transformutils ipo instcombine
  aggressiveinstcombine scalaropts vectorize objcarcopts coroutines
  option mc mcparser
  # `run` 的常驻 JIT:orcjit = ExecutionEngine + ORC + RuntimeDyld + JITLink。
  # 代码生成那部分和上面共用,所以这里只是多一个执行面,不是第二套后端。
  # 只列宿主可能用到的两个目标后端；`native` 在部分 LLVM 包里展开不完整。
  executionengine orcjit bitreader bitwriter
  x86desc x86info x86codegen x86asmparser
  aarch64desc aarch64info aarch64codegen aarch64asmparser aarch64utils)
# `codegen.cpp` 只初始化本机目标（`InitializeNativeTarget`），项目没有
# `--target` / 交叉编译；因此非 Windows 平台不必把 LLVM 的全部后端都链进来。
# `LLVMSupport.a` 仍然引用真 zlib 的符号，链接顺序必须排在 LLVM 静态库之后。
if(NOT WIN32)
  find_package(ZLIB REQUIRED)
  list(APPEND llvm_libs ZLIB::ZLIB)
endif()
target_link_libraries(thesis_lib PUBLIC ${llvm_libs})

# /wd4624 /wd4265 /wd4291:LLVM 头文件在 MSVC 下的噪音。
# (`/utf-8` 已经在上面按目录挂过了,这里不再重复。)
if(MSVC)
  target_compile_options(thesis_lib PUBLIC /wd4624 /wd4265 /wd4291)
endif()

add_executable(thesis src/main.cpp)
target_link_libraries(thesis PRIVATE thesis_lib)

# 3.3 语言服务器：独立可执行文件（设计稿 specs/lsp-design.md §1）。
#
# 为什么不塞进 `thesis` 的子命令：`thesis` 的每个子命令都是「跑一次就退出」
# 的批处理形状，而 LSP 是常驻、双向、无限循环。独立二进制让编辑器只需
# 要一条命令串（`thesis-lsp`），也不用给协议开一个 `thesis lsp` 的壳。
#
# 源文件在 src/lsp/，**不进 `THESIS_FRONTEND_SOURCES`**：那个列表是编译器的
# 前端，LSP 是它的消费者，方向不能反。
#
# 拆成库 + 薄 main：测试要在**进程内**驱动 `Server`（不起子进程、不写
# 帧解析的客户端），所以 `Server` 必须能从测试里链得到。
add_library(thesis_lsp STATIC src/lsp/json.cpp src/lsp/server.cpp src/lsp/bigstack.cpp)
target_link_libraries(thesis_lsp PUBLIC thesis_lib)
add_executable(thesis-lsp src/lsp/main.cpp)
target_link_libraries(thesis-lsp PRIVATE thesis_lsp)

# 测试可执行文件在 tests/ 里；三个都要在项目根目录跑:fixtures/ 和
# tests/diagnostics.golden.json 里的路径是相对的,诊断文本里的文件名也因此和快照一致。
add_executable(unit_tests tests/unit.cpp)
target_link_libraries(unit_tests PRIVATE thesis_lib)

# 这两个是「跑真可执行文件」的集成测试,只需要工具层(找 clang、起子进程),
# 但共用 thesis_lib 里的实现,免得平台代码写两遍。
add_executable(phase3_tests tests/phase3.cpp)
target_link_libraries(phase3_tests PRIVATE thesis_lib)

add_executable(generic_tests tests/generics.cpp)
target_link_libraries(generic_tests PRIVATE thesis_lib)

add_executable(module_tests tests/modules.cpp)
target_link_libraries(module_tests PRIVATE thesis_lib)

add_executable(cli_tests tests/cli.cpp)
target_link_libraries(cli_tests PRIVATE thesis_lib)

add_executable(golden_tests tests/golden.cpp)
target_link_libraries(golden_tests PRIVATE thesis_lib)

add_executable(formatter_tests tests/formatter.cpp)
target_link_libraries(formatter_tests PRIVATE thesis_lib)

add_executable(typed_example_tests tests/typed_examples.cpp)
target_link_libraries(typed_example_tests PRIVATE thesis_lib)

add_executable(memory_tests tests/memory.cpp)
target_link_libraries(memory_tests PRIVATE thesis_lib)

add_executable(memory_jit_tests tests/memory_jit.cpp)
target_link_libraries(memory_jit_tests PRIVATE thesis_lib)

# 2.10：最后使用转移的判据（单测）与端到端拷贝计数（JIT）。
add_executable(last_use_tests tests/last_use.cpp)
target_link_libraries(last_use_tests PRIVATE thesis_lib)

add_executable(last_use_transfer_tests tests/last_use_transfer.cpp)
target_link_libraries(last_use_transfer_tests PRIVATE thesis_lib)

# 模糊测试：随机字节/改写现有 .ths，进程内跑 check 与 format（1.11 标准⑥）。
# 默认迭代数很小，100 万次由 `--iters` 手动指定。
add_executable(fuzz_tests tests/fuzz.cpp)
target_link_libraries(fuzz_tests PRIVATE thesis_lib)

# 标准③：把 explain 正文里的写法拿去做一遍，确认「说的」和「做的」一致。
add_executable(explain_tests tests/explain.cpp)
target_link_libraries(explain_tests PRIVATE thesis_lib)

# 1.12: four trap classes end to end (exit code 70 + first two stderr lines + location).
add_executable(trap_tests tests/trap.cpp)
target_link_libraries(trap_tests PRIVATE thesis_lib)

# 6.5：陷阱与未处理 Err 的三层调用链、日志示例（假能力）、JSON 诊断不变。
add_executable(observability_tests tests/observability.cpp)
target_link_libraries(observability_tests PRIVATE thesis_lib)

# 4.3: trait 是静态分发（无 vtable），且「明确不做」的几样是硬错误。
add_executable(trait_dispatch_tests tests/trait_dispatch.cpp)
target_link_libraries(trait_dispatch_tests PRIVATE thesis_lib)

# 1.13: every ```thesis block in the repo docs must pass `thesis check`.
add_executable(docs_block_tests tests/docs_blocks.cpp)
target_link_libraries(docs_block_tests PRIVATE thesis_lib)

# 1.13 standards 3 and 4: doc/diagnostic-code cross-check, grammar production coverage.
add_executable(docs_codes_tests tests/docs_codes.cpp)
target_link_libraries(docs_codes_tests PRIVATE thesis_lib)
add_executable(grammar_tests tests/grammar.cpp)
target_link_libraries(grammar_tests PRIVATE thesis_lib)

# 5.4: the standard library reference must cover every builtin the compiler knows
# (the compiler-side list feeds the check), and every documented example is
# compiled and run. json.cpp comes from the LSP target; the test only needs the
# parser, so it is compiled in directly instead of linking thesis_lsp.
add_executable(stdlib_docs_tests tests/stdlib_docs.cpp src/lsp/json.cpp)
target_link_libraries(stdlib_docs_tests PRIVATE thesis_lib)

# 5.3 ②：纯标量函数的 IR 里没有计数调用。读 `thesis emit` 的文本，
# 不跑程序、不改编译器语义。
add_executable(ir_scalar_tests tests/ir_scalar.cpp)
target_link_libraries(ir_scalar_tests PRIVATE thesis_lib)

enable_testing()
add_test(NAME phase3 COMMAND phase3_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME generics COMMAND generic_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME formatter COMMAND formatter_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME modules COMMAND module_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME collections_runtime COMMAND collections_runtime_tests)
add_test(NAME fs_stream COMMAND fs_stream_tests)

# ROADMAP 6.2：网络（阻塞 TCP）与脚本化的假网络。
# 两个 ctest 用例共用一个可执行文件：
#   net_runtime —— 只跑运行期原语（回环 + 假网络 + 原因码），无参数；
#   net_http    —— 额外把 thesis.exe 交给 `thesis_server_serves_http`，
#                  真跑一遍 `thesis run examples/net-http.ths --once <端口>`。
add_executable(net_tests tests/net.cpp)
target_link_libraries(net_tests PRIVATE thesis_lib)
add_dependencies(net_tests thesis)
add_test(NAME net_runtime COMMAND net_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(net_runtime PROPERTIES TIMEOUT 120)
add_test(NAME net_http COMMAND net_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(net_http PROPERTIES TIMEOUT 180)

# 6.2 的 HTTP 客户端（specs/stdlib2-design.md §4）。两个 ctest 用例共用一个
# 可执行文件，和 net_tests 同一套做法：
#   http_runtime —— 纯解析（状态行/头/Content-Length/chunked/8 MiB 上限/URL 边界）
#                   加假网络的预置响应路径，**不碰套接字**；
#   http_client  —— 本机回环服务器（只碰 127.0.0.1，端口由内核挑）真跑请求。
add_executable(http_tests tests/http.cpp)
target_link_libraries(http_tests PRIVATE thesis_lib)
add_test(NAME http_runtime COMMAND http_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(http_runtime PROPERTIES TIMEOUT 120)
add_test(NAME http_client COMMAND http_tests --client WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(http_client PROPERTIES TIMEOUT 120)
# 三个可执行文件都要在项目根目录跑:fixtures/ 和 tests/diagnostics.golden.json
# 里的路径是相对的,诊断文本里的文件名也因此和快照一致。
add_test(NAME unit COMMAND unit_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME cli COMMAND cli_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME golden COMMAND golden_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME typed_examples COMMAND typed_example_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME memory COMMAND memory_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(memory PROPERTIES TIMEOUT 600)
add_test(NAME memory_jit COMMAND memory_jit_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(memory_jit PROPERTIES TIMEOUT 120)
add_test(NAME last_use COMMAND last_use_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(last_use PROPERTIES TIMEOUT 120)
add_test(NAME last_use_transfer COMMAND last_use_transfer_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(last_use_transfer PROPERTIES TIMEOUT 300)
add_test(NAME fuzz COMMAND fuzz_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(fuzz PROPERTIES TIMEOUT 300)
add_test(NAME explain COMMAND explain_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME traps COMMAND trap_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME observability COMMAND observability_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME trait_dispatch COMMAND trait_dispatch_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
# 3.3：LSP 在进程内驱动（不经 stdin/stdout），所以能进 CTest。
add_executable(lsp_tests tests/lsp.cpp)
target_link_libraries(lsp_tests PRIVATE thesis_lsp)
add_test(NAME lsp COMMAND lsp_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME docs_blocks COMMAND docs_block_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME docs_codes COMMAND docs_codes_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME grammar COMMAND grammar_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME stdlib_docs COMMAND stdlib_docs_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
# 5.4 的文档门：`docs/stdlib/*.md` 必须与生成器逐字节一致。少了这一条，
# 实现改了、生成页没重跑，读者看到的就是过时的参考——而这门语言的卖点
# 正是「读文档就够」。
find_program(THESIS_PYTHON3 NAMES python3 python)
if(THESIS_PYTHON3 AND NOT WIN32)
  add_test(NAME stdlib_docs_generated
           COMMAND ${THESIS_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/../tools/gen_stdlib_docs.py --check
           WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(stdlib_docs_generated PROPERTIES
                       ENVIRONMENT "THESIS_BIN=$<TARGET_FILE:thesis>")
endif()

# 6.7 录制重放：真运行 → 磁带 → 重放，外加错序/缺项/坏磁带三条陷阱。
add_executable(record_replay_tests tests/record_replay.cpp)
target_link_libraries(record_replay_tests PRIVATE thesis_lib)
add_test(NAME record_replay COMMAND record_replay_tests $<TARGET_FILE:thesis>
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(record_replay PROPERTIES TIMEOUT 300)

# 4.1 调 C 库：extern fn 的四条验收（ROADMAP-DETAIL §4.1）。
# 跑真的 thesis 可执行文件：反例四件事、example 正例、T0467 链接期诊断。
# `ffi_crash_support` 是验收③用的「故意崩」的外部函数库：ffi_tests 把它的
# 路径写进 library 子句、链接进产物，再断言崩溃报告点名了那个外部函数。
add_library(ffi_crash_support STATIC tests/support/ffi_crash.cpp)
# `zlib_compat` 是验收①的替代库：本机没有系统 zlib，用同算法最小实现，
# 用 zlib 官方文档的标准测试向量验证（见验收记录）。
add_library(zlib_compat STATIC tests/support/zlib_compat.cpp)
add_executable(ffi_tests tests/ffi.cpp)
target_link_libraries(ffi_tests PRIVATE thesis_lib zlib_compat)
add_dependencies(ffi_tests ffi_crash_support)
add_test(NAME ffi COMMAND ffi_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# 4.1 的 ForeignHandle 切片（specs/foreign-handle-design.md）：C 侧分配的不透明
# 句柄经 extern fn 创建、透传、使用、释放。`ffi_handle_support` 是只做这几件事的
# 最小 C 库；`ffi_handle_tests` 生成 .ths 并断言 example 通过、非法位置被拒。
add_library(ffi_handle_support STATIC tests/support/ffi_handle_support.cpp)
add_executable(ffi_handle_tests tests/ffi_handle.cpp)
target_link_libraries(ffi_handle_tests PRIVATE thesis_lib)
add_dependencies(ffi_handle_tests ffi_handle_support)
add_test(NAME ffi_handle COMMAND ffi_handle_tests $<TARGET_FILE:thesis>
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# 数据库驱动的最小形状：内存表引擎，走 thesis 自己的 extern fn + ForeignHandle。
# 库是 `tests/support/db_support.cpp`；例子在 `examples/db.ths`，测试把库路径注入进去。
add_library(db_support STATIC tests/support/db_support.cpp)

# 版本号与区间（`semver.h`）：`thesis add --version` 挑 tag 的唯一依据，此前零测试。
add_executable(semver_tests tests/semver.cpp)
target_link_libraries(semver_tests PRIVATE thesis_lib)
add_test(NAME semver COMMAND semver_tests)

# 注册表索引：解析、版本选择、地址推导（specs/registry-design.md §7）。
add_executable(registry_tests tests/registry.cpp)
target_link_libraries(registry_tests PRIVATE thesis_lib)
add_test(NAME registry COMMAND registry_tests)

add_executable(db_tests tests/db.cpp)
target_link_libraries(db_tests PRIVATE thesis_lib)
add_dependencies(db_tests db_support thesis)
add_test(NAME db COMMAND db_tests $<TARGET_FILE:thesis>
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})


# 4.2 包管理：内容哈希的规范化口径、thesis.toml / thesis.lock 的解析与生成，
# 以及 add / fetch / api-diff / docs 四条命令的端到端行为。
#
# `package_tests` 要起真 `thesis` 可执行文件。需要 git 的用例在 git 不在 PATH 上
# 时跳过；需要 clang 的那一条（api-diff 跑旧 example）在没装 LLVM 时跳过 ——
# 和 cli_tests 一个规矩：环境问题不该让代码看起来错了。
add_executable(package_tests tests/package.cpp)
target_link_libraries(package_tests PRIVATE thesis_lib)
add_test(NAME package COMMAND package_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(package PROPERTIES TIMEOUT 300)

# 6.8 增量编译：多包夹具上的按包构建。
#
# 夹具在临时目录里自建（`app` 依赖 `lib`），源码会被改，所以不能碰仓库里的
# fixtures；缓存目录也换成临时目录，不写用户的 `%LOCALAPPDATA%\thesis\cache`。
# 断言的是 `build --stats` 的命中行、可执行文件输出、以及热缓存复用下来的
# `.obj` 与全量构建同名 `.obj` 逐字节相同（exe 不比较：COFF 头里有时间戳）。
add_executable(incremental_tests tests/incremental.cpp)
target_link_libraries(incremental_tests PRIVATE thesis_lib)
add_test(NAME incremental COMMAND incremental_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(incremental PROPERTIES TIMEOUT 300)

# 5.5 供应链：`thesis audit` 的能力汇总，以及 `add` 升级时的新增能力提示。
#
# 和 `package_tests` 同形状：
#   * 进程内调 `supply.cpp`（公开签名 → 能力集合、path 依赖图）—— 不需要 git，
#     每次都跑；
#   * 起真 `thesis`：path 依赖的 audit 不用 git；git 依赖的升级提示用本地
#     `git init` 的临时仓库（v1 只有 Fs、v2 新增 Net）。git 不在 PATH 上时跳过
#     需要 git 的用例，环境问题不该让测试失败。
add_executable(supply_tests tests/supply.cpp)
target_link_libraries(supply_tests PRIVATE thesis_lib)
add_test(NAME supply COMMAND supply_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(supply PROPERTIES TIMEOUT 300)

# ROADMAP 7.4：数值。三个新类型（Decimal / BigInt / FloatArray）。
#
# 两个目标，测的不是一回事：
#   * numeric_ops_tests   —— 纯算法层（`runtime/numeric_ops.h`）。只依赖标准库，
#     不碰运行期堆、不碰编译器。它先钉死十进制定点运算和 Knuth 除法，再接进
#     别处 —— 这两块是「写错了就悄悄错」的地方。
#   * numeric_runtime_tests —— 运行期原语（`runtime/numeric.cpp`）。上堆、边缘
#     检查、引用计数回基线、值语义的拷贝规则。
#   * numeric —— 端到端的验收（`tests/numeric.cpp`）：example 全过、逐例 leak、
#     反例夹具的三种格式都带预期的诊断码。
add_executable(numeric_ops_tests tests/numeric_ops.cpp)
# 算法层不需要任何运行期符号，单独成目标是为了能在一秒内跑完、并且证明它
# **没有**依赖运行时（这是「编译期和运行期共用同一份实现」的前提）。
add_test(NAME numeric_ops COMMAND numeric_ops_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(numeric_runtime_tests tests/numeric_runtime.cpp tests/runtime_type_resolver.cpp)
target_link_libraries(numeric_runtime_tests PRIVATE thesis_collections)
add_test(NAME numeric_runtime COMMAND numeric_runtime_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# 端到端：跟 cli/phase3 同一形状（跑真可执行文件）。
add_executable(numeric_tests tests/numeric.cpp)
target_link_libraries(numeric_tests PRIVATE thesis_lib)
add_dependencies(numeric_tests thesis)
add_test(NAME numeric COMMAND numeric_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(numeric PROPERTIES TIMEOUT 600)

# 7.2 单文件脚本：文件头 `#!dep` 的依赖声明，以及「一条命令跑起来 / 第二次不联网」。
#
# 一个目标，两层（和 `package_tests` 同形状）：
#   * 进程内的头部解析（`readScriptHeader`）—— 不需要 git 也不需要 clang，所以每次
#     都能跑，把每一条 T0473 钉住；
#   * 端到端跑真 `thesis`：依赖是本地 `git init` 的临时仓库，**全程不联网**。
#     验收②（第二次不联网）用「把依赖仓库删掉再 run --offline」来模拟断网。
#
# 需要 git 的用例在 git 不在 PATH 上时跳过 —— 和 cli_tests / package_tests 一个规矩：
# 环境问题不该让代码看起来错了。
add_executable(script_tests tests/script.cpp)
target_link_libraries(script_tests PRIVATE thesis_lib)
add_dependencies(script_tests thesis)
add_test(NAME script COMMAND script_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(script PROPERTIES TIMEOUT 300)

# ROADMAP 7.3：交互（example workbench）。
#
# 本文件前面没动：新源文件用 target_sources 追加，这样「在末尾追加」是真的，
# 而不是把一个已有列表重写一遍。
# 它要链进 thesis_lib —— `thesis workbench` / `thesis example add` 走的就是这一层；
# 测试也要在进程内直接驱动（和 lsp 一样的理由：常驻循环没法从子进程里测）。
target_sources(thesis_lib PRIVATE src/thesis/workbench.cpp)

# ROADMAP 7.3 的验收：受影响集合、一键存 example、进程内跑 example。
#
# 全部在**进程内**驱动（不起子进程、不调 clang、不落 `.obj`）—— 正因为如此，
# 这个目标本身也是「这条路上没有链接器」的证据。
add_executable(workbench_tests tests/workbench.cpp)
target_link_libraries(workbench_tests PRIVATE thesis_lib)
add_dependencies(workbench_tests thesis)
add_test(NAME workbench COMMAND workbench_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
# `examples/tabular.ths` 里写（既是库也是示例），所以这个目标做的是**端到端验收**：
# 跑真 `thesis.exe`，断言 example 全过、往返一致、两条聚合路径同一个答案。
#
# 三条验收各对应一节：
#   * ① CSV 往返：`csv_parse(csv_text(frame)) == Ok(frame)` + 文本侧幂等
#   * ② 分组汇总：三种聚合 × 两种数值类型；十万行规模与 C++ 算的期望值逐桶对；
#        真的 1 GB 由环境变量 `THESIS_TABULAR_BENCH` 指定文件来跑（默认跳过，
#        和 2.3 的 `THESIS_SKIP_BIG` 同一个规矩：环境问题不该让代码看起来错了）
#   * ③ Arrow / Parquet **未接**：断言 `parquet_available()` 恒为 false
#
# 非 UTF-8 与十万行那两条要真的读文件：语言里造不出非法 UTF-8 的 `Bytes`，
# 所以测试把库拼上一小段 `main` 写进临时目录再跑。
add_executable(tabular_tests tests/tabular.cpp)
target_link_libraries(tabular_tests PRIVATE thesis_lib)
add_dependencies(tabular_tests thesis)
add_test(NAME tabular COMMAND tabular_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(tabular PROPERTIES TIMEOUT 900)
# ---- ROADMAP 4.5：标准库第二层（子进程、时间）----
#
# 两个新文件按 `target_sources` 追加，而不是去改上面那两张源文件清单：
# 追加一个新文件不该让那两行变长，也不该为了插一行而重排整份 CMakeLists。
target_sources(thesis_lib PRIVATE src/thesis/emit_stdlib2.cpp)
target_sources(thesis_collections PRIVATE runtime/process.cpp)
target_sources(thesis_collections PRIVATE runtime/clock.cpp)

# ROADMAP 4.5：标准库第二层（子进程 + 时间）。
#
# 一个目标，两层：`examples/stdlib2.ths` 的假能力路径（不起真进程），
# 加上这个测试自己起的**真** `Process` / 真 `Clock`。需要真命令的用例在
# 没有 shell 时跳过 —— 和 cli_tests 一个规矩：环境问题不该让代码看起来错了。
add_executable(stdlib2_tests tests/stdlib2.cpp)
target_link_libraries(stdlib2_tests PRIVATE thesis_lib)
add_dependencies(stdlib2_tests thesis)
add_test(NAME stdlib2 COMMAND stdlib2_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(stdlib2 PROPERTIES TIMEOUT 300)

# ---- ROADMAP 7.6：自动化（路径匹配 + 环境 + tools/build.ths）----
#
# 和 4.5 同一个追加方式：新源文件用 `target_sources` 追加，上面那两张清单一行不动。
#   * `runtime/path_match.cpp`：纯内建 `path_match` 的实现（码点级、三通配符）。
#   * `runtime/env.cpp`：`Env` 能力的三条原语（假表的建/预置，以及真假合流入口
#     `thesis_env_lookup`）。真的那一半仍然复用 2.3 的 `thesis_env_get`，一行不改。
#   * `src/thesis/emit_automation.cpp`：这四条的发射（分派在 emit_calls.cpp）。
target_sources(thesis_lib PRIVATE src/thesis/emit_automation.cpp)
target_sources(thesis_collections PRIVATE runtime/path_match.cpp)
target_sources(thesis_collections PRIVATE runtime/env.cpp)

# ---- ROADMAP 6.2：网络能力 `Net` ----
#
# 和 4.5 / 7.6 同一个追加方式：
#   * `runtime/net.cpp`：阻塞 TCP（Winsock2 / BSD sockets）+ 脚本化的假网络；
#   * `src/thesis/emit_net.cpp`：七个 `net_*` 与四个 `fake_net*` 的发射
#     （分派在 emit_calls.cpp）。
# Windows 上这个静态库要 `ws2_32`：PUBLIC 是为了让所有链到它的可执行文件
# （thesis、各测试）自动带上，不用逐个目标补。
target_sources(thesis_lib PRIVATE src/thesis/emit_net.cpp)
target_sources(thesis_collections PRIVATE runtime/net.cpp)
add_executable(net_resource_tests tests/net_resources.cpp tests/runtime_type_resolver.cpp)
target_link_libraries(net_resource_tests PRIVATE thesis_collections)
add_test(NAME net_resources COMMAND net_resource_tests)
set_tests_properties(net_resources PROPERTIES ENVIRONMENT "THESIS_WORKERS=1" TIMEOUT 30)
add_test(NAME net_resources_poll COMMAND net_resource_tests)
set_tests_properties(net_resources_poll PROPERTIES ENVIRONMENT "THESIS_WORKERS=1;THESIS_IO=poll" TIMEOUT 30)
add_test(NAME net_resources_thread COMMAND net_resource_tests)
set_tests_properties(net_resources_thread PROPERTIES ENVIRONMENT "THESIS_WORKERS=1;THESIS_SCHED=thread" TIMEOUT 30)
add_test(NAME net_resource_scope COMMAND thesis run ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/net-resource-scope.ths)
set_tests_properties(net_resource_scope PROPERTIES PASS_REGULAR_EXPRESSION "true" TIMEOUT 30)
add_test(NAME net_resource_examples COMMAND thesis test ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/net-resource-scope.ths)
set_tests_properties(net_resource_examples PROPERTIES TIMEOUT 30)
add_executable(net_resource_diagnostic_tests tests/net_resource_diagnostics.cpp)
target_link_libraries(net_resource_diagnostic_tests PRIVATE thesis_lib)
add_test(NAME net_resource_diagnostics COMMAND net_resource_diagnostic_tests $<TARGET_FILE:thesis>)
set_tests_properties(net_resource_diagnostics PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} TIMEOUT 30)
if(WIN32)
  target_link_libraries(thesis_collections PUBLIC ws2_32)
endif()

# ---- 6.2 的 HTTP 客户端（specs/stdlib2-design.md §4）----
#
# 和 4.5 / 7.6 / 6.2 同一个追加方式：
#   * `runtime/http.cpp`：URL 解析、请求构造、响应解析（Content-Length /
#     chunked / 读到连接关闭 / 8 MiB 上限）与假网络的预置响应表；传输层只借
#     `runtime/net.cpp` 的原语，不自己开套接字；
#   * `src/thesis/emit_http.cpp`：`http_get` / `http_post` 与 `fake_net_response`
#     的发射（分派在 emit_calls.cpp）。
target_sources(thesis_lib PRIVATE src/thesis/emit_http.cpp)
target_sources(thesis_lib PRIVATE src/thesis/emit_http_service.cpp)
target_sources(thesis_collections PRIVATE runtime/http.cpp runtime/http_pool.cpp runtime/http_server.cpp runtime/http_server_protocol.cpp runtime/http_service.cpp runtime/http_stream.cpp)

add_executable(thesis-http src/http_server_main.cpp)
target_link_libraries(thesis-http PRIVATE thesis_lib)
add_executable(http_server_protocol_tests tests/http_server_protocol.cpp)
target_link_libraries(http_server_protocol_tests PRIVATE thesis_collections)
add_test(NAME http_server_protocol COMMAND http_server_protocol_tests)
set_tests_properties(http_server_protocol PROPERTIES TIMEOUT 15 LABELS "net")
add_test(NAME http_service COMMAND thesis test --leak-check ../examples/http_service.ths
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(http_service PROPERTIES TIMEOUT 30 LABELS "net")
add_executable(http_service_type_tests tests/http_service_types.cpp)
target_link_libraries(http_service_type_tests PRIVATE thesis_lib)
add_test(NAME http_service_types COMMAND http_service_type_tests $<TARGET_FILE:thesis>
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(http_service_types PROPERTIES TIMEOUT 30 LABELS "net")
add_executable(closure_effect_tests tests/closure_effects.cpp)
target_link_libraries(closure_effect_tests PRIVATE thesis_lib)
add_test(NAME closure_effects COMMAND closure_effect_tests $<TARGET_FILE:thesis>
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(closure_effects PROPERTIES TIMEOUT 30)
add_executable(call_capability_tests tests/call_capabilities.cpp)
target_link_libraries(call_capability_tests PRIVATE thesis_lib)
add_test(NAME call_capabilities COMMAND call_capability_tests $<TARGET_FILE:thesis>
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(call_capabilities PROPERTIES TIMEOUT 60)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME http_service_process COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/http_service_process.py $<TARGET_FILE:thesis>
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(http_service_process PROPERTIES TIMEOUT 60 LABELS "net")
  add_test(NAME http_service_cancel COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/http_service_cancel.py $<TARGET_FILE:thesis>
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(http_service_cancel PROPERTIES TIMEOUT 45 LABELS "net")
  add_test(NAME http_service_tls COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/http_service_tls.py $<TARGET_FILE:thesis>
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(http_service_tls PROPERTIES TIMEOUT 120 LABELS "net")
endif()
if(WIN32)
  add_executable(http_server_integration_tests tests/http_server_integration.cpp)
  target_link_libraries(http_server_integration_tests PRIVATE thesis_lib)
  add_test(NAME http_server_io COMMAND http_server_integration_tests)
  add_test(NAME http_server_poll COMMAND http_server_integration_tests)
  add_test(NAME http_server_block COMMAND http_server_integration_tests)
  add_test(NAME http_server_load COMMAND http_server_integration_tests 256 4)
  set_tests_properties(http_server_io http_server_load PROPERTIES ENVIRONMENT "THESIS_IO=iocp")
  set_tests_properties(http_server_poll PROPERTIES ENVIRONMENT "THESIS_IO=poll")
  set_tests_properties(http_server_block PROPERTIES ENVIRONMENT "THESIS_IO=block")
  set_tests_properties(http_server_io http_server_poll http_server_block http_server_load
    PROPERTIES TIMEOUT 60 LABELS "net")
endif()
# ROADMAP 6.2：TLS 客户端（Windows 自带 SChannel，零第三方依赖）。
#
# 和上面同一条追加方式：新源文件用 `target_sources` 追加，清单一行不动。
# `runtime/tls.cpp` 进 `thesis_collections`（它和 `runtime/net.cpp` 是同一层：
# 都是运行期原语，不是编译器前端），所以它声明的 `thesis_tls_*` 在链接期
# 对所有链到 `thesis_lib` 的可执行文件（含测试）都可见。
#
# `secur32` 给 SChannel（SSPI），`crypt32` 给证书链的建链与 `CERT_CHAIN_POLICY_SSL`
# 校验。两个都是 Windows 系统库，**不是第三方依赖**（设计稿 §1）。
# 只在 Windows 上链：非 Windows 的 `tls.cpp` 每个入口都返回 `Unsupported`，
# 不需要这两个库，也不该为它们放宽「零第三方依赖」这条线。
target_sources(thesis_collections PRIVATE runtime/tls.cpp)
if(WIN32)
  target_link_libraries(thesis_collections PUBLIC secur32 crypt32)
endif()

# ROADMAP 6.2 的 TLS 验收。一个目标、四条用例（`tests/tls.cpp` 文件头写清了）：
#   * 明文对端必须报 `HandshakeFailed`（本进程在 127.0.0.1 上起明文端口）；
#   * 有外网时连 example.com:443，`verify=1` 完成握手并收到 `HTTP/1.1 200`；
#   * 句柄与参数的边界（null / 已关闭 / max_bytes <= 0 / 幂等关闭）；
#   * 无外网（`THESIS_TLS_ONLINE=0` 或裸 TCP 连不上）打印 SKIP 并返回 0。
#
# 和 `net_tests` 一样要链 `thesis_lib`：它要 `thesis_text_from_utf8` 与
# `thesis_bytes_from_raw` 这一整套运行期原语，以及真 `thesis_type_info` 的解析器。
# 不需要 `thesis` 可执行文件 —— 这个用例全程进程内。
add_executable(tls_tests tests/tls.cpp)
target_link_libraries(tls_tests PRIVATE thesis_lib)
add_test(NAME tls_runtime COMMAND tls_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
# 这条用例要跑十几次真实握手（每次现生成密钥）。2026-12-01 实测：单独跑 8–42 s
# 不等，60 s 的上限会被慢网络打穿 —— 那个值当初是照着「握手几毫秒」估的。
# 240 s 留足余量，仍然能在真挂住时收场（用例内部还有 5 s 的等待兜底）。
#
# 另外：`tls.cpp` 里有两类**真实坏证书**的用例（badssl.com），受 `THESIS_TLS_ONLINE`
# 控制。CI 把它设成 0（离线）；本机不设时会走真网络，遇到 TLS 拦截代理时那两条
# 会「连上了」—— 那是代理用自己的证书接管了连接，不是校验失效。
set_tests_properties(tls_runtime PROPERTIES TIMEOUT 240)

# ---- 流式文件 I/O：文件句柄（`FileReader` / `FileWriter`）----
#
# 仍然按「追加」的规矩：只加一个发射文件，上面两张清单一行不动。
# 运行期原语落在已有的 `runtime/capability.cpp`（和 `fs_read` 同一张家表），
# 不新开运行时文件：真假 Fs 的分流逻辑本来就只在那儿有一份。
target_sources(thesis_lib PRIVATE src/thesis/emit_fs_stream.cpp)

# ROADMAP 7.6 的验收：
#   * `path_match` 的正反例（纯内建，例子可以逐条钉语义）；
#   * `env_get(env, name)` 的真假两条路（真进程环境 / 假宿主表）；
#   * `tools/build.ths` 的 `--dry-run`：它打印的命令行必须和 `build.cmd` 一致。
# 真起子进程的用例在没有 shell 时跳过 —— 和 cli_tests / stdlib2 一个规矩。
add_executable(automation_tests tests/automation.cpp)
target_link_libraries(automation_tests PRIVATE thesis_lib)
add_dependencies(automation_tests thesis)
add_test(NAME automation COMMAND automation_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(automation PROPERTIES TIMEOUT 300)

# ---- 工作包 5.1：规格冻结 ----
#
# 两个目标，测的是两件事：
#   * `reserved` —— specs/reserved-words.md 与 lexer.cpp 的词表**逐词双向一致**。
#     纯进程内（不跑 thesis），所以能在一秒内跑完；文档表格被改坏时它先红。
#   * `corpus`   —— specs/regression-corpus/ 的每个 .ths 都能 `thesis check` 通过，
#     且 sha256 与 manifest.json 一致（compatibility.md T4）。
#     只编译、不执行：行为变化归 `thesis test` 与 `api-diff`。
add_executable(reserved_word_tests tests/reserved_words.cpp)
target_link_libraries(reserved_word_tests PRIVATE thesis_lib)
add_test(NAME reserved_words COMMAND reserved_word_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(tuple_tests tests/tuples.cpp)
target_link_libraries(tuple_tests PRIVATE thesis_lib)
add_dependencies(tuple_tests thesis)
add_test(NAME tuples COMMAND tuple_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(tuples PROPERTIES TIMEOUT 300)

add_executable(corpus_tests tests/corpus.cpp)
target_link_libraries(corpus_tests PRIVATE thesis_lib)
add_dependencies(corpus_tests thesis)
add_test(NAME corpus COMMAND corpus_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(corpus PROPERTIES TIMEOUT 600)

add_test(NAME ir_scalar COMMAND ir_scalar_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# 2.7 / 阶段 2 的出口：三个 300 行以上的工具**每个平台**都跑一遍各自的 example。
# 在此之前只有 Windows 上手动跑过；这一条把它们钉进三平台 CI。
foreach(tool tools/lines.ths examples/json_tool.ths examples/csv_tool.ths)
  get_filename_component(tool_name ${tool} NAME_WE)
  add_test(NAME tool_${tool_name}
           COMMAND $<TARGET_FILE:thesis> test ${tool}
           WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
  set_tests_properties(tool_${tool_name} PROPERTIES TIMEOUT 300)
endforeach()

# 2.6 / 2.11 的残留：数组与对象解析曾经是元素级的函数互递归，2000 项就撞栈溢出。
# 这条钉住「几千项必须正常结束」，不带性能断言（那是 last-use-design §3 的另一件事）。
add_test(NAME json_scale
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/json_scale.py $<TARGET_FILE:thesis>
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
set_tests_properties(json_scale PROPERTIES TIMEOUT 900)

# 6.3 B 期：安全点的发射门（有 `spawn` 才有调用；回边按 256 采样）。
add_executable(safepoint_ir_tests tests/safepoint_ir.cpp)
target_link_libraries(safepoint_ir_tests PRIVATE thesis_lib)
add_test(NAME safepoint_ir COMMAND safepoint_ir_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(safepoint_ir PROPERTIES TIMEOUT 120 LABELS "sched")

# ---- 工作包 6.3：B 期里不依赖 6.1 内部结构的内存切片 ----
#
# 两个门，共用一个可执行文件（第二个参数选模式）：
#   * live_baseline —— 代表性 examples 的逐例活对象基线。全量 1025 例留给
#     `memory` 目标（约 24 秒）；这里按闭包/递归/集合/列表/文本/所有权/
#     十万节点链分组采样约一百多例，几秒内跑完，适合每次提交。
#   * release_scale —— 十万节点链、十万元素大列表、十万层闭包链的释放：
#     逐例 leak-check + THESIS_MEMORY_PROFILE 的 RSS 走平（预热后 ±10%）。
#     标签 `memory` / `release` 让 `ctest -L release` 单独跑这条。
add_executable(live_baseline_tests tests/live_baseline.cpp)
target_link_libraries(live_baseline_tests PRIVATE thesis_lib)
add_dependencies(live_baseline_tests thesis)
add_test(NAME live_baseline COMMAND live_baseline_tests $<TARGET_FILE:thesis> baseline
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(live_baseline PROPERTIES TIMEOUT 300 LABELS "memory;leak")
add_test(NAME release_scale COMMAND live_baseline_tests $<TARGET_FILE:thesis> release
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(release_scale PROPERTIES TIMEOUT 300 LABELS "memory;release")
# 原生运行时目标里也有十万级释放与 RSS 复查（`collections_runtime_tests`），
# 它不需要起编译器子进程；两个标签让内存类目标能按名字筛出来。
set_tests_properties(collections_runtime memory PROPERTIES LABELS "memory")

# ---- 6.3 分批释放：单次停顿与 RSS ----
#
# `runtime/memory.cpp` 的释放队列按预算前进（256 个对象 / 64 KiB，见
# specs/mn-scheduler-design.md §3.3）。这个目标只用运行时原语：
#   * 十万节点链一次 release + 逐个 drain_step，QPC 记单次最长墙钟；
#   * 预算语义（对象/字节/<=0 取默认）；
#   * 分步排空后活对象/字节回基线；
#   * 九轮（预热 + 8 轮）十万节点构造/释放的 RSS 走平。
# 不链接编译器，和 `collections_runtime` 共用同一套类型解析器夹具。
add_executable(release_latency_tests tests/release_latency.cpp tests/runtime_type_resolver.cpp)
target_link_libraries(release_latency_tests PRIVATE thesis_collections)
add_test(NAME release_latency COMMAND release_latency_tests)
set_tests_properties(release_latency PROPERTIES TIMEOUT 300 LABELS "memory;release")

# ---- 6.3 设计证据：固定工作线程池（不改语言语法） ----
#
# 只验证 B 期调度器的队列形状（本地双端队列 + 批量窃取 + 全局队列）与
# 1/2/4/8/16 个 worker 的吞吐趋势；不链接编译器、不碰运行时。
# 吞吐只打印、不设门槛：CI 机器的核数和负载不可控，硬门槛会变成无关失败。
add_executable(scheduler_proto_tests tests/scheduler_proto.cpp)
add_test(NAME scheduler_proto COMMAND scheduler_proto_tests)
set_tests_properties(scheduler_proto PROPERTIES TIMEOUT 120 LABELS "design")

# 6.3 B 期：M:N 运行时契约（任务恰好一次、嵌套 join、park/wake、回基线）。
# 同一二进制两条：默认 1 worker（能证「join 不占住 worker」），--stress 4 workers。
add_executable(scheduler_tests tests/scheduler.cpp tests/runtime_type_resolver.cpp)
target_link_libraries(scheduler_tests PRIVATE thesis_collections)
add_test(NAME scheduler_runtime COMMAND scheduler_tests)
add_test(NAME scheduler_stress COMMAND scheduler_tests --stress)
set_tests_properties(scheduler_runtime scheduler_stress PROPERTIES TIMEOUT 300 LABELS "memory;sched")

add_executable(scheduler_scale_tests tests/scheduler_scale.cpp tests/runtime_type_resolver.cpp)
target_link_libraries(scheduler_scale_tests PRIVATE thesis_collections)
add_test(NAME scheduler_scale COMMAND scheduler_scale_tests 2)
set_tests_properties(scheduler_scale PROPERTIES TIMEOUT 30 LABELS "sched")

# 6.3 B 期：I/O 轮询。
#
# 一个二进制、五个条目，全部只碰 127.0.0.1：
#   io_poller / io_poller_block —— 同规模往返，poll 与非阻塞挂起必须与 6.2 的
#                                 纯阻塞结果一致（`--suite roundtrip`）；
#   io_poller_park             —— 单 worker 上「一个任务等在 recv 上时 worker
#                                 还能跑别的任务」，并断言真的挂起过；
#   io_poller_edge             —— 超时、已关闭句柄的读写、幂等关闭；
#   io_poller_idle             —— N 条空闲连接的常驻内存增量（只记录）。
# 只有 Windows 有轮询实现；其它平台这一层不接管等待，没有可测的东西。
if(WIN32)
  add_executable(io_poller_tests tests/io_poller.cpp tests/runtime_type_resolver.cpp)
  target_link_libraries(io_poller_tests PRIVATE thesis_collections)
  add_test(NAME io_poller COMMAND io_poller_tests --suite roundtrip --count 300)
  add_test(NAME io_poller_wsapoll COMMAND io_poller_tests --suite roundtrip --count 300 --mode poll)
  add_test(NAME io_poller_block COMMAND io_poller_tests --suite roundtrip --count 300 --block)
  add_test(NAME io_poller_park COMMAND io_poller_tests --suite park)
  add_test(NAME io_poller_edge COMMAND io_poller_tests --suite edge)
  add_test(NAME io_poller_idle COMMAND io_poller_tests --suite idle --count 2000)
  add_test(NAME io_poller_parked COMMAND io_poller_tests --suite parked --count 1000)
  set_tests_properties(io_poller_parked PROPERTIES TIMEOUT 90 LABELS "sched;net")
  option(THESIS_CONCURRENCY_B_PERF_GATE "Run the 10k loopback receive p99 gate on a dedicated Windows runner" OFF)
  if(THESIS_CONCURRENCY_B_PERF_GATE)
    add_test(NAME io_poller_parked_10k COMMAND io_poller_tests --suite parked --count 10000 --max-p99-us 10000)
    set_tests_properties(io_poller_parked_10k PROPERTIES RUN_SERIAL TRUE TIMEOUT 300 LABELS "sched;net;perf")
  endif()
  add_test(NAME memory_jit_thread COMMAND memory_jit_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(memory_jit_thread PROPERTIES ENVIRONMENT "THESIS_SCHED=thread" TIMEOUT 120 LABELS "memory;sched")
  set_tests_properties(io_poller io_poller_wsapoll io_poller_block io_poller_park io_poller_edge io_poller_idle
    PROPERTIES TIMEOUT 300 LABELS "sched;net")
endif()
# ---- 并发 B 期切片：有界通道 + join_until ----
#
# 运行期 `runtime/channel.cpp` 是有界环形缓冲 + 两个条件变量，关闭/取消都
# 用轮询（一个任务一个线程，没有调度器能叫醒阻塞者，见 channel.cpp）。
# `join_until` / `thesis_task_cancel` 落在 `runtime/task.cpp` 里，不新增文件。
#
# `concurrency` 目标分两层：
#   * 原生原语层：send/recv 阻塞、关闭、取消、`join_until` 的两种结局；
#   * 端到端层：编译并运行 `examples/channels.ths`，检查 stdout 与活对象基线。
target_sources(thesis_collections PRIVATE runtime/channel.cpp)

# Cross-platform TLS 1.2/1.3 feed/drain provider, independent of socket ownership.
include(cmake/TlsEngine.cmake)
add_executable(tls_engine_tests tests/tls_engine.cpp tests/runtime_type_resolver.cpp)
target_link_libraries(tls_engine_tests PRIVATE thesis_collections)
add_test(NAME tls_engine COMMAND tls_engine_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(tls_engine PROPERTIES TIMEOUT 90)

add_executable(concurrency_tests tests/concurrency.cpp)
target_link_libraries(concurrency_tests PRIVATE thesis_lib)
add_dependencies(concurrency_tests thesis)
add_test(NAME concurrency COMMAND concurrency_tests $<TARGET_FILE:thesis> WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(concurrency PROPERTIES TIMEOUT 300 LABELS "concurrency")
