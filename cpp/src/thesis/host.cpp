// 常驻 JIT 宿主:把 `run` 的固定成本从「两次进程启动」压成「首次一次」。
//
// 只有 JIT 还不够:如果每个 `thesis run` 都自己建一个 LLJIT,那 `thesis.exe`
// 自己的启动成本还在,省下来的只是 clang。而这个工具的日常用法是**反复 run**,
// 所以真正该省的是「进程」本身。
//
// 形状:
//
//   thesis.exe run foo.ths
//     ├─ 没有活着的宿主 → CreateProcess(自己, --jit-host) / fork+exec
//     │                   然后连上它,把 bitcode 递过去
//     └─ 有宿主 → 直接把 bitcode 写进管道,读回 stdout 和退出码
//
// 宿主是同一个可执行文件的另一个模式,所以发布的仍然只有一个 thesis.exe。
//
// 协议(TCP 风格的字节流,整数一律小端 32 位):
//
//   请求:  'T','H','S','1' | u32 len | len 字节 bitcode
//   应答:  'T','H','S','1' | status | u32 outLen | out | u32 errLen | err
//          status = 0xFFFFFFFF 表示宿主自己出错(此时 out 为空、err 是原因)
//          status 的其余值 = 程序退出码
//
// 为什么 stdout 要抓回来:
//   JIT 出来的代码和宿主在同一个进程里,程序的 printf 写的是宿主的 stdout,
//   不是客户端的终端。而 `run` 的语义是「程序的输出出现在终端上」。所以宿主
//   把 1 / 2 临时指到临时文件上,跑完读回来一起发回去。
//
//   代价必须写清楚:程序在 JIT 里崩溃,宿主跟着死。这就是 `test` **不走这条路**
//   的原因——一个死循环的 example 不能把测试器挂掉。`test` 继续用 exe 子进程。

#include "thesis/host.h"

#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

// LLVM 的头必须在 windows.h 之前:windows.h 会定义 max/min 两个宏,
// 而 LLVM 头里的 std::max / std::min 会被它们替换成语法错误。
// (toolchain.cpp 是反过来排的,那里没包含 LLVM 头,所以没事。)
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

#include "thesis/error.h"
#include "thesis/jit.h"
#include "thesis/out.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace thesis {

namespace {

/* ---------- 小端整数 ---------- */

void putU32(std::string &out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}

bool getU32(const std::string &buf, size_t &pos, uint32_t &v) {
  if (pos + 4 > buf.size()) return false;
  v = 0;
  for (int i = 0; i < 4; ++i) {
    v |= static_cast<uint32_t>(static_cast<unsigned char>(buf[pos + i])) << (8 * i);
  }
  pos += 4;
  return true;
}

void appendBlob(std::string &out, const std::string &blob) {
  putU32(out, static_cast<uint32_t>(blob.size()));
  out += blob;
}

constexpr char kMagic[4] = {'T', 'H', 'S', '1'};
constexpr uint32_t kHostError = 0xFFFFFFFFu;
constexpr uint32_t kMaxPayload = 256u * 1024u * 1024u;

/// 宿主空闲多久自己退出。客户端下次 `run` 会重新起一个,所以这不是功能问题,
/// 只是别让一个后台进程在机器上挂一整天。
constexpr unsigned kIdleSeconds = 120;

/* ---------- 地址:一个进程一个,按 pid 区分 ---------- */
//
// Windows 用命名管道,Unix 用 unix domain socket。两者都是「名字 → 字节流」,
// 差别被 Channel 封起来,上面的协议代码一份。

std::string hostAddressFor(const std::string &id) {
#ifdef _WIN32
  return "\\\\.\\pipe\\thesis-jit-" + id;
#else
  return "/tmp/thesis-jit-" + id + ".sock";
#endif
}

/// 当前进程自己的可执行文件路径。
std::string selfPath();

/// 宿主和客户端约定的地址。
///
/// **不能用 pid**:每个 `thesis run` 都是一个新进程,pid 每次都不一样,
/// 于是每次都会「找不到宿主 → 起一个新的」,复用永远不发生。
///
/// 用「可执行文件路径 + 用户」做标识:`THESIS_JIT_ID` 默认是 thesis.exe
/// 的完整路径(哈希后),同一份二进制、同一个用户的多次 `run` 就落在同一个
/// 地址上。换一份构建 / 换个用户就自然是另一个宿主,不会串。
std::string hostId() {
  static std::string cached = [] {
    if (const char *env = std::getenv("THESIS_JIT_ID")) {
      if (*env != '\0') return std::string(env);
    }
    std::string seed = selfPath();
    if (seed.empty()) seed = "thesis";
#ifdef _WIN32
    if (const char *user = std::getenv("USERNAME")) seed += user;
#else
    if (const char *user = std::getenv("USER")) seed += user;
#endif
    // 简单的 FNV-1a:这里只要稳定、不需要抗碰撞。
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : seed) {
      h ^= c;
      h *= 1099511628211ull;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return std::string(buf);
  }();
  return cached;
}

std::string hostListenAddress() {
  if (const char *env = std::getenv("THESIS_JIT_ADDR")) {
    if (*env != '\0') return env;  // 完整地址(测试用)
  }
  return hostAddressFor(hostId());
}

/* ---------- 一个已连接的通道 ---------- */

class Channel {
 public:
  Channel() = default;
  ~Channel() {
    if (owns) close();
  }
  Channel(const Channel &) = delete;
  Channel &operator=(const Channel &) = delete;

