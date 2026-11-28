#include "thesis/toolchain.h"
#include "thesis/debug_info.h"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "thesis/error.h"

namespace thesis {

std::string describeExitCode(int64_t code) {
  // Windows 的崩溃码是 0xC0000005 这类 32 位值,写成十六进制比十进制好搜。
  if (code >= 0x80000000LL)
    return std::to_string(code) + " / 0x" + [&] {
      char buf[16];
      std::snprintf(buf, sizeof(buf), "%08llX", static_cast<unsigned long long>(code));
      return std::string(buf);
    }();
  return std::to_string(code);
}

namespace {

const char *exeSuffix() {
#ifdef _WIN32
  return ".exe";
#else
  return "";
#endif
}

#ifdef _WIN32
/// MSVCRT 的命令行切分规则:参数里的反斜杠紧邻引号(含结尾)时要加倍。
/// 直接把带空格的路径原样拼进去,`C:\Users\some user\...` 会当场碎成两个参数。
std::string quoteArg(const std::string &s) {
  // 空参数必须显式写成 `""`：`CreateProcessA` 拼的是一条命令行，省略它会让
  // 后面的实参整体左移一位 —— 症状是「git 说 pathspec 是空串」这种和参数表
  // 完全对不上的报错。这里以前直接返回空串，4.2 的 `git checkout --detach <rev>`
  // 是第一个会传空实参的调用点。
  if (s.empty()) return "\"\"";
  if (s.find_first_of(" \t\"") == std::string::npos) return s;
  std::string out = "\"";
  size_t slashes = 0;
  for (char c : s) {
    if (c == '\\') {
      ++slashes;
      continue;
    }
    if (c == '"') {
      out.append(slashes * 2 + 1, '\\');
      out.push_back('"');
    } else {
      out.append(slashes, '\\');
      out.push_back(c);
    }
    slashes = 0;
  }
  out.append(slashes * 2, '\\');
  out.push_back('"');
  return out;
}
#endif

std::vector<std::string> pathDirs() {
  std::vector<std::string> dirs;
  const char *raw = std::getenv("PATH");
  if (raw == nullptr) return dirs;
  std::string path(raw);
#ifdef _WIN32
  const char sep = ';';
#else
  const char sep = ':';
#endif
  size_t pos = 0;
  while (pos <= path.size()) {
    size_t next = path.find(sep, pos);
    std::string piece =
        next == std::string::npos ? path.substr(pos) : path.substr(pos, next - pos);
    if (!piece.empty()) dirs.push_back(piece);
    if (next == std::string::npos) break;
    pos = next + 1;
  }
  return dirs;
}

std::vector<std::string> commonDirs() {
  std::vector<std::string> out;
#ifdef _WIN32
  out.push_back("C:\\Program Files\\LLVM\\bin");
  out.push_back("C:\\Program Files (x86)\\LLVM\\bin");
  if (const char *local = std::getenv("LOCALAPPDATA")) {
    out.push_back(std::string(local) + "\\Programs\\LLVM\\bin");
  }
#else
  out.push_back("/usr/bin");
  out.push_back("/usr/local/bin");
  out.push_back("/opt/homebrew/opt/llvm/bin");
  out.push_back("/usr/local/opt/llvm/bin");
#endif
  return out;
}

bool isRegularFile(const std::string &p) {
#ifdef _WIN32
  DWORD attr = GetFileAttributesA(p.c_str());
  return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
#else
  struct stat st;
  return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
#endif
}

std::string locate(const std::string &base) {
  const std::string name = base + exeSuffix();

  if (const char *dir = std::getenv("THESIS_LLVM_BIN")) {
    std::string p = std::string(dir) + "/" + name;
    if (isRegularFile(p)) return p;
  }
  for (const std::string &d : pathDirs()) {
    std::string p = d + "/" + name;
    if (isRegularFile(p)) return p;
  }
  for (const std::string &d : commonDirs()) {
    std::string p = d + "/" + name;
    if (isRegularFile(p)) return p;
  }
  return std::string();
}

std::string trimmed(const std::string &s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return std::string();
  size_t e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}

/// `library` 子句是「名字」还是「路径」。路径原样交给链接器，名字走 `-l`。
bool isLibraryPath(const std::string &lib) {
  if (lib.find('/') != std::string::npos || lib.find('\\') != std::string::npos) return true;
  const auto endsWith = [&](const char *suffix) {
    const size_t n = std::strlen(suffix);
    return lib.size() >= n && lib.compare(lib.size() - n, n, suffix) == 0;
  };
  return endsWith(".lib") || endsWith(".a") || endsWith(".so") || endsWith(".dylib") ||
         endsWith(".obj") || endsWith(".o");
}

}  // namespace

Toolchain Toolchain::find() {
  std::string clang = locate("clang");
  if (clang.empty()) {
    throw ThesisError(
        "找不到 clang。thesis 的后端需要 LLVM 工具链来链接可执行文件。\n"
        "\n"
        "安装方式（任选一种）：\n"
        "   Windows  scoop install llvm\n"
        "   macOS    brew install llvm\n"
        "   Ubuntu   sudo apt install llvm clang\n"
        "\n"
        "装完之后把 LLVM 的 bin 目录加进 PATH，或者设 THESIS_LLVM_BIN 指向它。");
  }
  Toolchain tc;
  tc.clang = clang;
  return tc;
}

void Toolchain::link(const std::string &objPath, const std::string &exePath,
                     const std::vector<std::string> &libraries, LinkMode mode) const {
  linkObjects({objPath}, exePath, libraries, mode);
}

void Toolchain::linkObjects(const std::vector<std::string> &objPaths, const std::string &exePath,
                            const std::vector<std::string> &libraries, LinkMode mode) const {
  std::vector<std::string> args = {"-o", exePath};
  for (const std::string &obj : objPaths) args.push_back(obj);
#ifdef _WIN32
  // 产物可复现（跨目录 / 跨 checkout 逐字节相同）：PE 头里有一个
  // `TimeDateStamp`，链接器默认填**当前时间**，于是同一份源码、同一个编译器，
  // 隔一秒重链就是另一个 exe。`/Brepro` 是链接器自带的「可复现构建」开关：
  // 把那个字段换成输出内容的哈希，同一份输入永远得到同一串字节。
  // 它只改这个头字段（不碰代码、不碰节布局），语义 / ABI 一个字节都不动。
  args.push_back("-Wl,/Brepro");
  // 陷阱需要栈预算；默认 1 MiB 的栈太紧，先把可执行文件的栈固定下来。
  args.push_back("-Wl,/STACK:16777216");
  // P0-4：COFF 的调试信息是 CodeView，链接器**默认会把它丢掉**（没有 `/DEBUG`
  // 就不写 PDB）。`/Brepro` 只改 PE 头的时间戳字段，与它不冲突；两者同时开启时
  // 可复现构建不再承诺（调试构建是给人用的，不是用来比哈希的）。
  if (debugInfoEnabled()) {
    std::string pdb = exePath;
    const size_t dot = pdb.find_last_of('.');
    const size_t slash = pdb.find_last_of("\\/");
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
      pdb = pdb.substr(0, dot);
    pdb += ".pdb";
    args.push_back("-Wl,/DEBUG");
    args.push_back("-Wl,/PDB:" + pdb);
  }
  // ROADMAP 6.2：`runtime/net.cpp` 用 Winsock2，产物要链接 `ws2_32`。
  // 它和 C 运行时一样是平台自带的，不算引入第三方依赖。
  args.push_back("-lws2_32");
  // 6.2 的 TLS 客户端走 SChannel：`secur32`（SSPI）与 `crypt32`（证书链）。
  // 和 `ws2_32` 一样是 Windows 自带系统库，不是第三方依赖；语言层不直接调用
  // 它们，只有 `runtime/http.cpp` 的 `https` 路径与 `runtime/tls.cpp` 需要。
  args.push_back("-lsecur32");
  args.push_back("-lcrypt32");
  // libsodium's OS entropy/guarded-memory provider is linked into the AOT archive.
  args.push_back("-ladvapi32");
  // The TLS provider's Windows entropy source uses the system CNG API.
  args.push_back("-lbcrypt");
#endif
#ifdef __APPLE__
  // Portable TLS may export macOS system trust anchors through these OS APIs.
  args.push_back("-framework");
  args.push_back("Security");
  args.push_back("-framework");
  args.push_back("CoreFoundation");
#endif
  if (mode == LinkMode::Static) {
#if defined(_WIN32)
    // MSVC 目标的静态 CRT：clang 驱动据此选 libcmt / libcpmt（而不是
    // vcruntime140.dll + ucrtbase.dll）。`-static` 在 MSVC 目标上只是建议，
    // 这个开关才是驱动认的写法。
    args.push_back("-fms-runtime-lib=static");
#elif defined(__APPLE__)
    // 系统只提供动态 libSystem：不假装能静默降级，直接告诉用户换平台分发。
    throw ThesisError("macOS 不提供静态 libSystem，无法生成不依赖系统动态库的产物")
        .withHint("要分发给别的机器，请在 Windows 或 Linux 上用 --static；"
                  "macOS 上请分发 --static 以外的普通产物，或随包附带运行库");
#else
    // GNU 目标：-static 让 clang 找 libc.a / libstdc++.a / libgcc_eh.a。
    args.push_back("-static");
#endif
  }
  // 4.1 调 C 库：`extern fn` 的 `library` 子句汇总成链接输入。
  // 名字（`z`、`msvcrt`）走 `-l名字`；本身就是路径的（含分隔符或 `.lib` / `.a`
  // 后缀）原样交给链接器 —— 测试要链接一个刚编出来的自建库时走这一条。
  for (const std::string &lib : libraries) {
    if (isLibraryPath(lib)) {
      args.push_back(lib);
    } else {
      args.push_back("-l" + lib);
    }
  }
#ifdef THESIS_COLLECTIONS_RUNTIME
  args.push_back(THESIS_COLLECTIONS_RUNTIME);
#if defined(__APPLE__)
  args.push_back("-lc++");
#elif !defined(_WIN32)
  args.push_back("-lstdc++");
  // POSIX 的 libm：`runtime/float.cpp` 用 `fegetround`（`float_format.h` 判断
  // 舍入模式）。glibc 2.34+ 把 pthread 并进 libc，但 libm 仍是独立 DSO，
  // 单趟 ld 只有把它排在静态库**之后**才解得开符号。
  args.push_back("-lm");
#endif
#endif
  ProcResult r = captureProcess(clang, args);
  if (r.code != 0) {
    // 4.1：库里找不到时给一条带码的诊断，而不是把链接器的英文原样甩给读者。
    // 判据是「链接器的报错里点名了某个库」——没点名就是别的问题（未定义符号之类），
    // 那时沿用原来那条通用的「链接失败」。
    if (!libraries.empty()) {
      const std::string err = trimmed(r.stderrText);
      std::string named;
      for (const std::string &lib : libraries) {
        if (err.find(lib) != std::string::npos) {
          if (!named.empty()) named += "、";
          named += lib;
        }
      }
      if (!named.empty()) {
        throw ThesisError("链接失败：找不到库 " + named + "\n" + err)
            .withCode(DiagCode::ForeignLibraryNotFound)
            .withHint("确认 extern fn 的 library 子句拼写；库不在标准搜索路径时，"
                      "把它所在目录加进链接搜索路径");
      }
    }
    throw ThesisError("链接失败:\n" + trimmed(r.stderrText));
  }
}

long currentProcessId() {
#ifdef _WIN32
  return static_cast<long>(GetCurrentProcessId());
#else
  return static_cast<long>(::getpid());
#endif
}

/* ---------- 子进程 ---------- */

#ifdef _WIN32

namespace {

/// 非阻塞地把句柄里已有的字节取走。
/// 返回 false 表示写端已关闭且缓冲区空了(读到了 EOF)。
bool drain(HANDLE h, std::string &sink, bool &gotData) {
  gotData = false;
  for (;;) {
    DWORD available = 0;
    if (!PeekNamedPipe(h, nullptr, 0, nullptr, &available, nullptr)) {
      // 不是管道(比如子进程根本没用它),或者已经断了
      return false;
    }
    if (available == 0) return true;  // 还没 EOF,只是暂时没数据
    std::string buf(available, '\0');
    DWORD read = 0;
    if (!ReadFile(h, buf.data(), available, &read, nullptr) || read == 0) {
      return read != 0;
    }
    buf.resize(read);
    sink += buf;
    gotData = true;
  }
}

}  // namespace

ProcResult captureProcess(const std::string &exe, const std::vector<std::string> &args) {
  ProcResult result;
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE outR = nullptr, outW = nullptr, errR = nullptr, errW = nullptr;
  // 分开判:短路 `||` 会让第一对管道在第二对失败时漏掉,而它们带着
  // bInheritHandle = TRUE,会被后续每个子进程继续继承 —— 泄漏会放大。
  if (!CreatePipe(&outR, &outW, &sa, 0)) return result;
  if (!CreatePipe(&errR, &errW, &sa, 0)) {
    CloseHandle(outR);
    CloseHandle(outW);
    return result;
  }
  SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);

