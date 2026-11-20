// `Net` 能力的运行期：同步语义的 TCP（Windows 可挂起任务）+ 脚本化的假网络。
// 设计见 specs/net-design.md §1–§4。
//
// 三件在这里说清的事：
//
// 1. **两套套接字**：Windows 走 Winsock2（`ws2_32`），其余平台走 BSD sockets。
//    差异只有三个类型别名和一个关闭函数，所以用一层很薄的 `NativeSocket` 收拢，
//    不去复制两遍业务逻辑。
// 2. **句柄是资源，不是值**：语言 ABI 传不透明 token，不解引用。
//    registry 只保存活动控制块；每个操作先取得 lease。close 移除登记并关
//    socket，在途操作结束后控制块释放。编译器按 evaluation/let 作用域清理。
// 3. **假网络只影响输入**：`fake_net()` 的队列里排着「进来的连接」，`net_accept`
//    从队头取；队列空了就是 `Closed` —— example 的确定性终止条件。假网络没有
//    对端，所以 `net_send` 只数字节、`net_recv` 只吐预置的字节。

#include "net.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include <unordered_map>
#include <limits>

#ifndef _WIN32
#include <cerrno>
#endif

#include "bytes.h"
#include "memory.h"
#include "poller.h"


#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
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
  std::mutex mutex;
  std::deque<std::string> incoming;
};

// ---- 句柄 ----

std::atomic<int64_t> g_liveHandleStorage{0};
struct NetHandle {
  NetHandle() noexcept { g_liveHandleStorage.fetch_add(1, std::memory_order_relaxed); }
  ~NetHandle() { g_liveHandleStorage.fetch_sub(1, std::memory_order_relaxed); }
  uintptr_t token = 0;
  bool listener = false;
  bool fake = false;
  std::atomic<bool> closed{false};
  bool nonblocking = false;
  // 非阻塞系统调用和 close 互斥；park 前必须释放锁。假连接也用它保护读游标。
  std::mutex mutex;
  NativeSocket socket = kInvalidSocket;
  int64_t port = 0;
  // 测试接缝设的接收超时（毫秒，0 = 无限等）；轮询器拿它当等待截止时间。
  std::atomic<int64_t> recvTimeoutMs{0};
  std::atomic<int64_t> deadlineMs{0};
  // 假连接待读的字节（真连接不用这两个字段）。
  std::string pending;
  size_t cursor = 0;
};

// Tokens are never dereferenced or reused. Removing an entry prevents new
// operations; shared leases retain storage while an existing operation finishes.
std::mutex g_handlesMutex;
std::unordered_map<uintptr_t, std::shared_ptr<NetHandle>> g_handles;
uintptr_t g_nextHandle = 1;

std::shared_ptr<NetHandle> newHandle() noexcept {
  try {
    auto handle = std::make_shared<NetHandle>();
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    if (g_nextHandle == std::numeric_limits<uintptr_t>::max()) return {};
    handle->token = g_nextHandle++;
    g_handles.emplace(handle->token, handle);
    return handle;
  } catch (...) { return {}; }
}

std::shared_ptr<NetHandle> findHandle(const void *token) noexcept {
  std::lock_guard<std::mutex> lock(g_handlesMutex);
  const auto found = g_handles.find(reinterpret_cast<uintptr_t>(token));
  return found == g_handles.end() ? std::shared_ptr<NetHandle>{} : found->second;
}

void *handleToken(const std::shared_ptr<NetHandle> &handle) noexcept {
  return handle ? reinterpret_cast<void *>(handle->token) : nullptr;
}

/// 句柄可用吗：null / 已关闭 / 类型不符都算无效。
bool usable(const NetHandle *handle, bool listener) noexcept {
  return handle != nullptr && !handle->closed.load(std::memory_order_acquire) && handle->listener == listener;
}

std::chrono::steady_clock::time_point operationDeadline(const NetHandle &handle) noexcept {
  const auto milliseconds = handle.deadlineMs.load(std::memory_order_acquire);
  return milliseconds == 0 ? std::chrono::steady_clock::time_point::max()
      : std::chrono::steady_clock::time_point(std::chrono::milliseconds(milliseconds));
}

/// `getsockname` / `getpeername` 里的端口。
int64_t portOf(NativeSocket socket) noexcept {
  sockaddr_in address{};
  SockLen length = static_cast<SockLen>(sizeof(address));
  if (::getsockname(socket, reinterpret_cast<sockaddr *>(&address), &length) != 0) return 0;
  return static_cast<int64_t>(ntohs(address.sin_port));
}

#ifdef _WIN32
bool setNonblocking(NativeSocket socket) noexcept {
  u_long enabled = 1;
  return ::ioctlsocket(socket, FIONBIO, &enabled) == 0;
}

#else
bool setNonblocking(NativeSocket socket) noexcept {
  const int flags = ::fcntl(socket, F_GETFL);
  return flags != -1 && ::fcntl(socket, F_SETFL, flags | O_NONBLOCK) != -1 &&
         ::fcntl(socket, F_SETFD, FD_CLOEXEC) != -1;
}
#endif

#ifdef _WIN32
bool usesIocp() noexcept { return thesis::io::backend() == thesis::io::Backend::Iocp; }

bool associateIocp(NativeSocket socket) noexcept {
  return thesis::io::associate(static_cast<uintptr_t>(socket));
}

constexpr DWORD kAcceptAddressLength = sizeof(sockaddr_in) + 16;
struct AcceptRequest {
  NativeSocket listener;
  NativeSocket accepted;
  std::array<char, 2 * kAcceptAddressLength> addresses{};
  DWORD bytes = 0;
};

