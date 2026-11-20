#pragma once

// 网络能力 `Net`（ROADMAP 6.2）的运行期原语。设计见 specs/net-design.md §2 / §4。
//
// `Net` 是一个能力：`null` = 真的 OS 网络，非 null = **假网络**句柄。
// 句柄（`Listener` / `Connection`）是**资源**：一个不透明 `ptr`，由
// `thesis_net_close_raw` 显式释放（幂等），不参与引用计数。
//
// `Result` / `NetError` 的布局**不在这里**：每个原语只回报
// 「一个负载（指针或整数）+ 一个原因码」，由发射器组装成值
// （和 `thesis_fs_read_raw` 与 `IoError` 的分工一样）。
//
// 原因码（`*errorCode`）：-1 = 成功；0..9 与 `NetError` 的变体顺序一致：
//   0 BindFailed / 1 ConnectFailed / 2 ResolveFailed / 3 AcceptFailed /
//   4 SendFailed / 5 RecvFailed / 6 Closed / 7 InvalidHandle /
//   8 PermissionDenied / 9 Cancelled。

#include <chrono>
#include <cstddef>
#include <cstdint>

extern "C" {
// ---- 假 `Net`（specs/net-design.md §4）----

/// `fake_net()`：造一个空的假网络。返回的指针非 null —— 这就是「假」的标记。
/// 空队列意味着 `net_accept` 一律 `Err(NetError.Closed)`：example 的确定性终止条件。
void *thesis_fake_net_new() noexcept;

/// `fake_net_incoming(net, request)`：往假网络里排一条「进来的连接」，返回同一个
/// 句柄（和 `thesis_fake_fs_put` 一样，让发射器把它当成一次自更新）。
void *thesis_fake_net_incoming(void *net, const void *request) noexcept;

/// `fake_net_listener(port)`：造一个假监听句柄。`port == 0` 时记下的端口**固定是
/// 40000**（可重放：同一个 example 每次都是同一个数，不依赖调用顺序）。
void *thesis_fake_net_listener(int64_t port) noexcept;

/// `fake_net_connection(request)`：造一条已连接的假句柄，带一段待读的请求字节。
/// `net_recv` 按 `max_bytes` 吐出来，吐完再读返回空 `Bytes`（EOF）。
void *thesis_fake_net_connection(const void *request) noexcept;

// ---- 七个 `net_*` 原语 ----

/// `net_listen(net, host, port)`：只做 IPv4 TCP。`host` 为空串或 `0.0.0.0` 表示
/// 所有网卡；`port == 0` 让内核挑一个临时端口（用 `net_local_port` 读回来）。
/// `SO_REUSEADDR` 打开，backlog 用 `SOMAXCONN`。成功返回 `Listener` 句柄，失败返回
/// null 并把原因码写进 `*errorCode`。
void *thesis_net_listen_raw(void *net, const void *host, int64_t port,
                            int64_t *errorCode) noexcept;

/// `net_local_port(net, listener)`：`bind` 之后的真实端口。失败返回 -1。
int64_t thesis_net_local_port_raw(void *net, void *listener, int64_t *errorCode) noexcept;

/// `net_accept(net, listener)`：**阻塞**到有连接或出错。返回的 `Connection` 由调用者
/// `net_close`。假网络从队列头取一条；队列空了返回 `Closed`。
void *thesis_net_accept_raw(void *net, void *listener, int64_t *errorCode) noexcept;

/// `net_connect(net, host, port)`：**阻塞**到连上或失败；`host` 走 `getaddrinfo`。
void *thesis_net_connect_raw(void *net, const void *host, int64_t port,
                             int64_t *errorCode) noexcept;

/// Internal client seam: one positive millisecond budget starts at entry.
/// Synchronous DNS is not interruptible; after it returns an exhausted budget
/// fails immediately. TCP waits and subsequent transfers use the same deadline.
void *thesis_net_connect_timeout_raw(void *net, const void *host, int64_t port,
                                     int64_t timeoutMs, int64_t *errorCode) noexcept;

/// `net_send(net, conn, bytes)`：阻塞地把 `bytes` 全部写完，返回写的字节数。
int64_t thesis_net_send_raw(void *net, void *conn, const void *bytes,
                            int64_t *errorCode) noexcept;

/// `net_recv(net, conn, max_bytes)`：阻塞地读最多 `max_bytes` 字节，返回持有一份
/// 引用的 `Bytes`。**读到 0 字节不是错误**：返回空 `Bytes`（对端关了写端）。
/// `max_bytes <= 0` 返回 `RecvFailed`。
void *thesis_net_recv_raw(void *net, void *conn, int64_t maxBytes,
                          int64_t *errorCode) noexcept;

/// `net_close(net, handle)`：**幂等**；对已关闭的句柄（或 null）是空操作。
/// 移除句柄登记并关闭 socket；在途操作持有控制块直到完成，随后释放宿主存储。
/// 句柄 token 永不复用，已关闭的 token 不会误指向后续创建的连接。
void thesis_net_close_raw(void *net, void *handle) noexcept;

/// Test seam: number of registered live language network handles.
int64_t thesis_net_live_handles() noexcept;
/// Test seam: allocated control blocks, including leases for closed handles.
int64_t thesis_net_live_storage() noexcept;

/// Internal client seam: set one monotonic deadline for subsequent send/recv.
/// ms > 0 starts the budget now; ms <= 0 clears it. Retries never reset it.
/// The explicitly selected blocking compatibility backend does not interrupt
/// native blocking syscalls; default asynchronous backends enforce this budget.
void thesis_net_set_deadline_ms(void *handle, int64_t ms) noexcept;

/// **测试接缝**：给一条真连接设上 `SO_RCVTIMEO`（毫秒）。
///
/// 语言层没有「设超时」这件事——6.2 的阻塞 IO 不可设超时（设计稿 §8）。
/// 这里只给 `tests/net.cpp` 用：对端不说话时 `recv` 要能自己回来，
/// 而不是把 ctest 挂到全局超时。语言层拿不到这个入口。
void thesis_net_set_recv_timeout_ms(void *handle, int64_t ms) noexcept;
}

