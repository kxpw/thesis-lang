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
#include <cerrno>
#include <poll.h>
#include <sys/file.h>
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

std::string selfPath();

// One endpoint per executable version and user temp directory, shared by CLI processes.
std::string hostListenAddress() {
  std::error_code ec;
  const std::filesystem::path exe(selfPath());
  const auto stamp = std::filesystem::last_write_time(exe, ec);
  std::string identity = exe.string();
  if (!ec) identity += std::to_string(stamp.time_since_epoch().count());
  const auto temp = std::filesystem::temp_directory_path(ec);
  identity += temp.string();
  uint64_t hash = 14695981039346656037ull;
  for (unsigned char c : identity) { hash ^= c; hash *= 1099511628211ull; }
#ifdef _WIN32
  return std::string(2, char(92)) + "." + char(92) + "pipe" + char(92) + "thesis-jit-" + std::to_string(hash);
#else
  return (temp / ("thesis-jit-" + std::to_string(hash) + ".sock")).string();
#endif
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
  ~StdioCapture() { restore(); closeFiles(); }
  bool begin(std::string &err) {
    std::fflush(nullptr);
    out_ = std::tmpfile();
    err_ = std::tmpfile();
    if (!out_ || !err_) { err = "建不了 JIT 输出临时文件"; return false; }
#ifdef _WIN32
    savedOut_ = _dup(_fileno(stdout));
    savedErr_ = _dup(_fileno(stderr));
    if (savedOut_ < 0 || savedErr_ < 0 ||
        _dup2(_fileno(out_), _fileno(stdout)) != 0 ||
        _dup2(_fileno(err_), _fileno(stderr)) != 0) {
#else
    savedOut_ = ::dup(STDOUT_FILENO);
    savedErr_ = ::dup(STDERR_FILENO);
    if (savedOut_ < 0 || savedErr_ < 0 ||
        ::dup2(fileno(out_), STDOUT_FILENO) < 0 ||
        ::dup2(fileno(err_), STDERR_FILENO) < 0) {
#endif
      err = "重定向 JIT 输出失败";
      restore();
      return false;
    }
    return true;
  }
  void end(std::string &out, std::string &err) {
    restore();
    out = read(out_);
    err = read(err_);
    closeFiles();
  }
 private:
  static std::string read(std::FILE *file) {
    std::rewind(file);
    std::string text;
    char buffer[4096];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), file)) != 0) text.append(buffer, n);
    return text;
  }
  void restore() {
    std::fflush(nullptr);
#ifdef _WIN32
    if (savedOut_ >= 0) { _dup2(savedOut_, _fileno(stdout)); _close(savedOut_); }
    if (savedErr_ >= 0) { _dup2(savedErr_, _fileno(stderr)); _close(savedErr_); }
#else
    if (savedOut_ >= 0) { ::dup2(savedOut_, STDOUT_FILENO); ::close(savedOut_); }
    if (savedErr_ >= 0) { ::dup2(savedErr_, STDERR_FILENO); ::close(savedErr_); }
#endif
    savedOut_ = savedErr_ = -1;
  }
  void closeFiles() {
    if (out_) std::fclose(out_);
    if (err_) std::fclose(err_);
    out_ = err_ = nullptr;
  }
  int savedOut_ = -1, savedErr_ = -1;
  std::FILE *out_ = nullptr, *err_ = nullptr;
};

/* ---------- 跑一次请求 ---------- */

std::string serveOne(JitSession &session, const std::string &bitcode) {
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
  std::string outText, errText;

  StdioCapture capture;
  if (!capture.begin(err)) {    hostErr = err;
    code = 1;
  } else {
    try {
      code = session.runModule(std::move(ctx), std::move(mod));
    } catch (const ThesisError &e) {
      hostErr = e.message;
      if (!e.hint.empty()) hostErr += "\n" + e.hint;
      code = 1;
    } catch (const std::exception &e) {
      hostErr = e.what();
      code = 1;
    }
    capture.end(outText, errText);
  }

  std::string reply;
  putU32(reply, hostErr.empty() ? static_cast<uint32_t>(code) : kHostError);
  appendBlob(reply, outText);
  appendBlob(reply, hostErr.empty() ? errText : hostErr);
  return reply;
}

/* ---------- 服务循环 ---------- */

#ifdef _WIN32

