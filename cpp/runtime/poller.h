#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#ifdef _WIN32
#include <mutex>
struct _OVERLAPPED;
#endif

// TCP completion/readiness waits: IOCP/WSAPoll, epoll and kqueue.
namespace thesis::io {
using Clock = std::chrono::steady_clock;
enum class Backend { Block, Poll, Iocp };
enum class Interest { Read, Write };
enum class Result { Ready, Timeout, Closed, Failed, Cancelled };

// Windows defaults to IOCP; POSIX defaults to epoll/kqueue readiness.
// THESIS_IO=block preserves native blocking waits. Read once per process.
Backend backend() noexcept;
// 旧运行时接缝：Windows 的异步后端（poll / IOCP）已启用。
bool enabled() noexcept;

// 仅在非阻塞调用返回 WSAEWOULDBLOCK 后等待。任务挂起，其余调用者阻塞等待。
// closed 的存储必须活到 wait 返回；closeWaits 必须先于关闭对应的原生套接字。
Result wait(uintptr_t socket, const std::atomic<bool> &closed, Interest interest,
            Clock::time_point deadline = Clock::time_point::max()) noexcept;
void closeWaits(std::atomic<bool> &closed) noexcept;

#ifdef _WIN32
struct Completion {
  Result result = Result::Failed;
  uint32_t bytes = 0;
  unsigned long error = 0;
};
using Submit = unsigned long (*)(void *, _OVERLAPPED *) noexcept;

// 套接字以 WSA_FLAG_OVERLAPPED 创建，并在第一次提交前绑到完成端口。
// submit 在 socketMutex 下执行；返回 0 或 WSA_IO_PENDING 以后必须收完
// 完成包才返回（包括超时、关闭和 shutdown）。调用者在这之前保有缓冲区。
bool associate(uintptr_t socket) noexcept;
Completion overlapped(uintptr_t socket, const std::atomic<bool> &closed,
                      std::mutex &socketMutex, Submit submit, void *context,
                      Clock::time_point deadline = Clock::time_point::max()) noexcept;
// 调用者持有 socketMutex；标记关闭并禁止后续取消触碰即将复用的原生句柄。
// 返回后调用者必须关闭原生套接字。操作会在完成包被取走以后才唤醒。
void closeOverlapped(std::atomic<bool> &closed) noexcept;
#endif
}

extern "C" {
int64_t thesis_io_poller_started() noexcept;
int64_t thesis_io_waiters() noexcept;
// 实际取出的操作完成包（含失败/取消），不含内部控制包。
int64_t thesis_io_iocp_completions() noexcept;
// 不再接受登记；取消并排空现有等待，再等待 I/O 线程退出。进程退出时也调用。
void thesis_io_poller_shutdown() noexcept;
}
