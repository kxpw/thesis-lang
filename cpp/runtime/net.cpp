// `Net` 能力（ROADMAP 6.2）的运行期一侧：阻塞 TCP + 脚本化的假网络。
// 设计见 specs/net-design.md §1–§4。
//
// 三件在这里说清的事：
//
// 1. **两套套接字**：Windows 走 Winsock2（`ws2_32`），其余平台走 BSD sockets。
//    差异只有三个类型别名和一个关闭函数，所以用一层很薄的 `NativeSocket` 收拢，
//    不去复制两遍业务逻辑。
// 2. **句柄是资源，不是值**：`Listener` / `Connection` 在语言层是一个不透明指针，
//    这里指向进程级 arena 里的一项。`net_close` 立刻关掉套接字（文件描述符不泄漏），
//    但那块宿主结构留到进程退出 —— 语言还没有析构，句柄的寿命是 `let` 的作用域，
//    而发射器没有「作用域出口统一回收」的登记表（设计稿 §1.2 的已知边界）。
// 3. **假网络只影响输入**：`fake_net()` 的队列里排着「进来的连接」，`net_accept`
//    从队头取；队列空了就是 `Closed` —— example 的确定性终止条件。假网络没有
//    对端，所以 `net_send` 只数字节、`net_recv` 只吐预置的字节。

#include "net.h"

#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#else
#include <cerrno>
#endif

#include "bytes.h"
#include "memory.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

// ---- 平台薄层 ----

#ifdef _WIN32
using NativeSocket = SOCKET;
using SockLen = int;
const NativeSocket kInvalidSocket = INVALID_SOCKET;
void closeSocket(NativeSocket socket) noexcept { ::closesocket(socket); }
void ensureNetworkStarted() noexcept {
  // 进程级一次性启动。失败没有可回报的地方：随后每个原语都会在自己的
  // socket/bind 上失败，并映射成对应的 NetError。
  static const int started = [] {
    WSADATA data{};
    return ::WSAStartup(MAKEWORD(2, 2), &data);
  }();
  (void)started;
}
#else
using NativeSocket = int;
using SockLen = socklen_t;
const NativeSocket kInvalidSocket = -1;
void closeSocket(NativeSocket socket) noexcept { ::close(socket); }
void ensureNetworkStarted() noexcept {}
#endif

// ---- 原因码（与 net.h 和规范表一致）----

enum : int64_t {
  kBindFailed = 0,
  kConnectFailed = 1,
  kResolveFailed = 2,
  kAcceptFailed = 3,
  kSendFailed = 4,
  kRecvFailed = 5,
  kClosed = 6,
  kInvalidHandle = 7,
  kPermissionDenied = 8,
  kCancelled = 9,
};

constexpr int64_t kSuccess = -1;

int64_t fail(int64_t *errorCode, int64_t code) noexcept {
  if (errorCode != nullptr) *errorCode = code;
  return -1;
}

void *failPointer(int64_t *errorCode, int64_t code) noexcept {
  if (errorCode != nullptr) *errorCode = code;
  return nullptr;
}

/// 系统错误的粗细分类。只区分「没有权限」和「其余」：原因由函数名 + 变体说清，
/// 详细地址不进错误值（设计稿 §3）。
int64_t socketErrorCode() noexcept {
#ifdef _WIN32
  return ::WSAGetLastError() == WSAEACCES ? kPermissionDenied : kBindFailed;
#else
  return errno == EACCES ? kPermissionDenied : kBindFailed;
#endif
}