unsigned long issueAccept(void *context, OVERLAPPED *overlapped) noexcept {
  auto *request = static_cast<AcceptRequest *>(context);
  LPFN_ACCEPTEX acceptEx = nullptr;
  GUID id = WSAID_ACCEPTEX;
  DWORD bytes = 0;
  if (::WSAIoctl(request->listener, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof(id),
                 &acceptEx, sizeof(acceptEx), &bytes, nullptr, nullptr) == SOCKET_ERROR)
    return static_cast<unsigned long>(::WSAGetLastError());
  if (acceptEx(request->listener, request->accepted, request->addresses.data(), 0,
               kAcceptAddressLength, kAcceptAddressLength, &request->bytes, overlapped)) return 0;
  return static_cast<unsigned long>(::WSAGetLastError());
}

struct ConnectRequest {
  NativeSocket socket;
  const sockaddr *address;
  int length;
  DWORD bytes = 0;
};

unsigned long issueConnect(void *context, OVERLAPPED *overlapped) noexcept {
  auto *request = static_cast<ConnectRequest *>(context);
  LPFN_CONNECTEX connectEx = nullptr;
  GUID id = WSAID_CONNECTEX;
  DWORD bytes = 0;
  if (::WSAIoctl(request->socket, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof(id),
                 &connectEx, sizeof(connectEx), &bytes, nullptr, nullptr) == SOCKET_ERROR)
    return static_cast<unsigned long>(::WSAGetLastError());
  if (connectEx(request->socket, request->address, request->length, nullptr, 0,
                &request->bytes, overlapped)) return 0;
  return static_cast<unsigned long>(::WSAGetLastError());
}

struct TransferRequest {
  NativeSocket socket;
  char *buffer;
  int length;
  bool receive;
  DWORD flags = 0;
};

unsigned long issueTransfer(void *context, OVERLAPPED *overlapped) noexcept {
  auto *request = static_cast<TransferRequest *>(context);
  // Winsock 在返回前获取 WSABUF 的内容；缓冲区和 flags 由调用方保持到结算。
  // 就算同步成功，也统一从完成包取字节数。
  WSABUF buffer{static_cast<ULONG>(request->length), request->buffer};
  const int result = request->receive
      ? ::WSARecv(request->socket, &buffer, 1, nullptr, &request->flags, overlapped, nullptr)
      : ::WSASend(request->socket, &buffer, 1, nullptr, 0, overlapped, nullptr);
  return result == 0 ? 0U : static_cast<unsigned long>(::WSAGetLastError());
}
#endif

using thesis::io::Clock;
using thesis::io::Interest;
using thesis::io::Result;

#ifdef _WIN32
int64_t iocpError(Result result, int64_t operationError) noexcept {
  if (result == Result::Closed) return kInvalidHandle;
  if (result == Result::Cancelled) return kCancelled;
  return operationError;
}
#endif

Result waitSocket(NativeSocket socket, const std::atomic<bool> &closed, Interest interest,
                  Clock::time_point deadline) noexcept;

// 阻塞回退直接调用原系统调用；Windows 轮询模式只在 WSAEWOULDBLOCK 时等待。
// 每次重试都在锁内重新检查句柄，防止关闭后误操作复用的套接字编号。
template <typename T, typename Call>
T socketCall(NetHandle *handle, T failure, Interest interest, int64_t *errorCode,
             int64_t operationError, const Call &call,
             Clock::time_point deadline = Clock::time_point::max()) noexcept {
  if (handle->nonblocking) {
    for (;;) {
      if (deadline <= Clock::now()) { fail(errorCode, operationError); return failure; }
      {
        std::lock_guard<std::mutex> lock(handle->mutex);
        if (handle->closed.load(std::memory_order_acquire)) {
          fail(errorCode, kInvalidHandle);
          return failure;
        }
        const T result = call();
        if (result != failure) return result;
#ifdef _WIN32
        if (::WSAGetLastError() != WSAEWOULDBLOCK) break;
#else
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) break;
#endif
      }
      const Result waited =
          waitSocket(handle->socket, handle->closed, interest, deadline);
      if (waited == Result::Ready) continue;
      fail(errorCode, waited == Result::Closed ? kInvalidHandle :
                      waited == Result::Cancelled ? kCancelled : operationError);
      return failure;
    }
    fail(errorCode, operationError);
    return failure;
  }
  const T result = call();
  if (result == failure) fail(errorCode, operationError);
  return result;
}

/// 解析 `host:port` 并连上去（IPv4、SOCK_STREAM），失败时写原因码。
Result waitSocket(NativeSocket socket, const std::atomic<bool> &closed, Interest interest,
                  Clock::time_point deadline) noexcept {
  if (thesis::io::enabled())
    return thesis::io::wait(static_cast<uintptr_t>(socket), closed, interest, deadline);
  for (;;) {
    const auto now = Clock::now();
    if (closed.load(std::memory_order_acquire)) return Result::Closed;
    if (deadline <= now) return Result::Timeout;
    const int timeout = deadline == Clock::time_point::max() ? 25 : static_cast<int>(
        std::min<int64_t>(25, std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count()));
#ifdef _WIN32
    WSAPOLLFD fd{socket, static_cast<short>(interest == Interest::Read ? POLLRDNORM : POLLWRNORM), 0};
    const int ready = ::WSAPoll(&fd, 1, timeout);
    if (ready < 0 && ::WSAGetLastError() == WSAEINTR) continue;
#else
    pollfd fd{socket, static_cast<short>(interest == Interest::Read ? POLLIN : POLLOUT), 0};
    const int ready = ::poll(&fd, 1, timeout);
    if (ready < 0 && errno == EINTR) continue;
#endif
    if (ready > 0) return Result::Ready;
    if (ready < 0) return Result::Failed;
  }
}