  bool readExact(void *dst, size_t n);
  bool writeExact(const void *src, size_t n);

  bool readFrame(std::string &payload);
  bool writeFrame(const std::string &payload);

  void close();

  /// 这个 Channel 要不要负责关闭句柄。
  ///
  /// 服务端循环里句柄的生命周期比 Channel 长(要在同一个句柄上做
  /// DisconnectNamedPipe 再关闭),所以那里把它设成 false;客户端默认 true。
  bool owns = true;

  /// 句柄是不是以 FILE_FLAG_OVERLAPPED 打开的。
  ///
  /// 只有服务端的管道实例是;客户端连上来的句柄是同步的。
  /// 两种句柄混用同一套读写代码,所以这个必须显式记下来。
  bool overlapped = false;

#ifdef _WIN32
  HANDLE h = INVALID_HANDLE_VALUE;
#else
  int fd = -1;
#endif
};

void Channel::close() {
#ifdef _WIN32
  if (h != INVALID_HANDLE_VALUE) {
    CloseHandle(h);
    h = INVALID_HANDLE_VALUE;
  }
#else
  if (fd >= 0) {
    ::close(fd);
    fd = -1;
  }
#endif
}

#ifdef _WIN32

bool Channel::readExact(void *dst, size_t n) {
  auto *p = static_cast<char *>(dst);
  size_t got = 0;
  while (got < n) {
    DWORD chunk = 0;
    // 服务端的句柄是重叠模式(FILE_FLAG_OVERLAPPED),客户端的不是
    // (CreateFileA 开的普通句柄)。同一个函数要同时服务两边,所以不能
    // 无条件传 OVERLAPPED:对同步句柄传它,ReadFile 直接返回
    // ERROR_INVALID_PARAMETER。
    OVERLAPPED ov{};
    OVERLAPPED *ovp = overlapped ? &ov : nullptr;
    if (ovp != nullptr) ov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);

    BOOL ok = ReadFile(h, p + got, static_cast<DWORD>(n - got), &chunk, ovp);
    if (!ok && ovp != nullptr && GetLastError() == ERROR_IO_PENDING) {
      ok = WaitForSingleObject(ov.hEvent, INFINITE) == WAIT_OBJECT_0 &&
           GetOverlappedResult(h, &ov, &chunk, FALSE);
    }
    if (ovp != nullptr) CloseHandle(ov.hEvent);
    if (!ok || chunk == 0) return false;
    got += chunk;
  }
  return true;
}

bool Channel::writeExact(const void *src, size_t n) {
  auto *p = static_cast<const char *>(src);
  size_t sent = 0;
  while (sent < n) {
    DWORD chunk = 0;
    OVERLAPPED ov{};
    OVERLAPPED *ovp = overlapped ? &ov : nullptr;
    if (ovp != nullptr) ov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);

    BOOL ok = WriteFile(h, p + sent, static_cast<DWORD>(n - sent), &chunk, ovp);
    if (!ok && ovp != nullptr && GetLastError() == ERROR_IO_PENDING) {
      ok = WaitForSingleObject(ov.hEvent, INFINITE) == WAIT_OBJECT_0 &&
           GetOverlappedResult(h, &ov, &chunk, FALSE);
    }
    if (ovp != nullptr) CloseHandle(ov.hEvent);
    if (!ok || chunk == 0) return false;
    sent += chunk;
  }
  return true;
}

