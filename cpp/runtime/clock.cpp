// 时钟（ROADMAP 4.5）的运行期一侧：虚拟时钟（假的）+ C 运行时（真的）。
//
// 设计见 specs/stdlib2-design.md §3。两件事在这里说清：
//
// 1. **假的是一台虚拟时钟**：`fake_clock(起始秒)` 给定起点，`now_*` 读它，
//    `sleep_seconds` 只把表往前拨。不这样做的话，`format_time(fake_clock(0), …)`
//    会随运行机器的时区给出不同答案，例子就不再是规格。
// 2. **真的一侧走 C 运行时**：`time` / `std::chrono` / `localtime_s` / `strftime`。
//    语言层的 `extern fn` 接不住 `localtime_s` 与 `strftime`（要 `struct tm *`
//    和可变缓冲区，而 4.1 的跨界白名单只有五种标量/文本类型），
//    所以和 `fs_read` 一样，从运行期这一层直接调。

#include "clock.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>

// text.cpp 里的构造函数（没有单独的 text.h，和 capability.cpp 一样按 ABI 声明）。
extern "C" const char *thesis_text_data(const void *text) noexcept;
extern "C" int64_t thesis_text_byte_length(const void *text) noexcept;
extern "C" void *thesis_text_from_utf8(const char *bytes, int64_t length) noexcept;

namespace {

/// 虚拟时钟：起点之后走了多少纳秒。假句柄的全部内容就这一个数。
struct FakeClock {
  std::atomic<int64_t> nanos{0};
};

constexpr int64_t kNanosPerSecond = 1000000000;
constexpr int64_t kNanosPerMilli = 1000000;

/// 向下取整的整数除法。`/` 在负数上是向零取整的，而「1970 年之前」要把
/// -1 ns 算成第 -1 秒、不是第 0 秒。C++20 之前没有标准写法，所以手写。
int64_t floorDiv(int64_t value, int64_t divisor) {
  int64_t quotient = value / divisor;
  if (value % divisor != 0 && ((value < 0) != (divisor < 0))) --quotient;
  return quotient;
}

std::string borrowedText(const void *text) {
  if (text == nullptr) return {};
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

/// 真实时钟的纳秒读数。
int64_t realNanos() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

/// `epoch_seconds` 拆成本地时间（真的）或 UTC（假的）。
///
/// 返回 false 表示这个时刻表示不了（`localtime_s` / `gmtime_s` 拒绝它）。
bool breakDown(bool utc, int64_t seconds, std::tm &out) {
  std::memset(&out, 0, sizeof(out));
  const std::time_t when = static_cast<std::time_t>(seconds);
#ifdef _WIN32
  return (utc ? ::gmtime_s(&out, &when) : ::localtime_s(&out, &when)) == 0;
#else
  return (utc ? ::gmtime_r(&when, &out) : ::localtime_r(&when, &out)) != nullptr;
#endif
}

}  // namespace

extern "C" {

void *thesis_fake_clock_new(int64_t start_seconds) noexcept {
  auto *clock = new FakeClock();
  clock->nanos = start_seconds * kNanosPerSecond;
  return clock;
}

int64_t thesis_clock_now_seconds(void *clock) noexcept {
  if (clock != nullptr) return floorDiv(static_cast<FakeClock *>(clock)->nanos, kNanosPerSecond);
  // 真的这一侧点名用 C 运行时的 `time`（ROADMAP-DETAIL §4.5 的原话）。
  return static_cast<int64_t>(std::time(nullptr));
}

int64_t thesis_clock_now_millis(void *clock) noexcept {
  if (clock != nullptr) return floorDiv(static_cast<FakeClock *>(clock)->nanos, kNanosPerMilli);
  return floorDiv(realNanos(), kNanosPerMilli);
}

int64_t thesis_clock_sleep_seconds(void *clock, int64_t seconds) noexcept {
  if (seconds > 0) {
    if (clock != nullptr) {
      // 假的：拨表，不睡。
      static_cast<FakeClock *>(clock)->nanos += seconds * kNanosPerSecond;
    } else {
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
    }
  }
  return thesis_clock_now_seconds(clock);
}

void *thesis_clock_format_raw(void *clock, int64_t seconds, const void *format,
                              int64_t offset_seconds, int64_t *reason) noexcept {
  if (reason != nullptr) *reason = -1;
  const std::string pattern = borrowedText(format);
  std::tm parts{};
  // 偏移非 0 时按「挪过去再用 gmtime 看」，与机器时区无关；0 保持旧语义
  // （真时钟本机时区、假时钟 UTC），所以现有程序的答案一个字节都不变。
  const bool utc = clock != nullptr || offset_seconds != 0;
  const int64_t shifted = offset_seconds != 0 ? seconds + offset_seconds : seconds;
  if (!breakDown(utc, shifted, parts)) {
    if (reason != nullptr) *reason = 0;  // InvalidInstant
    return nullptr;
  }
  if (pattern.empty()) return thesis_text_from_utf8("", 0);
  char buffer[8192];
  const size_t written = std::strftime(buffer, sizeof(buffer), pattern.c_str(), &parts);
  if (written == 0) {
    // `strftime` 只在两种情况下给 0：格式串不合法，或者 8192 字节装不下。
    // 两种都是 InvalidFormat，都**不**静默截断（截断的日期比报错更难查）。
    if (reason != nullptr) *reason = 1;  // InvalidFormat
    return nullptr;
  }
  return thesis_text_from_utf8(buffer, static_cast<int64_t>(written));
}
}