std::string borrowedText(const void *text) noexcept {
  if (text == nullptr) return {};
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

// ---- 假网络的队列 ----

struct FakeNetwork {
  std::deque<std::string> incoming;
};

// ---- 句柄 ----

struct NetHandle {
  bool listener = false;
  bool fake = false;
  bool closed = false;
  NativeSocket socket = kInvalidSocket;
  int64_t port = 0;
  // 假连接待读的字节（真连接不用这两个字段）。
  std::string pending;
  size_t cursor = 0;
};

/// 进程级 arena：单个句柄的存储不单独回收（设计稿 §1.2）。
std::vector<std::unique_ptr<NetHandle>> g_handles;

NetHandle *newHandle() noexcept {
  g_handles.emplace_back(new NetHandle());
  return g_handles.back().get();
}

/// 句柄可用吗：null / 已关闭 / 类型不符都算无效。
bool usable(const NetHandle *handle, bool listener) noexcept {
  return handle != nullptr && !handle->closed && handle->listener == listener;
}

/// `getsockname` / `getpeername` 里的端口。
int64_t portOf(NativeSocket socket) noexcept {
  sockaddr_in address{};
  SockLen length = static_cast<SockLen>(sizeof(address));
  if (::getsockname(socket, reinterpret_cast<sockaddr *>(&address), &length) != 0) return 0;
  return static_cast<int64_t>(ntohs(address.sin_port));
}

/// 解析 `host:port` 并连上去（IPv4、SOCK_STREAM），失败时写原因码。
NativeSocket connectSocket(const std::string &host, int64_t port, int64_t *errorCode) noexcept {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  const std::string service = std::to_string(port);
  addrinfo *resolved = nullptr;
  if (::getaddrinfo(host.empty() ? "127.0.0.1" : host.c_str(), service.c_str(), &hints,
                    &resolved) != 0)
    return static_cast<NativeSocket>(fail(errorCode, kResolveFailed));
  NativeSocket connected = kInvalidSocket;
  for (addrinfo *entry = resolved; entry != nullptr; entry = entry->ai_next) {
    NativeSocket candidate =
        ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
    if (candidate == kInvalidSocket) continue;
    if (::connect(candidate, entry->ai_addr, static_cast<SockLen>(entry->ai_addrlen)) == 0) {
      connected = candidate;
      break;
    }
    closeSocket(candidate);
  }
  ::freeaddrinfo(resolved);
  if (connected == kInvalidSocket) return static_cast<NativeSocket>(fail(errorCode, kConnectFailed));
  return connected;
}

}  // namespace

extern "C" {

void *thesis_fake_net_new() noexcept {
  // 非 null 就是「假」的标记；真假之分在调用点解决。
  return new FakeNetwork();
}

void *thesis_fake_net_incoming(void *net, const void *request) noexcept {
  if (net != nullptr)
    static_cast<FakeNetwork *>(net)->incoming.push_back(borrowedText(request));
  return net;
}

void *thesis_fake_net_listener(int64_t port) noexcept {
  NetHandle *handle = newHandle();
  handle->listener = true;
  handle->fake = true;
  // `port == 0` 固定记成 40000：example 要可重放，不能依赖调用顺序。
  handle->port = port == 0 ? 40000 : port;
  return handle;
}

void *thesis_fake_net_connection(const void *request) noexcept {
  NetHandle *handle = newHandle();
  handle->fake = true;
  handle->pending = borrowedText(request);
  return handle;
}

void *thesis_net_listen_raw(void *net, const void *host, int64_t port,
                            int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  // 假网络总是成功：`port == 0` 记成 40000（同上）。
  if (net != nullptr) return thesis_fake_net_listener(port);

  ensureNetworkStarted();
  const std::string hostText = borrowedText(host);
  const std::string service = std::to_string(port);
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  // 空串或 0.0.0.0 = 所有网卡。空串交给 AI_PASSIVE。
  const bool anyAddress = hostText.empty() || hostText == "0.0.0.0";
  if (anyAddress) hints.ai_flags = AI_PASSIVE;
  addrinfo *resolved = nullptr;
  if (::getaddrinfo(anyAddress ? nullptr : hostText.c_str(), service.c_str(), &hints,
                    &resolved) != 0)
    return failPointer(errorCode, kResolveFailed);

  NativeSocket socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (socket == kInvalidSocket) {
    ::freeaddrinfo(resolved);
    return failPointer(errorCode, kBindFailed);
  }
  int reuse = 1;
  ::setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse),
               static_cast<SockLen>(sizeof(reuse)));
  if (::bind(socket, resolved->ai_addr, static_cast<SockLen>(resolved->ai_addrlen)) != 0) {
    const int64_t code = socketErrorCode();
    ::freeaddrinfo(resolved);
    closeSocket(socket);
    return failPointer(errorCode, code);
  }
  ::freeaddrinfo(resolved);
  if (::listen(socket, SOMAXCONN) != 0) {
    const int64_t code = socketErrorCode();
    closeSocket(socket);
    return failPointer(errorCode, code);
  }
  NetHandle *handle = newHandle();
  handle->listener = true;
  handle->socket = socket;
  handle->port = portOf(socket);
  return handle;
}

int64_t thesis_net_local_port_raw(void *net, void *listener, int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  NetHandle *handle = static_cast<NetHandle *>(listener);
  if (!usable(handle, /*listener=*/true)) return fail(errorCode, kInvalidHandle);
  if (handle->fake || net != nullptr) return handle->port;
  const int64_t port = portOf(handle->socket);
  if (port <= 0) return fail(errorCode, kInvalidHandle);
  return port;
}