#else

bool Channel::readExact(void *dst, size_t n) {
  auto *p = static_cast<char *>(dst);
  size_t got = 0;
  while (got < n) {
    ssize_t k = ::read(fd, p + got, n - got);
    if (k <= 0) return false;
    got += static_cast<size_t>(k);
  }
  return true;
}

bool Channel::writeExact(const void *src, size_t n) {
  auto *p = static_cast<const char *>(src);
  size_t sent = 0;
  while (sent < n) {
    ssize_t k = ::write(fd, p + sent, n - sent);
    if (k <= 0) return false;
    sent += static_cast<size_t>(k);
  }
  return true;
}

#endif

bool Channel::readFrame(std::string &payload) {
  char magic[4];
  if (!readExact(magic, 4)) return false;
  if (std::memcmp(magic, kMagic, 4) != 0) return false;
  uint32_t len = 0;
  if (!readExact(&len, 4)) return false;
  if (len == 0 || len > kMaxPayload) return false;
  payload.resize(len);
  return readExact(payload.data(), len);
}

bool Channel::writeFrame(const std::string &payload) {
  if (!writeExact(kMagic, 4)) return false;
  uint32_t len = static_cast<uint32_t>(payload.size());
  return writeExact(&len, 4) && writeExact(payload.data(), len);
}

/* ---------- 诊断日志 ---------- */

/// 设了 `THESIS_JIT_TRACE_FILE` 就往里追加一行。
///
/// 宿主是被 CreateProcess 起来的,它的 stderr 不出现在终端上,所以
/// 「连接/断开到底走到哪一步」这种问题只能靠文件看。
void trace(const char *format, ...) {
  const char *path = std::getenv("THESIS_JIT_TRACE_FILE");
  if (path == nullptr) return;
  std::FILE *f = std::fopen(path, "ab");
  if (f == nullptr) return;
  va_list args;
  va_start(args, format);
  std::vfprintf(f, format, args);
  va_end(args);
  std::fputc('\n', f);
  std::fclose(f);
}

/* ---------- 把 1 / 2 临时接到临时文件上 ---------- */

/// 程序在 JIT 里的 printf 会写到宿主的 stdout 上。跑之前把 1 / 2 指到临时文件,
/// 跑完读回来、恢复、删掉。
class StdioCapture {
 public:
  bool begin(std::string &err) {
    std::error_code ec;
    base_ = std::filesystem::temp_directory_path(ec);
    if (ec) {
      err = "取不到临时目录:" + ec.message();
      return false;
    }
    path_ = base_ / ("thesis-jit-" + std::to_string(currentId()) + ".log");
    std::fflush(stdout);
    std::fflush(stderr);
    if (!redirect(path_, err)) return false;
    return true;
  }

  std::string end() {
    // 顺序是关键:先 flush,再恢复。
    //
    // 程序的 printf 用的是宿主的 CRT 缓冲。缓冲区里的字节只有在它自己 flush
    // 时才真正落到当时的 fd 上。如果先 restore 再 flush,这些字节会被写回
    // 原来的 NUL,临时文件里什么也没有——这正是「退出码对、输出为空」的成因。
    restore();
    std::string text;
    if (!path_.empty()) {
      std::FILE *f = std::fopen(path_.string().c_str(), "rb");
      if (f != nullptr) {
        char buf[4096];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
        std::fclose(f);
      }
      std::error_code ec;
      std::filesystem::remove(path_, ec);
      path_.clear();
    }
    return text;
  }

 private:
  static long currentId();

  bool redirect(const std::filesystem::path &p, std::string &err);
  void restore();

  int savedOut_ = -1;
  int savedErr_ = -1;

  std::filesystem::path base_;
  std::filesystem::path path_;
};

#ifdef _WIN32

long StdioCapture::currentId() { return static_cast<long>(GetCurrentProcessId()); }

bool StdioCapture::redirect(const std::filesystem::path &p, std::string &err) {
  int fd = _open(p.string().c_str(), _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY,
                 _S_IREAD | _S_IWRITE);
  if (fd < 0) {
    err = "建不了临时文件 " + p.string();
    return false;
  }
  savedOut_ = _dup(_fileno(stdout));
  savedErr_ = _dup(_fileno(stderr));
  _dup2(fd, _fileno(stdout));
  _dup2(fd, _fileno(stderr));
  _close(fd);
  return true;
}

