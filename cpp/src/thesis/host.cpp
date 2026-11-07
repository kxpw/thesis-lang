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
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

// LLVM 的头必须在 windows.h 之前:windows.h 会定义 max/min 两个宏,
// 而 LLVM 头里的 std::max / std::min 会被它们替换成语法错误。
// (toolchain.cpp 是反过来排的,那里没包含 LLVM 头,所以没事。)
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

#include "thesis/error.h"
#include "thesis/jit.h"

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

std::string hostAddressFor(long pid) {
#ifdef _WIN32
  return "\\\\.\\pipe\\thesis-jit-" + std::to_string(pid);
#else
  return "/tmp/thesis-jit-" + std::to_string(pid) + ".sock";
#endif
}

/// 当前进程的 pid。宿主和客户端用**同一个 pid 的地址**做约定:客户端启动
/// 宿主时把**自己的** pid 通过 `THESIS_JIT_ADDR` 传下去,宿主照着用它,
/// 这样两边算出来的名字必然一致(不需要猜、也不依赖父子关系的先后)。
long selfPid() {
#ifdef _WIN32
  return static_cast<long>(GetCurrentProcessId());
#else
  return static_cast<long>(::getpid());
#endif
}

/// 宿主该监听哪个地址。
///
/// - 作为 `--jit-host` 被启动时:客户端通过 `THESIS_JIT_ADDR` 指定(自己的 pid);
/// - 独立跑起来(测试/调试)时:用自己的 pid。
std::string hostListenAddress() {
  if (const char *env = std::getenv("THESIS_JIT_ADDR")) {
    if (*env != '\0') return hostAddressFor(std::atol(env));
  }
  return hostAddressFor(selfPid());
}

/* ---------- 一个已连接的通道 ---------- */

class Channel {
 public:
  Channel() = default;
  ~Channel() { close(); }
  Channel(const Channel &) = delete;
  Channel &operator=(const Channel &) = delete;

  bool readExact(void *dst, size_t n);
  bool writeExact(const void *src, size_t n);

  bool readFrame(std::string &payload);
  bool writeFrame(const std::string &payload);

  void close();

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
    if (!ReadFile(h, p + got, static_cast<DWORD>(n - got), &chunk, nullptr) || chunk == 0) {
      return false;
    }
    got += chunk;
  }
  return true;
}

bool Channel::writeExact(const void *src, size_t n) {
  auto *p = static_cast<const char *>(src);
  size_t sent = 0;
  while (sent < n) {
    DWORD chunk = 0;
    if (!WriteFile(h, p + sent, static_cast<DWORD>(n - sent), &chunk, nullptr) || chunk == 0) {
      return false;
    }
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

  for (;;) {
    HANDLE pipe = CreateNamedPipeA(name.c_str(), PIPE_ACCESS_DUPLEX,
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 1 << 16,
                                   1 << 16, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return 2;

    // 空闲超时:等两分钟没人来就收摊。客户端下次会重新起一个。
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
      CloseHandle(pipe);
      return 0;  // 空闲超时:正常收工
    }

    Channel ch;
    ch.h = pipe;
    std::string request;
    if (!ch.readFrame(request)) break;

    std::string reply = serveOne(request);
    if (!ch.writeFrame(reply)) break;

    // 一次 `run` 一个连接:断开后回去等下一个。同一个宿主可以服务很多次 run。
    FlushFileBuffers(pipe);
    DisconnectNamedPipe(pipe);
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
    if (!ch.readFrame(request)) break;
    std::string reply = serveOne(request);
    if (!ch.writeFrame(reply)) break;
  }

  ::close(server);
  ::unlink(path.c_str());
  return 0;
}

#endif

/* ---------- 客户端 ---------- */

/// 尝试连上一个还活着的宿主。成功返回 true 并填好 `ch`。
bool connectHost(long pid, Channel &ch) {
#ifdef _WIN32
  const std::string name = hostAddressFor(pid);
  HANDLE h = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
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
/// 地址通过 `THESIS_JIT_ADDR` 传给宿主:里面是**客户端自己的 pid**。
/// 这样父子两边不需要猜名字,也不会因为 pid 不同而对不上。
bool spawnHost(const std::string &exePath, std::string &err) {
  const std::string addr = std::to_string(selfPid());
#ifdef _WIN32
  std::string cmd = "\"" + exePath + "\" " + kJitHostCommand;

  STARTUPINFOA si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  // 宿主自己的 stdout 走 null:程序的输出是被抓回来的,不走继承的终端,
  // 否则 `run` 的输出会重复出现一次。
  HANDLE nul = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                           nullptr);
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = nul;
  si.hStdError = nul;

  SetEnvironmentVariableA("THESIS_JIT_ADDR", addr.c_str());
  PROCESS_INFORMATION pi{};
  std::vector<char> mutableCmd(cmd.begin(), cmd.end());
  mutableCmd.push_back('\0');
  BOOL ok = CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  SetEnvironmentVariableA("THESIS_JIT_ADDR", nullptr);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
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

/// 等宿主的地址出现(Windows 上是管道就绪,Unix 上是 socket 文件出现)。
bool waitForHost(long pid, int millis) {
#ifdef _WIN32
  const std::string name = hostAddressFor(pid);
  for (int waited = 0; waited < millis; waited += 5) {
    HANDLE h = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == nullptr) {
      CloseHandle(h);
      return true;
    }
    Sleep(5);
  }
  return false;
#else
  const std::string path = hostAddressFor(pid);
  for (int waited = 0; waited < millis; waited += 5) {
    if (std::filesystem::exists(path)) return true;
    ::usleep(5000);
  }
  return false;
#endif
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

int runJitHost(const std::vector<std::string> &) { return hostLoop(); }

bool jitHostReachable() {
  Channel ch;
  return connectHost(selfPid(), ch);
}

JitRunResult runInHost(const std::string &exePathHint, llvm::Module &module) {
  JitRunResult result;

  Channel ch;
  if (!connectHost(selfPid(), ch)) {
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
    // 宿主起来要一点时间(LLVM 目标初始化)。给它一秒,足够;
    // 起不来就明确报「连不上」,而不是无限等。
    (void)waitForHost(selfPid(), 1500);
    if (!connectHost(selfPid(), ch)) {
      result.error = "JIT 宿主没有在规定时间里连上";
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
  result.code = static_cast<int>(status);
  return result;
}

}  // namespace thesis