void *thesis_net_accept_raw(void *net, void *listener, int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  NetHandle *handle = static_cast<NetHandle *>(listener);
  if (!usable(handle, /*listener=*/true)) return failPointer(errorCode, kInvalidHandle);
  if (handle->fake || net != nullptr) {
    // 假网络：从队头取一条；队列空了就是确定性终止条件。
    if (net == nullptr) return failPointer(errorCode, kClosed);
    auto &queue = static_cast<FakeNetwork *>(net)->incoming;
    if (queue.empty()) return failPointer(errorCode, kClosed);
    NetHandle *connection = newHandle();
    connection->fake = true;
    connection->pending = queue.front();
    queue.pop_front();
    return connection;
  }
  NativeSocket accepted =
      ::accept(handle->socket, nullptr, nullptr);
  if (accepted == kInvalidSocket) return failPointer(errorCode, kAcceptFailed);
  NetHandle *connection = newHandle();
  connection->socket = accepted;
  connection->port = handle->port;
  return connection;
}

void *thesis_net_connect_raw(void *net, const void *host, int64_t port,
                             int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  if (net != nullptr) {
    // 假网络：造一个空连接，`recv` 立刻 EOF。
    NetHandle *connection = newHandle();
    connection->fake = true;
    return connection;
  }
  ensureNetworkStarted();
  NativeSocket socket = connectSocket(borrowedText(host), port, errorCode);
  if (socket == kInvalidSocket) return nullptr;
  NetHandle *connection = newHandle();
  connection->socket = socket;
  connection->port = port;
  return connection;
}

int64_t thesis_net_send_raw(void *net, void *conn, const void *bytes,
                            int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  NetHandle *handle = static_cast<NetHandle *>(conn);
  if (!usable(handle, /*listener=*/false)) return fail(errorCode, kInvalidHandle);
  const char *data = thesis_bytes_data(bytes);
  const int64_t length = thesis_bytes_length(bytes);
  if (handle->fake || net != nullptr) return length;  // 假的没有对端，写不会失败
  ensureNetworkStarted();
  int64_t sent = 0;
  while (sent < length) {
    const int chunk = ::send(handle->socket, data + sent,
                             static_cast<int>(length - sent), 0);
    if (chunk <= 0) return fail(errorCode, kSendFailed);
    sent += chunk;
  }
  return sent;
}

void *thesis_net_recv_raw(void *net, void *conn, int64_t maxBytes,
                          int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  NetHandle *handle = static_cast<NetHandle *>(conn);
  if (!usable(handle, /*listener=*/false)) return failPointer(errorCode, kInvalidHandle);
  if (maxBytes <= 0) return failPointer(errorCode, kRecvFailed);
  // 上限 16 MiB：给一个离谱的 `max_bytes` 一个确定的边界，而不是一次巨型分配。
  const size_t limit = static_cast<size_t>(
      maxBytes > 16 * 1024 * 1024 ? 16 * 1024 * 1024 : maxBytes);
  if (handle->fake || net != nullptr) {
    const size_t remaining = handle->pending.size() - handle->cursor;
    const size_t take = remaining < limit ? remaining : limit;
    const std::string chunk = handle->pending.substr(handle->cursor, take);
    handle->cursor += chunk.size();
    // 吐完再读返回空 Bytes：那是 EOF，不是错误（设计稿 §2.1）。
    return thesis_bytes_from_raw(chunk.data(), static_cast<int64_t>(chunk.size()));
  }
  ensureNetworkStarted();
  std::vector<char> buffer(limit);
  const int received = ::recv(handle->socket, buffer.data(), static_cast<int>(buffer.size()), 0);
  if (received < 0) return failPointer(errorCode, kRecvFailed);
  return thesis_bytes_from_raw(buffer.data(), static_cast<int64_t>(received));
}

void thesis_net_close_raw(void *net, void *handle) noexcept {
  (void)net;
  NetHandle *value = static_cast<NetHandle *>(handle);
  // 幂等：关一个已经关掉的句柄（或 null）是空操作。
  if (value == nullptr || value->closed) return;
  value->closed = true;
  if (!value->fake && value->socket != kInvalidSocket) {
    closeSocket(value->socket);
    value->socket = kInvalidSocket;
  }
}

void thesis_net_set_recv_timeout_ms(void *handle, int64_t ms) noexcept {
  // 只有测试用（net.h 里写清了理由）：假句柄没有套接字可设，静默忽略。
  NetHandle *value = static_cast<NetHandle *>(handle);
  if (value == nullptr || value->fake || value->socket == kInvalidSocket) return;
  if (ms < 0) ms = 0;
#ifdef _WIN32
  DWORD timeout = static_cast<DWORD>(ms);
  ::setsockopt(value->socket, SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<const char *>(&timeout), sizeof(timeout));
#else
  timeval timeout{};
  timeout.tv_sec = static_cast<time_t>(ms / 1000);
  timeout.tv_usec = static_cast<suseconds_t>((ms % 1000) * 1000);
  ::setsockopt(value->socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif
}

}  // extern "C"