void StdioCapture::restore() {
  std::fflush(stdout);
  std::fflush(stderr);
  if (savedOut_ >= 0) {
    _dup2(savedOut_, _fileno(stdout));
    _close(savedOut_);
    savedOut_ = -1;
  }
  if (savedErr_ >= 0) {
    _dup2(savedErr_, _fileno(stderr));
    _close(savedErr_);
    savedErr_ = -1;
  }
}

#else

long StdioCapture::currentId() { return static_cast<long>(::getpid()); }

bool StdioCapture::redirect(const std::filesystem::path &p, std::string &err) {
  int fd = ::open(p.string().c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    err = "建不了临时文件 " + p.string();
    return false;
  }
  savedOut_ = ::dup(STDOUT_FILENO);
  savedErr_ = ::dup(STDERR_FILENO);
  ::dup2(fd, STDOUT_FILENO);
  ::dup2(fd, STDERR_FILENO);
  ::close(fd);
  return true;
}

void StdioCapture::restore() {
  std::fflush(stdout);
  std::fflush(stderr);
  if (savedOut_ >= 0) {
    ::dup2(savedOut_, STDOUT_FILENO);
    ::close(savedOut_);
    savedOut_ = -1;
  }
  if (savedErr_ >= 0) {
    ::dup2(savedErr_, STDERR_FILENO);
    ::close(savedErr_);
    savedErr_ = -1;
  }
}

#endif

/* ---------- 跑一次请求 ---------- */

std::string serveOne(const std::string &bitcode) {
  std::string err;
  auto ctx = std::make_unique<llvm::LLVMContext>();
  std::unique_ptr<llvm::Module> mod = bitcodeToModule(*ctx, bitcode, err);
  if (!mod) {
    std::string reply;
    putU32(reply, kHostError);
    appendBlob(reply, "");
    appendBlob(reply, err);
    return reply;
  }

  int code = 0;
  std::string hostErr;
  std::string outText;

  StdioCapture capture;
  if (!capture.begin(err)) {
    hostErr = err;
    code = 1;
  } else {
    try {
      JitSession session;
      code = session.runModule(std::move(ctx), std::move(mod));
    } catch (const ThesisError &e) {
      hostErr = e.message;
      if (!e.hint.empty()) hostErr += "\n" + e.hint;
      code = 1;
    } catch (const std::exception &e) {
      hostErr = e.what();
      code = 1;
    }
    outText = capture.end();
  }
  std::string reply;
  putU32(reply, static_cast<uint32_t>(code));
  appendBlob(reply, outText);
  appendBlob(reply, hostErr);
  return reply;
}

/* ---------- 服务循环 ---------- */

#ifdef _WIN32

bool waitForClient(HANDLE pipe) {
  // 等一个有界的时间:没客户端连上来就把这个实例关掉,让宿主自己退出。
  if (ConnectNamedPipe(pipe, nullptr)) return true;
  return GetLastError() == ERROR_PIPE_CONNECTED;
}