  std::string cmd = quoteArg(exe);
  for (const std::string &a : args) cmd += " " + quoteArg(a);

  STARTUPINFOA si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = outW;
  si.hStdError = errW;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

  PROCESS_INFORMATION pi{};
  std::vector<char> mutableCmd(cmd.begin(), cmd.end());
  mutableCmd.push_back('\0');

  BOOL ok = CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, 0, nullptr,
                           nullptr, &si, &pi);
  CloseHandle(outW);
  CloseHandle(errW);
  if (!ok) {
    CloseHandle(outR);
    CloseHandle(errR);
    result.code = -1;
    return result;
  }

  // 两条管道轮流排空:先读空 stdout 再等 EOF 的话,子进程可能正卡在写满的
  // stderr 上,而我们已经卡在读 stdout 上。
  bool outAlive = true, errAlive = true;
  while (outAlive || errAlive) {
    bool gotOut = false, gotErr = false;
    if (outAlive) outAlive = drain(outR, result.stdoutText, gotOut);
    if (errAlive) errAlive = drain(errR, result.stderrText, gotErr);
    if (!outAlive && !errAlive) break;
    if (!gotOut && !gotErr) Sleep(1);
  }

  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  // 不过 int:DWORD 是 32 位无符号,崩溃码 0xC0000005 在本进程里必须原样保留。
  result.code = static_cast<int64_t>(code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  CloseHandle(outR);
  CloseHandle(errR);
  return result;
}

