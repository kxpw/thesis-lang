#pragma once

// JSON 的解析原语与编码原语（C ABI），给编译器生成的代码调用。
//
// 边界（写下来，别靠猜）：
//
//   * 解析返回一棵**拥有所有权**的节点树，`children` 的生命周期跟父节点一致。
//     失败返回 NULL，原因在 `thesis_json_last_error_text()` 里（中文、带**从 1
//     开始**的字节下标）。`thesis_json_node_free` 只接受 parse 返回的那个根：
//     子节点是借用的，不是独立的所有权。
//   * 返回 `node` 的访问器一律**借用**；只有 `thesis_json_node_text_dup` 和
//     `thesis_json_last_error_text` 返回**拥有引用**的 `Text`（`memory.h` 的
//     引用计数约定，调用方负责释放）。
//   * 严格性：见 json.cpp 顶部那张表。默认拒绝脏数据 —— 前导零、尾随数据、
//     裸控制字符、孤立代理对、重复键、超出 int64 的整数、超出 double 的浮点。
//   * 线程安全：解析器没有全局可变状态；唯一的 thread_local 是错误消息。
//   * 编码原语的 `sink` 就是 `thesis_format_sink_new()` 造的那个句柄
//     （`test_report.h`），和 `Show` / 格式化器共用一套输出。

#include <cstdint>

extern "C" {
// ---- 解析 ----

/// 解析 [bytes, bytes+length)。成功返回根节点（拥有），失败返回 NULL。
/// `length` 是字节数（不要求 NUL 结尾）；输入上限 16 MiB。
void *thesis_json_node_parse(const char *bytes, int64_t length) noexcept;
/// 递归释放整棵树（含所有 children）。NULL 是安全的空操作。
void thesis_json_node_free(void *node) noexcept;

/// 0 null，1 bool，2 int，3 float，4 text，5 array，6 object；NULL 输入返回 -1。
int64_t thesis_json_node_kind(const void *node) noexcept;

/// 1 = 成功并写 *out；非 bool（或 NULL）返回 0 且不动 *out。
int64_t thesis_json_node_bool(const void *node, int64_t *out) noexcept;
/// 只接受**整数 token**：`1` 是 int，`1.0` / `1e3` 是 float，不是 int。
int64_t thesis_json_node_int(const void *node, int64_t *out) noexcept;
/// int 与 float 都接受（int 按值转 double）。
int64_t thesis_json_node_double(const void *node, double *out) noexcept;

/// 返回**拥有引用**的 Text；非 text 返回 NULL。
void *thesis_json_node_text_dup(const void *node) noexcept;

/// 非 array 返回 -1。
int64_t thesis_json_node_array_len(const void *node) noexcept;
/// 借用；越界或非 array 返回 NULL。
void *thesis_json_node_array_at(const void *node, int64_t index) noexcept;

/// 借用；按**字节**比较键（key 不要求 NUL 结尾）；无此键返回 NULL。
void *thesis_json_node_object_get(const void *node, const char *key,
                                  int64_t keyLength) noexcept;

// ---- 变体编码的辨认（对象**恰好一个键**，键就是变体名）----

/// 返回该键在 names 里的下标；不是「单键对象」或键不认识返回 -1。
int64_t thesis_json_node_variant_tag(const void *node, const char *const *names,
                                     const int64_t *lengths, int64_t count) noexcept;

/// 对象里只要有一个键不在 names 里就返回 1，并把那个键写给 out（借用 node
/// 内的字节，不要求 NUL 结尾）；全部认识（或不是对象）返回 0。
int64_t thesis_json_node_unknown_key(const void *node, const char *const *names,
                                     const int64_t *lengths, int64_t count,
                                     const char **outBytes, int64_t *outLength) noexcept;

/// 对象第一个键的原始字节（借用），返回值是该键的字节长度；非对象 / 空对象
/// 返回 0。注意「键是空字符串」时返回值也是 0，但 outBytes 非空 —— 调用方用
/// outBytes 是否为空区分「没有键」和「键是空串」。
int64_t thesis_json_node_first_key(const void *node, const char **outBytes,
                                   int64_t *outLength) noexcept;

/// 最近一次 parse 失败的人类可读消息，返回**拥有引用**的 Text，永不返回 NULL。
/// 线程安全：每个线程各自一份；成功解析会把它清空。
void *thesis_json_last_error_text(void) noexcept;

// ---- 编码 ----

// sink 是 runtime 现有的字符串构建器（`thesis_format_sink_new()`）。
// 带引号、按 JSON 规则转义：`"` `\` `\b` `\f` `\n` `\r` `\t`，其余 < 0x20 走
// `\u00XX`；非 ASCII 字节按 UTF-8 **原样**输出（不转成 \u）。null text → `null`。
void thesis_json_sink_text(void *sink, const void *text) noexcept;
/// 十进制，无引号。
void thesis_json_sink_int(void *sink, int64_t value) noexcept;
/// 非 0 → `true`，0 → `false`。
void thesis_json_sink_bool(void *sink, int64_t value) noexcept;
/// 有限数走 `thesis_format_float`；nan / inf 写 `null`（JSON 没有这两个值）。
void thesis_json_sink_double(void *sink, double value) noexcept;
/// 直接追加（复用 `thesis_format_raw`）。
void thesis_json_sink_raw(void *sink, const char *text) noexcept;
}