int hostLoop() {
  const std::string name = hostListenAddress();

  // 整个宿主只建**一个**管道实例,服务无数次 run。
  //
  // 之前每轮都 CreateNamedPipe + DisconnectNamedPipe + 重建,结果是:
  // 客户端第二次 run 时旧实例还在释放过程中,新连接落在一个半关闭的管道上,
  // 然后双方一起等到空闲超时——症状正是「第二次 run 卡两分钟」。
  //
  // FILE_FLAG_OVERLAPPED 必须加:下面那个带 OVERLAPPED 的 ConnectNamedPipe
  // 只有在重叠模式下才有「超时后能取消」的语义。
  // 每服务一个客户端就换一个新的管道实例。
  //
  // 复用一个实例(DisconnectNamedPipe + 再 ConnectNamedPipe)在这套语义下不可靠:
  // 断开之后管道仍处于「已连接」状态,下一轮 ConnectNamedPipe 直接返回
  // ERROR_PIPE_CONNECTED,读到的却是空,于是宿主被判成该退出——现象是
  // 「run 完一秒后宿主就没了」,每次 run 都得重新起宿主。
  //
  // 换新实例则没有这个残留状态;旧实例关掉以后管道名立刻可以重新占住。
  // FILE_FLAG_OVERLAPPED 仍然需要:它让 ConnectNamedPipe 的超时可以取消。
  for (;;) {
    trace("[host] create instance");
    HANDLE pipe = CreateNamedPipeA(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 1 << 16,
                                   1 << 16, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
      trace("[host] CreateNamedPipe failed err=%lu", GetLastError());
      return 2;
    }

    // 空闲超时:等一段时间没人来就收摊。客户端下次会重新起一个。
    OVERLAPPED ov{};
    ov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    BOOL connected = ConnectNamedPipe(pipe, &ov);
    bool ok = connected != FALSE;
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
      DWORD wait = WaitForSingleObject(ov.hEvent, kIdleSeconds * 1000u);
      if (wait == WAIT_OBJECT_0) {
        DWORD dummy = 0;
        ok = GetOverlappedResult(pipe, &ov, &dummy, FALSE) != FALSE;
      } else {
        CancelIo(pipe);
        ok = false;
      }
    } else if (!ok && GetLastError() == ERROR_PIPE_CONNECTED) {
      ok = true;
    }
    CloseHandle(ov.hEvent);
    if (!ok) {
      trace("[host] connect timeout/abort, exit");
      CloseHandle(pipe);
      return 0;  // 空闲超时:正常收工
    }
    trace("[host] client connected");

    {
      Channel ch;
      ch.h = pipe;
      ch.owns = false;  // 句柄归 hostLoop 管:它在循环末尾负责断开和关闭
      ch.overlapped = true;  // 服务端实例是 FILE_FLAG_OVERLAPPED 打开的
      std::string request;
      if (ch.readFrame(request)) {
        trace("[host] got request %zu bytes", request.size());
        std::string reply = serveOne(request);
        trace("[host] reply %zu bytes", reply.size());
        ch.writeFrame(reply);
        trace("[host] reply written");
        // 等客户端把连接关掉(读不到数据 = 对端 CloseHandle)再回收实例。
        //
        // 不要「立刻 DisconnectNamedPipe」:命名管道是流式的,服务端主动断开
        // 会丢掉客户端还没读走的数据;实测症状是客户端只收到 4 字节魔数。
        // 也不要让客户端发 ACK:客户端在 CloseHandle 上会等缓冲读空,
        // 而宿主正卡着等 ACK,两边互等,单次 run 就变成两分钟。
        // 「读到对端关闭」这件事本身天然同步,不需要额外协议。
        char sink = 0;
        DWORD ignored = 0;
        OVERLAPPED drainOv{};
        drainOv.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        BOOL drained = ReadFile(pipe, &sink, 1, &ignored, &drainOv);
        if (!drained && GetLastError() == ERROR_IO_PENDING) {
          WaitForSingleObject(drainOv.hEvent, 5000);
          GetOverlappedResult(pipe, &drainOv, &ignored, FALSE);
        }
        CloseHandle(drainOv.hEvent);
        trace("[host] peer closed");
      } else {
        trace("[host] readFrame failed");
      }
      // 先断开再关:不让 CloseHandle 卡在「客户端还在读」上。
      FlushFileBuffers(pipe);
      DisconnectNamedPipe(pipe);
    }
    CloseHandle(pipe);
  }
  return 0;
}

#else

int hostLoop() {
  const std::string path = hostListenAddress();
  ::unlink(path.c_str());
  int server = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (server < 0) return 2;

  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path.c_str());
  if (::bind(server, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
    ::close(server);
    return 2;
  }
  ::listen(server, 1);

  for (;;) {
    int client = ::accept(server, nullptr, nullptr);
    if (client < 0) break;
    Channel ch;
    ch.fd = client;
    std::string request;
    if (!ch.readFrame(request)) continue;  // 客户端断开:回去等下一个
    std::string reply = serveOne(request);
    ch.writeFrame(reply);
    // 等客户端关连接再回收(和 Windows 那边同一个理由)。
    char sink = 0;
    (void)ch.readExact(&sink, 1);
    // Channel 析构关掉连接,循环回到 accept。
  }

  ::close(server);
  ::unlink(path.c_str());
  return 0;
}

#endif

/* ---------- 客户端 ---------- */

/// 尝试连上一个还活着的宿主。成功返回 true 并填好 `ch`。
bool connectHost(const std::string &pid, Channel &ch) {
#ifdef _WIN32
  const std::string name = hostAddressFor(pid);
  HANDLE h = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    return false;
  }
  ch.h = h;
  return true;