NativeSocket connectSocket(const std::string &host, int64_t port, bool nonblocking, int64_t *errorCode,
                           Clock::time_point deadline = Clock::time_point::max()) noexcept {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  const std::string service = std::to_string(port);
  addrinfo *resolved = nullptr;
  if (::getaddrinfo(host.empty() ? "127.0.0.1" : host.c_str(), service.c_str(), &hints,
                    &resolved) != 0)
    return static_cast<NativeSocket>(fail(errorCode, kResolveFailed));
  if (deadline <= Clock::now()) {
    ::freeaddrinfo(resolved);
    return static_cast<NativeSocket>(fail(errorCode, kConnectFailed));
  }
  NativeSocket connected = kInvalidSocket;
  for (addrinfo *entry = resolved; entry != nullptr; entry = entry->ai_next) {
    if (deadline <= Clock::now()) break;
    NativeSocket candidate =
        ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
    if (candidate == kInvalidSocket) continue;
    if (nonblocking && !setNonblocking(candidate)) {
      closeSocket(candidate);
      continue;
    }
    bool ok = ::connect(candidate, entry->ai_addr, static_cast<SockLen>(entry->ai_addrlen)) == 0;
#ifdef _WIN32
    const bool pending = ::WSAGetLastError() == WSAEWOULDBLOCK;
#else
    const bool pending = errno == EINPROGRESS || errno == EWOULDBLOCK;
#endif
    if (!ok && nonblocking && pending) {
      // candidate 未发布，只有本调用拥有它。可写并不代表连接成功，必须读 SO_ERROR。
      std::atomic<bool> closed{false};
      if (waitSocket(candidate, closed, Interest::Write, deadline) == Result::Ready) {
        int error = 0;
        SockLen length = sizeof(error);
        ok = ::getsockopt(candidate, SOL_SOCKET, SO_ERROR,
                          reinterpret_cast<char *>(&error), &length) == 0 && error == 0;
      }
    }
    if (ok) {
      connected = candidate;
      break;
    }
    closeSocket(candidate);
  }
  ::freeaddrinfo(resolved);
  if (connected == kInvalidSocket) return static_cast<NativeSocket>(fail(errorCode, kConnectFailed));
  return connected;
}

#ifdef _WIN32
NativeSocket connectIocpSocket(const std::string &host, int64_t port, int64_t *errorCode,
                               Clock::time_point deadline = Clock::time_point::max()) noexcept {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  const std::string service = std::to_string(port);
  addrinfo *resolved = nullptr;
  if (::getaddrinfo(host.empty() ? "127.0.0.1" : host.c_str(), service.c_str(), &hints,
                    &resolved) != 0)
    return static_cast<NativeSocket>(fail(errorCode, kResolveFailed));
  if (deadline <= Clock::now()) {
    ::freeaddrinfo(resolved);
    return static_cast<NativeSocket>(fail(errorCode, kConnectFailed));
  }
  NativeSocket connected = kInvalidSocket;
  int64_t failure = kConnectFailed;
  for (addrinfo *entry = resolved; entry != nullptr; entry = entry->ai_next) {
    if (deadline <= Clock::now()) break;
    NativeSocket candidate = ::WSASocket(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
                                         WSA_FLAG_OVERLAPPED);
    if (candidate == kInvalidSocket) continue;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(candidate, reinterpret_cast<sockaddr *>(&local), sizeof(local)) == SOCKET_ERROR ||
        !associateIocp(candidate)) {
      closeSocket(candidate);
      continue;
    }
    ConnectRequest request{candidate, entry->ai_addr, static_cast<int>(entry->ai_addrlen)};
    std::atomic<bool> closed{false};
    std::mutex socketMutex;
    const auto result = thesis::io::overlapped(static_cast<uintptr_t>(candidate), closed,
                                                socketMutex, issueConnect, &request, deadline);
    if (result.result == Result::Ready &&
        ::setsockopt(candidate, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, nullptr, 0) == 0) {
      connected = candidate;
      break;
    }
    closeSocket(candidate);
    if (result.result == Result::Cancelled) {
      failure = kCancelled;
      break;
    }
  }
  ::freeaddrinfo(resolved);
  if (connected == kInvalidSocket) return static_cast<NativeSocket>(fail(errorCode, failure));
  return connected;
}
#endif

NativeSocket openListenerSocket(const char *host, const char *service, int backlog,
                                int64_t *errorCode, bool http = false) noexcept {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  const bool anyAddress = !host || *host == '\0' || std::strcmp(host, "0.0.0.0") == 0;
  if (anyAddress) hints.ai_flags = AI_PASSIVE;
  addrinfo *resolved = nullptr;
  if (::getaddrinfo(anyAddress ? nullptr : host, service, &hints, &resolved) != 0)
    return static_cast<NativeSocket>(fail(errorCode, kResolveFailed));

#ifdef _WIN32
  NativeSocket socket = usesIocp()
      ? ::WSASocket(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED)
      : ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#else
  NativeSocket socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#endif
  if (socket == kInvalidSocket) {
    ::freeaddrinfo(resolved);
    return static_cast<NativeSocket>(fail(errorCode, kBindFailed));
  }
  int reuse = 1;
#ifdef _WIN32
  // Windows SO_REUSEADDR can let another listener bind the same port.
  // HTTP opts into exclusive ownership without changing the old ABI's policy.
  if (http) {
    if (::setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char *>(&reuse), sizeof(reuse)) != 0) {
      const int64_t code = socketErrorCode();
      ::freeaddrinfo(resolved);
      closeSocket(socket);
      return static_cast<NativeSocket>(fail(errorCode, code));
    }
  } else
#else
  (void)http;
#endif
    ::setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse),
                 static_cast<SockLen>(sizeof(reuse)));
  if (::bind(socket, resolved->ai_addr, static_cast<SockLen>(resolved->ai_addrlen)) != 0) {
    const int64_t code = socketErrorCode();
    ::freeaddrinfo(resolved);
    closeSocket(socket);
    return static_cast<NativeSocket>(fail(errorCode, code));
  }
  ::freeaddrinfo(resolved);
  if (::listen(socket, backlog) != 0) {
    const int64_t code = socketErrorCode();
    closeSocket(socket);
    return static_cast<NativeSocket>(fail(errorCode, code));
  }
  return socket;
}

}  // namespace