int hostLoop() {
  const std::string name = hostListenAddress();
  JitSession session;
  for (;;) {
    HANDLE pipe = CreateNamedPipeA(name.c_str(), PIPE_ACCESS_DUPLEX,
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
                                   1 << 16, 1 << 16, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return 2;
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
      }
    } else if (!ok && GetLastError() == ERROR_PIPE_CONNECTED) {
      ok = true;
    }
    CloseHandle(ov.hEvent);
    if (!ok) { CloseHandle(pipe); return 0; }
    Channel ch;
    ch.h = pipe;
    std::string request;
    if (ch.readFrame(request) && !request.empty()) {
      const std::string reply = serveOne(session, request);
      ch.writeFrame(reply);
      FlushFileBuffers(pipe);
    }
    ch.h = INVALID_HANDLE_VALUE;
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
  }
}

#else

int hostLoop() {
  const std::string path = hostListenAddress();
  // Serialize startup across independent clients without unlinking a live socket.
  const int lock = ::open((path + ".lock").c_str(), O_CREAT | O_RDWR, 0600);
  if (lock < 0) return 2;
  if (::flock(lock, LOCK_EX | LOCK_NB) != 0) { ::close(lock); return 2; }
  ::unlink(path.c_str());
  int server = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (server < 0) { ::close(lock); return 2; }
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (path.size() >= sizeof(addr.sun_path)) { ::close(server); ::close(lock); return 2; }
  std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path.c_str());
  if (::bind(server, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 ||
      ::chmod(path.c_str(), 0600) != 0 || ::listen(server, 8) != 0) {
    ::close(server); ::close(lock); return 2;
  }
  JitSession session;
  for (;;) {
    pollfd ready{server, POLLIN, 0};
    int state;
    do { state = ::poll(&ready, 1, kIdleSeconds * 1000); } while (state < 0 && errno == EINTR);
    if (state <= 0) break;
    int client = ::accept(server, nullptr, nullptr);
    if (client < 0) { if (errno == EINTR) continue; break; }
    Channel ch;
    ch.fd = client;
    std::string request;
    if (!ch.readFrame(request)) continue;
    if (request.empty()) continue; // reachability probes do not execute a module
    ch.writeFrame(serveOne(session, request));
  }
  ::close(server);
  ::unlink(path.c_str());
  ::close(lock);
  return 0;
}

#endif

/* ---------- 客户端 ---------- */

/// 尝试连上一个还活着的宿主。成功返回 true 并填好 `ch`。
bool connectHost(Channel &ch) {
#ifdef _WIN32
  const std::string name = hostListenAddress();
  if (!WaitNamedPipeA(name.c_str(), 5000)) return false;
  HANDLE h = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  ch.h = h;
  return true;
#else
  const std::string path = hostListenAddress();
  int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return false;
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (path.size() >= sizeof(addr.sun_path)) { ::close(fd); return false; }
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
#ifdef _WIN32
  std::string cmd = "\"" + exePath + "\" " + kJitHostCommand;

  STARTUPINFOEXA si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  // 宿主自己的 stdout 走 null:程序的输出是被抓回来的,不走继承的终端,
  // 否则 `run` 的输出会重复出现一次。
  SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
  if (nul == INVALID_HANDLE_VALUE) {
    err = "打开 NUL 失败:" + std::to_string(GetLastError());
    return false;
  }
  si.StartupInfo.hStdInput = nul;
  si.StartupInfo.hStdOutput = nul;
  si.StartupInfo.hStdError = nul;
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
  std::vector<unsigned char> attributes(bytes);
  si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
  if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes)) {
    err = "初始化宿主句柄列表失败:" + std::to_string(GetLastError());
    CloseHandle(nul);
    return false;
  }
  if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                 &nul, sizeof(nul), nullptr, nullptr)) {
    err = "设置宿主句柄列表失败:" + std::to_string(GetLastError());
    DeleteProcThreadAttributeList(si.lpAttributeList);
    CloseHandle(nul);
    return false;
  }

  PROCESS_INFORMATION pi{};
  std::vector<char> mutableCmd(cmd.begin(), cmd.end());
  mutableCmd.push_back('\0');
  BOOL ok = CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                           &si.StartupInfo, &pi);
  const DWORD spawnError = ok ? ERROR_SUCCESS : GetLastError();
  DeleteProcThreadAttributeList(si.lpAttributeList);
  CloseHandle(nul);
  if (!ok) {
    err = "起不了 JIT 宿主(" + exePath + "):错误码 " + std::to_string(spawnError);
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
bool waitForHost(int millis, Channel &ch) {
  for (int waited = 0; waited < millis; waited += 5) {
    if (connectHost(ch)) return true;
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

int runJitHost(const std::vector<std::string> &) { return hostLoop(); }

bool jitHostReachable() {
  Channel ch;
  return connectHost(ch);
}

JitRunResult runInHost(const std::string &exePathHint, llvm::Module &module) {
  JitRunResult result;

  Channel ch;
  if (!connectHost(ch)) {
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
    if (!waitForHost(10000, ch)) {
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