#else
  const std::string path = hostAddressFor(pid);
  int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return false;
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path.c_str());
  if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
    ::close(fd);
    return false;
  }
  ch.fd = fd;
  return true;
#endif
}

/// 起一个宿主进程。宿主是同一个 thesis.exe 的 `--jit-host` 模式。
///
/// 地址通过 `THESIS_JIT_ADDR` 传给宿主(完整的管道名 / socket 路径)。
/// 这样父子两边不需要各自推导名字:客户端算一次,原样传下去。
/// 这样父子两边不需要猜名字,也不会因为 pid 不同而对不上。
bool spawnHost(const std::string &exePath, std::string &err) {
  const std::string addr = hostAddressFor(hostId());
#ifdef _WIN32
  std::string cmd = "\"" + exePath + "\" " + kJitHostCommand;

  STARTUPINFOA si{};
  si.cb = sizeof(si);
  // bInheritHandles=FALSE:宿主**不继承**客户端的标准句柄。
  //
  // 这一条是必需的,不是洁癖:客户端可能是被 PowerShell / CI 用管道拉起来的,
  // 那些管道句柄一旦被宿主继承,上游就会一直等到宿主退出才认为「管道关了」。
  // 现象是:命令行里直接 `thesis run x.ths`,输出对了、退出码也对了,
  // 可 Shell 还在等两分钟——直到宿主空闲超时。
  //
  // 不继承也没有副作用:宿主的 stdout 只需要能写(它自己会在 runJitHost 里
  // 指到 NUL,再由 StdioCapture 换到临时文件),从来不用继承来的那份。
  (void)si;

  SetEnvironmentVariableA("THESIS_JIT_ADDR", addr.c_str());
  PROCESS_INFORMATION pi{};
  std::vector<char> mutableCmd(cmd.begin(), cmd.end());
  mutableCmd.push_back('\0');
  BOOL ok = CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  SetEnvironmentVariableA("THESIS_JIT_ADDR", nullptr);
  if (!ok) {
    err = "起不了 JIT 宿主(" + exePath + "):错误码 " + std::to_string(GetLastError());
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
#else
  pid_t pid = ::fork();
  if (pid < 0) {
    err = "fork 失败";
    return false;
  }
  if (pid == 0) {
    int nul = ::open("/dev/null", O_WRONLY);
    if (nul >= 0) {
      ::dup2(nul, STDOUT_FILENO);
      ::dup2(nul, STDERR_FILENO);
      ::close(nul);
    }
    ::setenv("THESIS_JIT_ADDR", addr.c_str(), 1);
    ::execl(exePath.c_str(), exePath.c_str(), kJitHostCommand, static_cast<char *>(nullptr));
    _exit(127);
  }
  return true;
#endif
}

/// 等宿主的地址出现:反复尝试连,连上就成功。
///
/// 这里不能「探测文件是否存在」了事:Windows 上管道只有 ConnectNamedPipe
/// 之后才存在,而 POSIX 上 socket 文件先出现、listen 可能还差一拍。
/// 统一做法就是真连一次——连上即就绪,顺带把连接交给调用方。
bool waitForHost(const std::string &pid, int millis, Channel &ch) {
  for (int waited = 0; waited < millis; waited += 5) {
    if (connectHost(pid, ch)) return true;
#ifdef _WIN32
    Sleep(5);
#else
    ::usleep(5000);
#endif
  }
  return false;
}

std::string selfPath() {
#ifdef _WIN32
  char buf[MAX_PATH];
  DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
  if (n == 0 || n == MAX_PATH) return std::string();
  return std::string(buf, n);
#else
  std::error_code ec;
  auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
  return ec ? std::string() : p.string();
#endif
}

/// 把客户端给的 argv[0] 变成能直接 CreateProcess 的绝对路径。
///
/// 不能直接用 argv[0]:`thesis run x.ths` 时它可能只是 `run`(相对当前目录)、
/// 也可能根本不在当前目录里。取不到就退回「当前进程自己的路径」——
/// 那才是唯一能保证指向同一个二进制的答案。
std::string resolveExePath(const std::string &hint) {
  std::error_code ec;
  if (!hint.empty()) {
    std::filesystem::path p(hint);
    if (p.is_relative()) {
      std::filesystem::path abs = std::filesystem::absolute(p, ec);
      if (!ec) p = abs;
    }
    if (std::filesystem::is_regular_file(p, ec) && !ec) {
      return p.string();
    }
  }
  return selfPath();
}

}  // namespace