extern "C" {

void *thesis_fake_net_new() noexcept {
  // 非 null 就是「假」的标记；真假之分在调用点解决。
  return new FakeNetwork();
}

void *thesis_fake_net_incoming(void *net, const void *request) noexcept {
  if (net != nullptr) {
    auto &network = *static_cast<FakeNetwork *>(net);
    std::lock_guard<std::mutex> lock(network.mutex);
    network.incoming.push_back(borrowedText(request));
  }
  return net;
}

void *thesis_fake_net_listener(int64_t port) noexcept {
  auto handle = newHandle();
  if (!handle) return nullptr;
  handle->listener = true;
  handle->fake = true;
  // `port == 0` 固定记成 40000：example 要可重放，不能依赖调用顺序。
  handle->port = port == 0 ? 40000 : port;
  return handleToken(handle);
}

void *thesis_fake_net_connection(const void *request) noexcept {
  auto handle = newHandle();
  if (!handle) return nullptr;
  handle->fake = true;
  handle->pending = borrowedText(request);
  return handleToken(handle);
}

void *thesis_net_listen_raw(void *net, const void *host, int64_t port,
                            int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  // 假网络总是成功：`port == 0` 记成 40000（同上）。
  if (net != nullptr) return thesis_fake_net_listener(port);

  ensureNetworkStarted();
  const std::string hostText = borrowedText(host);
  const std::string service = std::to_string(port);
  const NativeSocket socket = openListenerSocket(hostText.c_str(), service.c_str(), SOMAXCONN,
                                                 errorCode);
  if (socket == kInvalidSocket) return nullptr;
#ifdef _WIN32
  const bool nonblocking = thesis::io::backend() == thesis::io::Backend::Poll;
  if (nonblocking ? !setNonblocking(socket) : (usesIocp() && !associateIocp(socket))) {
    closeSocket(socket);
    return failPointer(errorCode, kBindFailed);
  }
#else
  const bool nonblocking = thesis::io::enabled();
  if (nonblocking && !setNonblocking(socket)) {
    closeSocket(socket);
    return failPointer(errorCode, kBindFailed);
  }
#endif
  auto handle = newHandle();
  if (!handle) { closeSocket(socket); return failPointer(errorCode, kBindFailed); }
  handle->listener = true;
  handle->nonblocking = nonblocking;
  handle->socket = socket;
  handle->port = portOf(socket);
  return handleToken(handle);
}

int64_t thesis_net_local_port_raw(void *net, void *listener, int64_t *errorCode) noexcept {
  (void)net;
  if (errorCode != nullptr) *errorCode = kSuccess;
  auto lease = findHandle(listener);
  NetHandle *handle = lease.get();
  if (!usable(handle, /*listener=*/true)) return fail(errorCode, kInvalidHandle);
  return handle->port > 0 ? handle->port : fail(errorCode, kInvalidHandle);
}

void *thesis_net_accept_raw(void *net, void *listener, int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  auto lease = findHandle(listener);
  NetHandle *handle = lease.get();
  if (!usable(handle, /*listener=*/true)) return failPointer(errorCode, kInvalidHandle);
  if (handle->fake || net != nullptr) {
    // 假网络：从队头取一条；队列空了就是确定性终止条件。
    if (net == nullptr) return failPointer(errorCode, kClosed);
    auto &network = *static_cast<FakeNetwork *>(net);
    std::lock_guard<std::mutex> lock(network.mutex);
    auto &queue = network.incoming;
    if (queue.empty()) return failPointer(errorCode, kClosed);
    auto connection = newHandle();
    if (!connection) return nullptr;
    connection->fake = true;
    connection->pending = queue.front();
    queue.pop_front();
    return handleToken(connection);
  }
  ensureNetworkStarted();
  NativeSocket accepted = kInvalidSocket;
#ifdef _WIN32
  if (usesIocp()) {
    // AcceptEx 的完成包在监听 socket 上。子 socket 在发布给调用者前关联完成端口。
    accepted = ::WSASocket(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (accepted == kInvalidSocket) return failPointer(errorCode, kAcceptFailed);
    AcceptRequest request{handle->socket, accepted};
    const auto completed = thesis::io::overlapped(
        static_cast<uintptr_t>(handle->socket), handle->closed, handle->mutex,
        issueAccept, &request);
    if (completed.result != Result::Ready) {
      closeSocket(accepted);
      return failPointer(errorCode, iocpError(completed.result, kAcceptFailed));
    }
    // 完成包与 close 可竞争。更新上下文时监听句柄必须还有效，不能把已复用的
    // SOCKET 编号交给 Winsock。
    {
      std::lock_guard<std::mutex> lock(handle->mutex);
      if (handle->closed.load(std::memory_order_relaxed)) {
        closeSocket(accepted);
        return failPointer(errorCode, kInvalidHandle);
      }
      if (::setsockopt(accepted, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT,
                       reinterpret_cast<const char *>(&handle->socket), sizeof(handle->socket)) == SOCKET_ERROR) {
        closeSocket(accepted);
        return failPointer(errorCode, kAcceptFailed);
      }
    }
    if (!associateIocp(accepted)) {
      closeSocket(accepted);
      return failPointer(errorCode, kAcceptFailed);
    }
  } else
#endif
  {
    accepted = socketCall(handle, kInvalidSocket, Interest::Read, errorCode,
                          kAcceptFailed, [&] { return ::accept(handle->socket, nullptr, nullptr); });
    if (accepted == kInvalidSocket) return nullptr;
    if (handle->nonblocking && !setNonblocking(accepted)) {
      closeSocket(accepted);
      return failPointer(errorCode, kAcceptFailed);
    }
  }
  auto connection = newHandle();
  if (!connection) { closeSocket(accepted); return failPointer(errorCode, kAcceptFailed); }
  connection->nonblocking = handle->nonblocking;
  connection->socket = accepted;
  connection->port = handle->port;
  return handleToken(connection);
}

static void *connectWithDeadline(void *net, const void *host, int64_t port,
                                 int64_t *errorCode, Clock::time_point deadline) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  if (net != nullptr) {
    // 假网络：造一个空连接，`recv` 立刻 EOF。
    auto connection = newHandle();
    if (!connection) return nullptr;
    connection->fake = true;
    return handleToken(connection);
  }
  ensureNetworkStarted();
#ifdef _WIN32
  const auto mode = thesis::io::backend();
  const bool nonblocking = mode == thesis::io::Backend::Poll || deadline != Clock::time_point::max();
  NativeSocket socket = mode == thesis::io::Backend::Iocp
      ? connectIocpSocket(borrowedText(host), port, errorCode, deadline)
      : connectSocket(borrowedText(host), port, nonblocking, errorCode, deadline);
#else
  const bool nonblocking = thesis::io::enabled() || deadline != Clock::time_point::max();
  NativeSocket socket = connectSocket(borrowedText(host), port, nonblocking, errorCode, deadline);
#endif
  if (socket == kInvalidSocket) return nullptr;
  auto connection = newHandle();
  if (!connection) { closeSocket(socket); return failPointer(errorCode, kConnectFailed); }
  connection->nonblocking = nonblocking;
  connection->socket = socket;
  connection->port = port;
  if (deadline != Clock::time_point::max())
    connection->deadlineMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline.time_since_epoch()).count();
  return handleToken(connection);
}

