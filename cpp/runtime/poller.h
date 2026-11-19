#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

// 6.3 B 期的 Windows TCP 就绪等待（不是 IOCP）。只给运行时用，不进入语言 ABI。
namespace thesis::io {
using Clock = std::chrono::steady_clock;
enum class Interest { Read, Write };
enum class Result { Ready, Timeout, Closed, Failed };

// 非 Windows 或 THESIS_IO=block 时不接管。开关在进程内只读一次。
bool enabled() noexcept;

// 仅在非阻塞调用返回 WSAEWOULDBLOCK 后等待。任务挂起，其余调用者阻塞等待。
// closed 的存储必须活到 wait 返回；closeWaits 必须先于关闭对应的原生套接字。
Result wait(uintptr_t socket, const std::atomic<bool> &closed, Interest interest,
            Clock::time_point deadline = Clock::time_point::max()) noexcept;
void closeWaits(std::atomic<bool> &closed) noexcept;
}

extern "C" {
int64_t thesis_io_poller_started() noexcept;
int64_t thesis_io_waiters() noexcept;
// 不再接受登记；终止现有等待并等待轮询线程退出。进程退出时也调用。
void thesis_io_poller_shutdown() noexcept;
}