/* ---------- 对外 ---------- */

void prepareJitHostStdio() {
  // 宿主绝不往控制台上写:它的 stdout 是「被客户端抓走再转发」的,
  // 不是给自己用的。
  //
  // 为什么必须在 attach 之前做:out.cpp 的 `stdoutText().attach()` 会看当时
  // fd 1 是不是控制台,是就装 ConsoleStdoutBuf——那个类缓存的是**控制台句柄**,
  // 而不是 fd。宿主继承了客户端控制台句柄时,StdioCapture 后面即使把 fd 1
  // 换到临时文件,WriteConsoleW 仍然直奔控制台,于是一边被 JIT 程序占住、
  // 一边和客户端的同类调用互相等,单次 run 就变成两分钟。
  //
  // 把 fd 1/2 先指到 NUL,attach 看到的就是一个普通文件句柄,
  // 走的是 WriteFile;之后 StdioCapture 在它之上重定向,一切都对。
#ifdef _WIN32
  int nul = _open("NUL", _O_WRONLY | _O_BINARY);
  if (nul >= 0) {
    _dup2(nul, _fileno(stdout));
    _dup2(nul, _fileno(stderr));
    _close(nul);
  }
#else
  int nul = ::open("/dev/null", O_WRONLY);
  if (nul >= 0) {
    ::dup2(nul, STDOUT_FILENO);
    ::dup2(nul, STDERR_FILENO);
    ::close(nul);
  }
#endif
}

int runJitHost(const std::vector<std::string> &) { return hostLoop(); }

bool jitHostReachable() {
  Channel ch;
  return connectHost(hostId(), ch);
}

JitRunResult runInHost(const std::string &exePathHint, llvm::Module &module) {
  JitRunResult result;

  Channel ch;
  if (!connectHost(hostId(), ch)) {
    const std::string exe = resolveExePath(exePathHint);
    if (exe.empty()) {
      result.error = "找不到 thesis 自己的路径,起不了 JIT 宿主";
      result.code = 1;
      return result;
    }
    std::string err;
    if (!spawnHost(exe, err)) {
      result.error = err;
      result.code = 1;
      return result;
    }
    // 宿主起来要一点时间:LLVM 目标初始化在冷启动时能吃掉一秒多,
    // 然后才建管道实例。给足 10 秒——这是「第一次 run」的一次性成本,
    // 之后复用宿主时这条路径根本不会走。
    if (!waitForHost(hostId(), 10000, ch)) {
      result.error = "JIT 宿主没有在规定时间里连上(" + exe + ")";
      result.code = 1;
      return result;
    }
  }

  const std::string bitcode = moduleToBitcode(module);
  if (!ch.writeFrame(bitcode)) {
    result.error = "把 bitcode 发给宿主时连接断了";
    result.code = 1;
    return result;
  }

  std::string reply;
  if (!ch.readFrame(reply)) {
    result.error = "宿主没有回话(可能已经退出)";
    result.code = 1;
    return result;
  }
  // 把连接关掉就走。宿主那边靠「读到对端关闭」知道可以回收实例了,
  // 不需要另发 ACK——见 hostLoop 里那段注释。
  ch.close();

  size_t pos = 0;
  uint32_t status = 0;
  if (!getU32(reply, pos, status)) {
    result.error = "宿主的应答不完整";
    result.code = 1;
    return result;
  }
  std::string outText;
  std::string errText;
  auto takeBlob = [&](std::string &dst) {
    uint32_t len = 0;
    if (!getU32(reply, pos, len)) return false;
    if (pos + len > reply.size()) return false;
    dst.assign(reply, pos, len);
    pos += len;
    return true;
  };
  if (!takeBlob(outText) || !takeBlob(errText)) {
    result.error = "宿主的应答不完整";
    result.code = 1;
    return result;
  }

  result.stdoutText = std::move(outText);
  result.stderrText = std::move(errText);
  if (status == kHostError) {
    result.code = 1;
    result.error = result.stderrText;
    return result;
  }
  // status 是 uint32_t:不走 int,否则 0xC0000005 这种崩溃码会变成负数。
  result.code = static_cast<int64_t>(status);
  return result;
}

}  // namespace thesis