void *thesis_net_connect_raw(void *net, const void *host, int64_t port,
                             int64_t *errorCode) noexcept {
  return connectWithDeadline(net, host, port, errorCode, Clock::time_point::max());
}

void *thesis_net_connect_timeout_raw(void *net, const void *host, int64_t port,
                                     int64_t timeoutMs, int64_t *errorCode) noexcept {
  if (timeoutMs <= 0) return failPointer(errorCode, kConnectFailed);
  const auto deadline = Clock::now() + std::chrono::milliseconds(std::min<int64_t>(timeoutMs, UINT32_MAX));
  return connectWithDeadline(net, host, port, errorCode, deadline);
}

int64_t thesis_net_send_raw(void *net, void *conn, const void *bytes,
                            int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  auto lease = findHandle(conn);
  NetHandle *handle = lease.get();
  if (!usable(handle, /*listener=*/false)) return fail(errorCode, kInvalidHandle);
  const char *data = thesis_bytes_data(bytes);
  const int64_t length = thesis_bytes_length(bytes);
  if (handle->fake || net != nullptr) return length;  // 假的没有对端，写不会失败
  ensureNetworkStarted();
  const auto deadline = operationDeadline(*handle);
  if (deadline <= Clock::now()) return fail(errorCode, kSendFailed);
  int64_t sent = 0;
#ifdef _WIN32
  if (usesIocp()) {
    // 同一套接字的 WSA 调用由 handle->mutex 串行投递，但不跨挂起持锁。
    // 这里保持原有的 TCP stream 语义：并发 send 调用之间没有消息边界。
    while (sent < length) {
      TransferRequest request{handle->socket, const_cast<char *>(data + sent),
                              static_cast<int>(std::min<int64_t>(INT_MAX, length - sent)), false};
      const auto completed = thesis::io::overlapped(
          static_cast<uintptr_t>(handle->socket), handle->closed, handle->mutex,
          issueTransfer, &request, deadline);
      if (completed.result != Result::Ready) {
        return fail(errorCode, iocpError(completed.result, kSendFailed));
      }
      if (completed.bytes == 0) return fail(errorCode, kSendFailed);
      sent += completed.bytes;
    }
    return sent;
  }
#endif
  while (sent < length) {
    const int chunk = socketCall(handle, -1, Interest::Write, errorCode, kSendFailed, [&] {
      return ::send(handle->socket, data + sent,
                    static_cast<int>(std::min<int64_t>(INT_MAX, length - sent)),
#ifdef MSG_NOSIGNAL
                    MSG_NOSIGNAL
#else
                    0
#endif
                    );
    }, deadline);
    if (chunk < 0) return -1;
    if (chunk == 0) return fail(errorCode, kSendFailed);
    sent += chunk;
  }
  return sent;
}

void *thesis_net_recv_raw(void *net, void *conn, int64_t maxBytes,
                          int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = kSuccess;
  auto lease = findHandle(conn);
  NetHandle *handle = lease.get();
  if (!usable(handle, /*listener=*/false)) return failPointer(errorCode, kInvalidHandle);
  if (maxBytes <= 0) return failPointer(errorCode, kRecvFailed);
  // 上限 16 MiB：给一个离谱的 `max_bytes` 一个确定的边界，而不是一次巨型分配。
  const size_t limit = static_cast<size_t>(
      maxBytes > 16 * 1024 * 1024 ? 16 * 1024 * 1024 : maxBytes);
  if (handle->fake || net != nullptr) {
    std::lock_guard<std::mutex> lock(handle->mutex);
    if (!usable(handle, false)) return failPointer(errorCode, kInvalidHandle);
    const size_t remaining = handle->pending.size() - handle->cursor;
    const size_t take = remaining < limit ? remaining : limit;
    const std::string chunk = handle->pending.substr(handle->cursor, take);
    handle->cursor += chunk.size();
    // 吐完再读返回空 Bytes：那是 EOF，不是错误（设计稿 §2.1）。
    return thesis_bytes_from_raw(chunk.data(), static_cast<int64_t>(chunk.size()));
  }
  ensureNetworkStarted();
  const auto timeout = handle->recvTimeoutMs.load(std::memory_order_relaxed);
  const auto deadline = std::min(operationDeadline(*handle),
      timeout == 0 ? Clock::time_point::max() : Clock::now() + std::chrono::milliseconds(timeout));
  if (deadline <= Clock::now()) return failPointer(errorCode, kRecvFailed);
  // 首次只分配堆缓冲，不触页；每次重试写入同一块区域。
  std::unique_ptr<char[]> buffer(new char[limit]);
#ifdef _WIN32
  if (usesIocp()) {
    TransferRequest request{handle->socket, buffer.get(), static_cast<int>(limit), true};
    const auto completed = thesis::io::overlapped(
        static_cast<uintptr_t>(handle->socket), handle->closed, handle->mutex,
        issueTransfer, &request, deadline);
    if (completed.result != Result::Ready) {
      return failPointer(errorCode, iocpError(completed.result, kRecvFailed));
    }
    return thesis_bytes_from_raw(buffer.get(), static_cast<int64_t>(completed.bytes));
  }
#endif
  const int received = socketCall(handle, -1, Interest::Read, errorCode, kRecvFailed, [&] {
    return ::recv(handle->socket, buffer.get(), static_cast<int>(limit), 0);
  }, deadline);
  if (received < 0) return nullptr;
  return thesis_bytes_from_raw(buffer.get(), static_cast<int64_t>(received));
}

