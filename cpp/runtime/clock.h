#pragma once

// 时钟（ROADMAP 4.5）的运行期原语。设计见 specs/stdlib2-design.md §3。
//
// `Clock` 是一个能力：`null` = 真的 OS 时钟，非 null = **假时钟**句柄。
// 假时钟是一台虚拟时钟——起点由调用方给定，`sleep` 只把表往前拨、不真睡，
// 时区固定 UTC。例子因此与运行这台机器的时区、真实流逝都无关。
//
// 真的那一侧走 C 运行时：`time` 拿秒、`std::chrono` 拿毫秒、
// `localtime_s` + `strftime` 做格式化（POSIX 上是 `localtime_r`）。
// 为什么不让语言层的 `extern fn` 去接：`localtime_s` / `strftime` 要
// `struct tm *` 和可变缓冲区，两者都不在 4.1 的五种跨界类型里（设计稿 §2.3）。

#include <cstdint>

extern "C" {
/// `fake_clock(起始 Unix 秒)`：造一台虚拟时钟。返回的指针非 null —— 这就是「假」。
///
/// 起点是**秒**（不是毫秒）：`now_millis(fake_clock(3)) == 3000`。
void *thesis_fake_clock_new(int64_t start_seconds) noexcept;

/// `now_seconds(clock) -> Int`：真的走 `time()`，假的读虚拟时钟。
int64_t thesis_clock_now_seconds(void *clock) noexcept;

/// `now_millis(clock) -> Int`：真的走 `std::chrono`，假的读虚拟时钟。
int64_t thesis_clock_now_millis(void *clock) noexcept;

/// `sleep_seconds(clock, seconds) -> Int`：睡一会儿，返回**睡醒之后的读数**（Unix 秒）。
///
/// 真的睡这么多秒；假的把虚拟时钟往前拨这么多秒，**立刻返回**。
/// `seconds <= 0` 两条路都不做事（「睡负数秒」没有意义，不是错误：
/// 7.6 里「还要等多久」常常是一个可能为负的差值）。
///
/// 为什么返回 `Int` 而不是 `Unit`：这门语言现在**没有「语句位置上的 Unit 调用」**
/// （`println` 也只能出现在 Body 的尾位置）。返回 `Unit` 会让 `sleep` 除了收尾
/// 之外根本用不了——而「睡一觉再读表」正是它唯一的用处。返回读数是零成本的：
/// 运行期手上本来就有这个值。等语句位置那条线（4.3 / last-use）落地之后，
/// 这个签名可以改回 `Unit`（设计稿 §3.1 已记下）。
int64_t thesis_clock_sleep_seconds(void *clock, int64_t seconds) noexcept;

/// `format_time(clock, epoch_seconds, format) -> Result<Text, TimeError>` 的原语。
///
/// 成功返回一个**持有一份引用**的 `Text`；失败返回 `null` 并把原因码写进
/// `*reason`：0 = InvalidInstant（这个时刻 `localtime_s` / `gmtime_s` 表示不了），
/// 1 = InvalidFormat（`strftime` 写不下，或格式串本身不合法）。
///
/// 真时钟按**本机时区**解释（`localtime_s`），假时钟按 **UTC** 解释（`gmtime_s`）：
/// 例子的答案因此和运行机器的时区无关（设计稿 §3.2）。
///
/// `offset_seconds` 指定时区偏移（东正西负，例如 UTC+8 是 28800）。`0` 表示
/// **用上面那条默认规则**（真时钟本机时区、假时钟 UTC）—— 因此它不是一个
/// 「时区」参数，而是「把这一刻挪到哪个时区去看」的偏移，`0` 与旧行为完全一致。
/// 非 0 时一律按 `gmtime` 解释 `seconds + offset_seconds`，与机器时区无关。
///
/// 结果缓冲上限 8192 字节；写不下就是 `InvalidFormat`，不静默截断。
void *thesis_clock_format_raw(void *clock, int64_t seconds, const void *format,
                              int64_t offset_seconds, int64_t *reason) noexcept;
}