// Internal HTTP transport API. These handles are separately allocated and must be
// destroyed by the caller; unlike the language ABI handles they are not arena-backed.
// A listener may be borrowed by multiple accept workers. close() is idempotent and
// wakes blocked accepts. The owner calls destroy() after all listener users
// have returned. A Connection is independent of the listener and has one
// owning worker, which must call destroy() when finished.
// IOCP and Windows Poll can park a scheduler task. The native fallback on
// POSIX and Windows Block occupies its OS thread during a wait.
namespace thesis::http_transport {

enum class Status { ok, eof, timeout, closed, error };
struct IoResult {
  Status status = Status::error;
  std::size_t bytes = 0;
};
using Deadline = std::chrono::steady_clock::time_point;

struct Listener;
struct Connection;

// Empty host, "0.0.0.0", or nullptr binds all IPv4 interfaces. Port 0 is supported.
Listener *listen(const char *host, int port, int backlog = 128) noexcept;
int local_port(const Listener *listener) noexcept;
void close(Listener *listener) noexcept;
void destroy(Listener *listener) noexcept;

Status accept(Listener *listener, Connection *&out) noexcept;
IoResult recv(Connection *connection, void *buffer, std::size_t capacity,
              Deadline deadline) noexcept;
IoResult send(Connection *connection, const void *buffer, std::size_t length,
              Deadline deadline) noexcept;
/// Stop I/O without freeing the control block; the owner destroys it only
/// after all borrowers have returned. May be called during a pending wait.
void close(Connection *connection) noexcept;
void destroy(Connection *connection) noexcept;

}  // namespace thesis::http_transport