void thesis_net_close_raw(void *net, void *token) noexcept {
  (void)net;
  std::shared_ptr<NetHandle> lease;
  {
    std::lock_guard<std::mutex> lock(g_handlesMutex);
    const auto found = g_handles.find(reinterpret_cast<uintptr_t>(token));
    if (found == g_handles.end()) return;
    lease = std::move(found->second);
    g_handles.erase(found);
  }
  NetHandle *value = lease.get();
  std::lock_guard<std::mutex> lock(value->mutex);
  if (value->closed.load(std::memory_order_acquire)) return;
#ifdef _WIN32
  if (usesIocp()) thesis::io::closeOverlapped(value->closed);
  else if (value->nonblocking) thesis::io::closeWaits(value->closed);
  else value->closed.store(true, std::memory_order_release);
#else
  thesis::io::closeWaits(value->closed);
#endif
  if (!value->fake && value->socket != kInvalidSocket) closeSocket(value->socket);
}

int64_t thesis_net_live_handles() noexcept {
  std::lock_guard<std::mutex> lock(g_handlesMutex);
  return static_cast<int64_t>(g_handles.size());
}

int64_t thesis_net_live_storage() noexcept {
  return g_liveHandleStorage.load(std::memory_order_relaxed);
}

void thesis_net_set_deadline_ms(void *token, int64_t ms) noexcept {
  auto handle = findHandle(token);
  if (!handle) return;
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      Clock::now().time_since_epoch()).count();
  handle->deadlineMs.store(ms <= 0 ? 0 : now + std::min<int64_t>(ms, UINT32_MAX),
                           std::memory_order_release);
}