int64_t inheritProcess(const std::string &exe, const std::vector<std::string> &args) {
  std::string cmd = quoteArg(exe);
  for (const std::string &a : args) cmd += " " + quoteArg(a);
  std::vector<char> mutableCmd(cmd.begin(), cmd.end());
  mutableCmd.push_back('\0');

  STARTUPINFOA si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  // 不设 STARTF_USESTDHANDLES:子进程直接继承我们的三个标准句柄,
  // 输出到终端的顺序、缓冲行为和原生程序一致。
  if (!CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                      &si, &pi)) {
    return 1;
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return static_cast<int64_t>(code);
}

#else  // POSIX

ProcResult captureProcess(const std::string &exe, const std::vector<std::string> &args) {
  ProcResult result;
  int outFd[2], errFd[2];
  // 同 Windows:分开判,第一对管道在第二对失败时不会漏。
  if (pipe(outFd) != 0) return result;
  if (pipe(errFd) != 0) {
    close(outFd[0]);
    close(outFd[1]);
    return result;
  }

  std::vector<char *> argv;
  argv.push_back(const_cast<char *>(exe.c_str()));
  for (const std::string &a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);

  pid_t pid = fork();
  if (pid < 0) {
    close(outFd[0]);
    close(outFd[1]);
    close(errFd[0]);
    close(errFd[1]);
    return result;
  }
  if (pid == 0) {
    dup2(outFd[1], STDOUT_FILENO);
    dup2(errFd[1], STDERR_FILENO);
    // 四个描述符全关掉:留着父侧写端会让父进程的 read 晚一个 EOF。
    close(outFd[0]);
    close(outFd[1]);
    close(errFd[0]);
    close(errFd[1]);
    execvp(exe.c_str(), argv.data());
    _exit(127);
  }
  close(outFd[1]);
  close(errFd[1]);

  struct pollfd fds[2];
  fds[0] = {outFd[0], POLLIN, 0};
  fds[1] = {errFd[0], POLLIN, 0};
  int open = 2;
  while (open > 0) {
    // 被信号中断就重试;真出错才退出循环。
    if (poll(fds, 2, -1) < 0) {
      if (errno == EINTR) continue;
      break;
    }
    for (int i = 0; i < 2; ++i) {
      if (fds[i].revents == 0) continue;
      char buf[4096];
      ssize_t n = read(fds[i].fd, buf, sizeof(buf));
      if (n <= 0) {
        fds[i].fd = -1;
        --open;
      } else {
        (i == 0 ? result.stdoutText : result.stderrText).append(buf, static_cast<size_t>(n));
      }
      fds[i].revents = 0;
    }
  }
  close(outFd[0]);
  close(errFd[0]);

  int status = 0;
  waitpid(pid, &status, 0);
  result.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  return result;
}

int64_t inheritProcess(const std::string &exe, const std::vector<std::string> &args) {
  std::vector<char *> argv;
  argv.push_back(const_cast<char *>(exe.c_str()));
  for (const std::string &a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);

  pid_t pid = fork();
  if (pid < 0) return 1;
  if (pid == 0) {
    execvp(exe.c_str(), argv.data());
    _exit(127);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

#endif

}  // namespace thesis
