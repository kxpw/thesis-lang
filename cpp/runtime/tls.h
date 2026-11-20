#pragma once

// TLS 客户端（ROADMAP 6.2 的未完成项）的运行期原语。设计见 specs/tls-design.md。
//
// 为什么这一层单独存在、而不塞进 `net.h`：
//
// 1. **传输层不是能力**。语言层的 `Net` 能力（`runtime/net.h`）管的是「能不能
//    监听/连接」；TLS 只改变一条已存在连接上字节的意思。6.2 的语言层还没有
//    加密变体（`specs/net-design.md` §8 的三个阻塞点原样留着），所以这里先交
//    付**运行期的 C ABI**，语言层的 `https` 由下一步的 HTTP 客户端打开。
// 2. Windows retains SChannel; POSIX uses the mature TLS byte engine. Both
//    validate roots and hostname. Explicit THESIS_TLS_CA_FILE/SSL_CERT_FILE
//    roots are memory-only configuration and never modify the OS trust store.
// 3. **TCP 复用现成原语**。连接一律走 `thesis_net_connect_raw(nullptr, …)`
//    （真网络），读走 `thesis_net_recv_raw`，写走 `thesis_net_send_raw`。
//    `net.cpp` 一行不改：句柄是它的不透明指针，这里只透传。
//
// 句柄（`void *`）是**资源**：`thesis_tls_connect` 返回它，`thesis_tls_close`
// 释放它（幂等）。Tokens are never dereferenced/reused; close removes the owner,
// while in-flight operation leases keep native state alive until completion.
//
// 错误码（`*errorCode`）：-1 = 成功；0..6 与 `TlsError` 的变体顺序一致：
//   0 HandshakeFailed / 1 CertificateInvalid / 2 SendFailed / 3 RecvFailed /
//   4 Closed / 5 Unsupported / 6 OutOfMemory。
//
// 和 `net.h` 一样，`Result` / `TlsError` 的布局**不在这里**：每个原语只回报
// 「一个负载（指针或整数）+ 一个原因码」，由发射器组装成值。

#include <cstdint>

extern "C" {
/// 连上 `host:port` 并完成 TLS 握手（TLS 1.2 / 1.3，带 SNI）。
///
/// `verify != 0`：用**系统根证书**建链并校验主机名（`SAN` / `CN`），失败返回
/// null + `CertificateInvalid`。`verify == 0` 跳过证书校验，**只给测试用**：
/// 语言层不暴露这个开关（设计稿 §2.3 写清了为什么不暴露）。
///
/// `host` 是 `Text*`（ASCII 主机名，国际化名要先转 punycode）。`port` 越界、
/// TCP 连不上、握手被拒都归 `HandshakeFailed`（这个枚举里没有 ConnectFailed：
/// 见设计稿 §3 的错误映射表）。
void *thesis_tls_connect(const void *host, int64_t port, int64_t verify,
                         int64_t *errorCode) noexcept;
/// Internal client seam: one positive monotonic budget covers TCP, handshake,
/// and subsequent transfers. Synchronous DNS remains noninterruptible.
void *thesis_tls_connect_timeout(const void *host, int64_t port, int64_t verify,
                                 int64_t timeoutMs, int64_t *errorCode) noexcept;
/// Set the remaining request budget on a reused connection; <=0 clears it.
void thesis_tls_set_deadline_ms(void *conn, int64_t ms) noexcept;
/// Registered live TLS controls, excluding removed in-flight operation leases.
int64_t thesis_tls_live_connections() noexcept;
/// Live native controls, including removed owners retained by operation leases.
int64_t thesis_tls_live_storage() noexcept;

/// 把 `len` 字节写成 TLS 记录。`bytes` 是**裸指针**（不是 `Bytes` 对象），
/// 长度显式给 `len` —— 和 `thesis_bytes_from_raw(data, length)` 同一个口径，
/// 发射器用 `thesis_bytes_data` / `thesis_bytes_length` 拆开传进来。
/// 返回写出的字节数（= `len`），失败返回 -1 + `SendFailed`。
int64_t thesis_tls_send(void *conn, const void *bytes, int64_t len,
                        int64_t *errorCode) noexcept;

/// 解密读最多 `maxBytes` 字节，返回 `Bytes*`（持有一份引用，调用者 `release`）。
///
/// **读到 0 字节不是错误**：对端发了 `close_notify` 时返回空 `Bytes`（和
/// `net_recv` 的 EOF 约定一致，设计稿 §3）。`maxBytes <= 0` 返回 null +
/// `RecvFailed`；句柄已关闭返回 null + `Closed`。
void *thesis_tls_recv(void *conn, int64_t maxBytes, int64_t *errorCode) noexcept;

/// 关连接：尽力发一个 `close_notify`，然后 `net_close` 掉底层 TCP。**幂等**，
/// 对 null 或已关闭的句柄是空操作。
void thesis_tls_close(void *conn) noexcept;

/// 对端证书的 subject（`CERT_NAME_SIMPLE_DISPLAY_TYPE`），返回一个新分配的
/// `Text*`（调用者持有；每次调用都是一份新的，不共享）。没有证书时返回 null。
/// 语言层还没接，先给诊断和测试用。
const void *thesis_tls_peer_subject(void *conn) noexcept;

/// **测试接缝**：设底层 TCP 的 `SO_RCVTIMEO`（毫秒，0 = 无限等）。
///
/// 和 `thesis_net_set_recv_timeout_ms` 同一个理由：语言层没有「设超时」
/// （6.2 的阻塞 IO 不可设超时），但测试不能让对端沉默就把 ctest 挂到全局超时。
/// `thesis_tls_connect` 内部只给握手阶段设 30 s 兜底，数据阶段恢复成无限等，
/// 所以长连接行为与 `net` 一致。
void thesis_tls_set_recv_timeout_ms(void *conn, int64_t ms) noexcept;
}