void thesis_net_set_recv_timeout_ms(void *handle, int64_t ms) noexcept {
  // 只有测试用（net.h 里写清了理由）：假句柄没有套接字可设，静默忽略。
  auto lease = findHandle(handle);
  NetHandle *value = lease.get();
  if (value == nullptr || value->fake || value->socket == kInvalidSocket) return;
  std::lock_guard<std::mutex> lock(value->mutex);
  if (value->closed.load(std::memory_order_acquire)) return;
  ms = std::clamp<int64_t>(ms, 0, UINT32_MAX);
  // 轮询器用同一份值做等待截止时间（park 之后 SO_RCVTIMEO 拦不住我们）。
  value->recvTimeoutMs = ms;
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

namespace thesis::http_transport {

struct Listener {
  std::mutex mutex;
  std::atomic<bool> closed{false};
  NativeSocket socket = kInvalidSocket;
  int port = 0;
#ifndef _WIN32
  // Leave the write end closed on stop so every waiter observes persistent HUP.
  int wake[2] = {-1, -1};
#endif
  // Native poll may still use the descriptor after close() signals stop. Keep
  // the descriptor reserved until the last native poll returns.
  std::size_t nativeWaiters = 0;
};

struct Connection {
  NativeSocket socket = kInvalidSocket;
  // Readiness registration borrows this storage until the wait returns.
  std::atomic<bool> closed{false};
  std::mutex mutex;
};

namespace {

bool expired(Deadline deadline) noexcept { return deadline <= Clock::now(); }

int waitMilliseconds(Deadline deadline) noexcept {
  if (deadline == Deadline::max()) return -1;
  const auto now = Clock::now();
  if (deadline <= now) return 0;
  const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
  return static_cast<int>(std::min<decltype(remaining.count())>(remaining.count(), INT_MAX));
}

Status waitStatus(Result result) noexcept {
  switch (result) {
    case Result::Ready: return Status::ok;
    case Result::Timeout: return Status::timeout;
    case Result::Closed:
    case Result::Cancelled: return Status::closed;
    default: return Status::error;
  }
}

bool wouldBlock(int error) noexcept {
#ifdef _WIN32
  return error == WSAEWOULDBLOCK;
#else
  return error == EAGAIN || error == EWOULDBLOCK;
#endif
}

int nativeError() noexcept {
#ifdef _WIN32
  return ::WSAGetLastError();
#else
  return errno;
#endif
}

bool interrupted(int error) noexcept {
#ifdef _WIN32
  return error == WSAEINTR;
#else
  return error == EINTR;
#endif
}

bool configureNonblocking(NativeSocket socket) noexcept {
#ifdef _WIN32
  return setNonblocking(socket);
#else
  const int flags = ::fcntl(socket, F_GETFL);
  return flags != -1 && ::fcntl(socket, F_SETFL, flags | O_NONBLOCK) != -1 &&
         ::fcntl(socket, F_SETFD, FD_CLOEXEC) != -1;
#endif
}

// On the native fallback a worker blocks in poll, with its socket always in
// nonblocking mode. Retrying the syscall after readiness cannot hang on a race.
Status nativeWait(NativeSocket socket, Interest interest, Deadline deadline,
                  const Listener *listener = nullptr, const std::atomic<bool> *closed = nullptr) noexcept {
  for (;;) {
    if (listener && listener->closed.load(std::memory_order_acquire)) return Status::closed;
    if (closed && closed->load(std::memory_order_acquire)) return Status::closed;
    int milliseconds = waitMilliseconds(deadline);
    if (milliseconds == 0) return Status::timeout;
    if (closed && (milliseconds < 0 || milliseconds > 25)) milliseconds = 25;
#ifdef _WIN32
    // Block backend: bounded probes let shutdown observe the stop flag.
    if (listener) milliseconds = 25;
    WSAPOLLFD fd{socket, static_cast<short>(interest == Interest::Read ? POLLRDNORM : POLLWRNORM), 0};
    const int ready = ::WSAPoll(&fd, 1, milliseconds);
    const auto events = fd.revents;
#else
    pollfd fds[2]{{socket, static_cast<short>(interest == Interest::Read ? POLLIN : POLLOUT), 0},
                   {listener ? listener->wake[0] : -1, POLLIN, 0}};
    const int ready = ::poll(fds, listener ? 2 : 1, milliseconds);
    if (ready > 0 && fds[1].revents != 0) return Status::closed;
    const auto events = fds[0].revents;
#endif
    if (ready > 0) return (events & POLLNVAL) != 0 ? Status::error : Status::ok;
    if (ready < 0 && !interrupted(nativeError())) return Status::error;
    // A timer may be rounded or capped. Recompute from the absolute deadline.
  }
}

void closeNativeListener(Listener *listener) noexcept {
  if (listener->socket != kInvalidSocket) {
    closeSocket(listener->socket);
    listener->socket = kInvalidSocket;
  }
}

Status waitAccept(Listener *listener, NativeSocket socket) noexcept {
  if (io::backend() == io::Backend::Poll)
    return waitStatus(io::wait(static_cast<uintptr_t>(socket), listener->closed, Interest::Read));
  const Status status = nativeWait(socket, Interest::Read, Deadline::max(), listener);
  std::lock_guard<std::mutex> lock(listener->mutex);
  --listener->nativeWaiters;
  if (listener->closed.load(std::memory_order_relaxed)) {
    if (listener->nativeWaiters == 0) closeNativeListener(listener);
    return Status::closed;
  }
  return status;
}

Status acceptNative(Listener *listener, NativeSocket &accepted) noexcept {
  const bool nativePolling = io::backend() != io::Backend::Poll;
  for (;;) {
    NativeSocket socket;
    {
      std::lock_guard<std::mutex> lock(listener->mutex);
      if (listener->closed.load(std::memory_order_relaxed)) return Status::closed;
      socket = listener->socket;
      accepted = ::accept(socket, nullptr, nullptr);
      if (accepted != kInvalidSocket) return Status::ok;
      const int error = nativeError();
#ifdef _WIN32
      if (error == WSAECONNRESET || error == WSAECONNABORTED) continue;
#else
      if (error == ECONNABORTED) continue;
#endif
      if (interrupted(error)) continue;
      if (!wouldBlock(error)) return Status::error;
      if (nativePolling) ++listener->nativeWaiters;
    }
    const Status status = waitAccept(listener, socket);
    if (status != Status::ok) return status;
  }
}

#ifdef _WIN32
Status acceptIocp(Listener *listener, NativeSocket &accepted) noexcept {
  for (;;) {
    NativeSocket socket;
    {
      std::lock_guard<std::mutex> lock(listener->mutex);
      if (listener->closed.load(std::memory_order_relaxed)) return Status::closed;
      socket = listener->socket;
    }
    accepted = ::WSASocket(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (accepted == kInvalidSocket) return Status::error;
    AcceptRequest request{socket, accepted};
    const auto completed = io::overlapped(static_cast<uintptr_t>(socket), listener->closed,
                                          listener->mutex, issueAccept, &request);
    if (completed.result == Result::Failed &&
        (completed.error == WSAECONNRESET || completed.error == WSAECONNABORTED ||
         completed.error == ERROR_NETNAME_DELETED || completed.error == ERROR_CONNECTION_ABORTED)) {
      // A client reset a pending accept. Reissue with a fresh socket; do not
      // stop the entire accept loop or reuse a potentially connected socket.
      closeSocket(accepted);
      accepted = kInvalidSocket;
      continue;
    }
    if (completed.result != Result::Ready) return waitStatus(completed.result);
    {
      std::lock_guard<std::mutex> lock(listener->mutex);
      if (listener->closed.load(std::memory_order_relaxed)) return Status::closed;
      if (::setsockopt(accepted, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT,
                       reinterpret_cast<const char *>(&socket), sizeof(socket)) == SOCKET_ERROR)
        return Status::error;
    }
    return associateIocp(accepted) ? Status::ok : Status::error;
  }
}
#endif

IoResult transferResult(std::size_t bytes, bool receive) noexcept {
  if (bytes != 0) return {Status::ok, bytes};
  return {receive ? Status::eof : Status::error, 0};
}

IoResult transfer(Connection *connection, void *buffer, std::size_t length,
                  Deadline deadline, bool receive) noexcept {
  if (!connection) return {Status::closed, 0};
  if (length == 0) return {Status::ok, 0};
  if (!buffer) return {Status::error, 0};
  const int size = static_cast<int>(std::min(length, static_cast<std::size_t>(INT_MAX)));
  const NativeSocket socket = connection->socket;
#ifdef _WIN32
  if (usesIocp()) {
    TransferRequest request{socket, static_cast<char *>(buffer), size, receive};
    const auto completed = io::overlapped(static_cast<uintptr_t>(socket), connection->closed,
                                          connection->mutex, issueTransfer, &request, deadline);
    if (completed.result != Result::Ready) return {waitStatus(completed.result), 0};
    return transferResult(completed.bytes, receive);
  }
#endif
  const Interest interest = receive ? Interest::Read : Interest::Write;
#ifdef MSG_NOSIGNAL
  constexpr int sendFlags = MSG_NOSIGNAL;
#else
  constexpr int sendFlags = 0;
#endif
  auto *data = static_cast<char *>(buffer);
  for (;;) {
    if (expired(deadline)) return {Status::timeout, 0};
    int result, error;
    {
      std::lock_guard<std::mutex> lock(connection->mutex);
      if (connection->closed.load(std::memory_order_acquire)) return {Status::closed, 0};
      result = receive ? ::recv(socket, data, size, 0) : ::send(socket, data, size, sendFlags);
      error = result < 0 ? nativeError() : 0;
    }
    if (result >= 0) return transferResult(static_cast<std::size_t>(result), receive);
    if (interrupted(error)) continue;
    if (!wouldBlock(error)) return {Status::error, 0};
    Status waited;
    if (io::backend() == io::Backend::Poll)
      waited = waitStatus(io::wait(static_cast<uintptr_t>(socket), connection->closed,
                                   interest, deadline));
    else
      waited = nativeWait(socket, interest, deadline, nullptr, &connection->closed);
    if (waited != Status::ok) return {waited, 0};
  }
}

}  // namespace

Listener *listen(const char *host, int port, int backlog) noexcept {
  if (port < 0 || port > UINT16_MAX || backlog <= 0) return nullptr;
  ensureNetworkStarted();
  auto *listener = new (std::nothrow) Listener;
  if (!listener) return nullptr;

  char service[6];
  std::snprintf(service, sizeof(service), "%d", port);
  listener->socket = openListenerSocket(host, service, backlog, nullptr, /*http=*/true);
  if (listener->socket != kInvalidSocket) {
    listener->port = static_cast<int>(portOf(listener->socket));
#ifdef _WIN32
    const bool ready = usesIocp() ? associateIocp(listener->socket)
                                 : configureNonblocking(listener->socket);
#else
    const bool ready = configureNonblocking(listener->socket) && ::pipe(listener->wake) == 0 &&
                       ::fcntl(listener->wake[0], F_SETFD, FD_CLOEXEC) != -1 &&
                       ::fcntl(listener->wake[1], F_SETFD, FD_CLOEXEC) != -1;
#endif
    if (ready && listener->port > 0) return listener;
  }
  destroy(listener);
  return nullptr;
}

int local_port(const Listener *listener) noexcept { return listener ? listener->port : -1; }

void close(Listener *listener) noexcept {
  if (!listener) return;
  std::lock_guard<std::mutex> lock(listener->mutex);
  if (listener->closed.load(std::memory_order_relaxed)) return;
#ifdef _WIN32
  if (listener->socket != kInvalidSocket && usesIocp()) io::closeOverlapped(listener->closed);
  else if (listener->socket != kInvalidSocket && io::backend() == io::Backend::Poll)
    io::closeWaits(listener->closed);
  else listener->closed.store(true, std::memory_order_release);
#else
  io::closeWaits(listener->closed);
  if (listener->wake[1] != -1) {
    ::close(listener->wake[1]);
    listener->wake[1] = -1;
  }
#endif
  if (listener->nativeWaiters == 0) closeNativeListener(listener);
}

void destroy(Listener *listener) noexcept {
  if (!listener) return;
  close(listener);
#ifndef _WIN32
  if (listener->wake[0] != -1) ::close(listener->wake[0]);
#endif
  delete listener;
}

Status accept(Listener *listener, Connection *&out) noexcept {
  out = nullptr;
  if (!listener) return Status::closed;
  NativeSocket socket = kInvalidSocket;
#ifdef _WIN32
  Status status = usesIocp() ? acceptIocp(listener, socket) : acceptNative(listener, socket);
  if (status == Status::ok && !usesIocp() && !configureNonblocking(socket)) status = Status::error;
#else
  Status status = acceptNative(listener, socket);
  if (status == Status::ok && !configureNonblocking(socket)) status = Status::error;
#ifdef SO_NOSIGPIPE
  int enabled = 1;
  if (status == Status::ok && ::setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE,
                                           &enabled, sizeof(enabled)) != 0)
    status = Status::error;
#endif
#endif
  if (status == Status::ok) {
    // HTTP responses often contain separate small header and body writes.
    int noDelay = 1;
    (void)::setsockopt(socket, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char *>(&noDelay), sizeof(noDelay));
  }
  // Reject an accept that completed concurrently with shutdown if close won
  // before this publication check. An already published connection stays open.
  if (listener->closed.load(std::memory_order_acquire)) status = Status::closed;
  if (status == Status::ok) {
    out = new (std::nothrow) Connection;
    if (out) {
      out->socket = socket;
      return Status::ok;
    }
    status = Status::error;
  }
  if (socket != kInvalidSocket) closeSocket(socket);
  return status;
}

IoResult recv(Connection *connection, void *buffer, std::size_t capacity,
              Deadline deadline) noexcept {
  return transfer(connection, buffer, capacity, deadline, true);
}

IoResult send(Connection *connection, const void *buffer, std::size_t length,
              Deadline deadline) noexcept {
  return transfer(connection, const_cast<void *>(buffer), length, deadline, false);
}

void destroy(Connection *connection) noexcept {
  if (!connection) return;
  // All IOCP completions were drained before their owning call returned.
  close(connection);
  delete connection;
}

void close(Connection *connection) noexcept {
  if (!connection) return;
  std::lock_guard<std::mutex> lock(connection->mutex);
  if (connection->closed.load(std::memory_order_acquire)) return;
#ifdef _WIN32
  if (usesIocp()) io::closeOverlapped(connection->closed);
  else io::closeWaits(connection->closed);
#else
  io::closeWaits(connection->closed);
#endif
  closeSocket(connection->socket);
}

}  // namespace thesis::http_transport
