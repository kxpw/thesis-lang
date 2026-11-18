#pragma once

// 子进程（ROADMAP 4.5 的前置，7.6 靠它）的运行期原语。设计见
// specs/stdlib2-design.md §2：`Process` 是一个能力（一个机器字，
// `null` = 真的 OS 能力、非 null = 假句柄），真假之分在**调用点**解决，
// 所以这里只有「一个机器字进、结果出」的原语。
//
// `Result` / `ProcessOutput` / `ProcessError` 的布局**不在这里**：
// `thesis_process_run_raw` 只回报「退出码 + 两个 Text + 一个原因码」，
// 由发射器组装成值（和 `thesis_fs_read_raw` 与 `IoError` 的分工一样）。

#include <cstdint>

extern "C" {
/// `fake_process()`：造一个空的假 `Process`。返回的指针非 null —— 这就是「假」的标记。
///
/// 空的假 `Process` 里**没有任何命令的记录**，所以 `run_process` 对它一律
/// `Err(ProcessError.Denied(命令))`：example 因此一个真进程都不会起。
void *thesis_fake_process_new() noexcept;

/// `fake_process_result(proc, command, code, stdout, stderr)`：预置一条命令的结果，
/// 返回同一个句柄（和 `thesis_fake_fs_put` 一样，让发射器把它当成一次自更新）。
void *thesis_fake_process_put(void *proc, const void *command, int64_t code,
                              const void *out, const void *err) noexcept;

/// `run_process(proc, command)` 的原语。
///
/// 成功返回 1，失败返回 0 并把原因码写进 `*reason`：
///   0 = Denied（假 Process 里没有这条命令的记录）
///   1 = SpawnFailed（临时文件建不出来，或 shell 起不来）
///   2 = InvalidOutput（捕获到的字节不是合法 UTF-8）
///
/// 成功时 `*code` 是退出码，`*out` / `*err` 各自指向一个**持有一份引用**的 `Text`。
/// 失败时三个出参都不写（调用方不会读）。
int64_t thesis_process_run_raw(void *proc, const void *command, int64_t *code, void **out,
                               void **err, int64_t *reason) noexcept;
}
