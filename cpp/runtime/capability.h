#pragma once

// 能力参数（ROADMAP 2.1）的运行期原语。设计见 specs/capability-design.md §4：
// 能力在 ABI 上是一个机器字，`null` = 真的 OS 能力，非 null = 假能力句柄。
// 真假之分在**调用点**解决，所以这里只提供「一个机器字进、结果出」的原语。
//
// `Result` / `IoError` 的布局**不在这里**：`thesis_fs_read_raw` 只回报
// 「一个 `Text` 或 `null`」加一个原因码，由发射器组装成值。

#include <cstdint>

struct ThesisValueType;

extern "C" {
/// `fake_fs()`：造一个空的假文件系统；返回的指针非 null 就是「假」的标记。
void *thesis_fake_fs_new() noexcept;
/// `fake_fs_file(fs, path, content)`：往假文件系统里放一个文件，返回同一个句柄。
void *thesis_fake_fs_put(void *fs, const void *path, const void *content) noexcept;
/// `replay_fs(磁带)`（ROADMAP 6.7）：读入并校验磁带，返回按调用序返回记录结果
/// 的 `Fs`。磁带读不了 / 格式不对 = 陷阱 T0672；错序 = T0670；缺项 = T0671。
void *thesis_replay_fs_new(const void *path) noexcept;
/// `replay_console(磁带)`：只重放 `read_line` 的输入（输出不进磁带）。
void *thesis_replay_console_new(const void *path) noexcept;
/// `fs_read` 的原语。`fs == null` 走真实文件系统，否则查假表。成功返回持有一份
/// 引用的 `Text`，失败返回 `nullptr` 并把原因写进 `*errorCode`
/// （0 = NotFound，1 = Denied，2 = Invalid）。
void *thesis_fs_read_raw(void *fs, const void *path, int64_t *errorCode) noexcept;
/// `text_lines(s)`：按 `\n` 切行，返回 `List<Text>`；`heap_type` 是发射器为
/// `List<Text>` 生成的动态堆类型。
void *thesis_text_lines(const void *text, uint32_t heap_type) noexcept;

// ---- 程序入口（ROADMAP 2.2）----

/// `main(args: List<Text>)` 的真参数：把进程的命令行搬成 `List<Text>`。
///
/// **不含** `argv[0]`（程序名）—— `list_get(args, 0)` 就该是用户给的第一个参数。
/// `heap_type` 是发射器为 `List<Text>` 生成的动态堆类型；返回**持有一份引用**的
/// 列表。`argc <= 0`（或只有程序名）时返回空列表。
void *thesis_args_list(uint32_t heap_type, int32_t argc, const char *const *argv) noexcept;

/// `main` 返回 `Err(e)` 时把 `e` 渲染到 stderr（并补一个换行、flush）。
///
/// `type` 是发射器生成的 `ThesisValueType` 描述符（`valueDescriptor(E)`），
/// `value` 指向 `Err` 那一支的负载。它**借用**这个值，不取得所有权。
/// `type` 为 null 或 `type->print` 为 null（不可打印的类型）时写一行兼容提示。
void thesis_print_value_stderr(const struct ThesisValueType *type, const void *value) noexcept;

// ---- 文件与流（ROADMAP 2.3）----
// 失败原因码统一：0 = NotFound，1 = Denied，2 = Invalid，-1 = 成功。

/// `fs_read_bytes(fs, path) -> Result<Bytes, IoError>`：原样返回字节，不做 UTF-8 校验。
void *thesis_fs_read_bytes_raw(void *fs, const void *path, int64_t *errorCode) noexcept;

/// `fs_write(fs, path, text)`：**原子**写入（临时文件 + 改名），绝不出现半截文件。
int64_t thesis_fs_write_raw(void *fs, const void *path, const void *text) noexcept;

/// `fs_append(fs, path, text)`：追加；文件不存在时创建。不要求原子性。
int64_t thesis_fs_append_raw(void *fs, const void *path, const void *text) noexcept;

/// `fs_list(fs, dir)`：目录里的**文件名**，按字节序排好。`heap_type` 是
/// `List<Text>` 的动态堆类型（同 `thesis_text_lines`）。
void *thesis_fs_list_raw(void *fs, const void *dir, int64_t *errorCode,
                         uint32_t heap_type) noexcept;

/// `fs_exists(fs, path)`：1 = 存在。这是唯一一个不返回 `Result` 的 fs 原语。
int64_t thesis_fs_exists_raw(void *fs, const void *path) noexcept;

/// `read_line(in: Console) -> Option<Text>`：一行（不含换行符），输入结束是 null。
void *thesis_read_line_raw(void *console) noexcept;

/// 假 `Console`：输入队列。`fake_console_input` 往队列里放一行。
void *thesis_fake_console_new() noexcept;
void *thesis_fake_console_input(void *console, const void *line) noexcept;

/// `eprintln` 要的 stderr 流：发射器不引用 `@stderr` 符号，改调这个。
void *thesis_stderr_stream() noexcept;
}
