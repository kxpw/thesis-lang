// 子进程（ROADMAP 4.5）的运行期一侧：假 Process 存储 + 真的 `_popen` / `popen`。
//
// 设计见 specs/stdlib2-design.md §2。三件值得在这里说清的事：
//
// 1. **为什么是内建而不是语言层的 `extern fn`**：`_popen` 的签名里有两个
//    4.1 的跨界白名单表达不了的东西——返回的 `FILE *` 和 `fread` 的可变缓冲区
//    （ffi-design §2 白名单只有 Int / Float / Bool / Bytes / Text）。所以这里
//    直接调 C 运行时，和 `fs_read` 调 `std::fopen` 是同一条路。
// 2. **stdout 与 stderr 怎么分开**：`_popen` 只给一个流，所以命令写成
//    「命令 + 两条重定向」，各自落到一个临时文件，跑完读回来删掉。
//    Windows 上 `_popen` 走 `cmd.exe /c`、POSIX 上走 `sh -c`，两者的
//    `1>文件 2>文件` 语法与「退出码由 shell 透传」的行为恰好一致。
// 3. **假 Process 里没有这条命令 = Denied**。这是例子确定性的来源：
//    example 全部走假路径，一个真进程都不起。

#include "process.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

// text.cpp 里的构造函数（没有单独的 text.h，和 capability.cpp 一样按 ABI 声明）。
extern "C" const char *thesis_text_data(const void *text) noexcept;
extern "C" int64_t thesis_text_byte_length(const void *text) noexcept;
extern "C" void *thesis_text_from_utf8(const char *bytes, int64_t length) noexcept;

namespace {

/// 假 `Process` 的宿主存储：命令行 → 预置的结果。
///
/// 用宿主表而不是 thesis 的集合，理由和 `FakeFs` 一样（capability-design §4）：
/// 假能力只是 example 的**输入**，内容读不回来。键是完整命令行——7.6 的命令
/// 一行就是一行，不需要模式匹配。
struct FakeProcess {
  struct Entry {
    int64_t code = 0;
    std::string out;
    std::string err;
  };
  std::map<std::string, Entry> results;
};

std::string borrowedText(const void *text) {
  if (text == nullptr) return {};
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

/// 这段字节是不是合法的 UTF-8。和 `capability.cpp` 里那份同源：
/// `Text` 的契约是合法 UTF-8，而子进程的输出是外部世界给的字节，
/// 必须在这里挡住，否则 `text_len` 之类的内建会在非法序列上给出错误的长度。
bool isValidUtf8(const char *data, int64_t length) noexcept {
  int64_t i = 0;
  while (i < length) {
    const unsigned char c = static_cast<unsigned char>(data[i]);
    int extra = 0;
    if (c < 0x80) {
      extra = 0;
    } else if ((c & 0xE0) == 0xC0) {
      extra = 1;
      if (c < 0xC2) return false;  // 过长编码
    } else if ((c & 0xF0) == 0xE0) {
      extra = 2;
    } else if ((c & 0xF8) == 0xF0) {
      extra = 3;
      if (c > 0xF4) return false;
    } else {
      return false;
    }
    if (i + extra >= length) return false;
    for (int k = 1; k <= extra; ++k) {
      const unsigned char t = static_cast<unsigned char>(data[i + k]);
      if ((t & 0xC0) != 0x80) return false;
    }
    i += extra + 1;
  }
  return true;
}

/// 读整个文件。不存在或读不了都返回**空内容**：命令没跑起来时重定向文件是空的，
/// 「空输出」和「读不到」在这里没有区别，也不该让调用方去分。
std::string readAll(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  std::string bytes;
  char buffer[8192];
  while (in.read(buffer, sizeof(buffer)) || in.gcount() > 0) {
    bytes.append(buffer, static_cast<size_t>(in.gcount()));
    if (!in) break;
  }
  return bytes;
}

std::filesystem::path tempStem() {
  std::error_code ec;
  std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
  if (ec) return {};
  // 同一台机器上可能有几个 thesis 进程同时在跑（ctest 就是并行的），
  // 所以文件名带 pid；同一进程内再加一个自增计数。
  static unsigned long long counter = 0;
  const unsigned long long id = counter++;
#ifdef _WIN32
  const long pid = static_cast<long>(_getpid());
#else
  const long pid = static_cast<long>(getpid());
#endif
  return dir / ("thesis-proc-" + std::to_string(pid) + "-" + std::to_string(id));
}

#ifdef _WIN32
/// UTF-8 → UTF-16。`_wpopen` 要一条宽命令行：本机临时目录里出现中文用户名是常事，
/// 用窄版本的 `_popen` 会让 cmd.exe 按控制台代码页解释那些字节。
std::wstring toWide(const std::string &text) {
  if (text.empty()) return {};
  const int need = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                       static_cast<int>(text.size()), nullptr, 0);
  if (need <= 0) return {};
  std::wstring wide(static_cast<size_t>(need), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), need);
  return wide;
}
#endif

/// 真的跑一条命令。成功返回退出码并填 `out` / `err`，失败返回 false。
bool runReal(const std::string &command, int64_t &code, std::string &out, std::string &err) {
  const std::filesystem::path stem = tempStem();
  if (stem.empty()) return false;
  const std::filesystem::path outPath = stem.string() + ".out";
  const std::filesystem::path errPath = stem.string() + ".err";
  // 先把两个文件建出来：建不出来（临时目录不可写）就没必要起 shell —— 那样
  // 重定向会失败、命令的输出会全部落回管道，退出码也就不是被调用程序的。
  {
    std::ofstream touch(outPath, std::ios::binary);
    if (!touch) return false;
    touch << "";
  }
  {
    std::ofstream touch(errPath, std::ios::binary);
    if (!touch) return false;
    touch << "";
  }

  std::string piped;
  int64_t status = -1;
  bool spawned = false;
#ifdef _WIN32
  const std::wstring line = toWide(command) + L" 1>\"" + outPath.wstring() + L"\" 2>\"" +
                            errPath.wstring() + L"\"";
  std::FILE *pipe = _wpopen(line.c_str(), L"rb");
#else
  const std::string line = command + " 1>\"" + outPath.string() + "\" 2>\"" + errPath.string() +
                           "\"";
  std::FILE *pipe = popen(line.c_str(), "r");
#endif
  if (pipe != nullptr) {
    spawned = true;
    // 输出已经重定向到文件，管道里正常情况下是空的；仍然读干净，
    // 免得命令自己关掉重定向之后写满管道把子进程卡住。
    char buffer[4096];
    for (;;) {
      const size_t read = std::fread(buffer, 1, sizeof(buffer), pipe);
      if (read > 0) piped.append(buffer, read);
      if (read < sizeof(buffer)) break;
    }
#ifdef _WIN32
    status = static_cast<int64_t>(_pclose(pipe));
#else
    const int raw = pclose(pipe);
    if (WIFEXITED(raw))
      status = static_cast<int64_t>(WEXITSTATUS(raw));
    else if (WIFSIGNALED(raw))
      status = static_cast<int64_t>(128 + WTERMSIG(raw));  // shell 的惯例
    else
      status = -1;
#endif
  }

  out = readAll(outPath);
  err = readAll(errPath);
  out += piped;  // 重定向没盖住的那部分（shell 语义下可能发生），别丢掉
  std::error_code ec;
  std::filesystem::remove(outPath, ec);
  std::filesystem::remove(errPath, ec);
  if (!spawned) return false;
  code = status;
  return true;
}

}  // namespace

extern "C" {

void *thesis_fake_process_new() noexcept { return new FakeProcess(); }

void *thesis_fake_process_put(void *proc, const void *command, int64_t code, const void *out,
                              const void *err) noexcept {
  if (proc == nullptr) return nullptr;
  auto *fake = static_cast<FakeProcess *>(proc);
  FakeProcess::Entry entry;
  entry.code = code;
  entry.out = borrowedText(out);
  entry.err = borrowedText(err);
  fake->results[borrowedText(command)] = std::move(entry);
  return proc;
}

int64_t thesis_process_run_raw(void *proc, const void *command, int64_t *code, void **out,
                               void **err, int64_t *reason) noexcept {
  if (reason != nullptr) *reason = -1;
  const std::string line = borrowedText(command);
  if (proc != nullptr) {
    const auto *fake = static_cast<FakeProcess *>(proc);
    const auto found = fake->results.find(line);
    if (found == fake->results.end()) {
      // 空假 Process 的默认答案：拒绝执行。原因码必须**显式写**，
      // 初值 -1 是「成功」的意思（和 capability.h 的约定一致）。
      if (reason != nullptr) *reason = 0;  // Denied
      return 0;
    }
    if (code != nullptr) *code = found->second.code;
    if (out != nullptr)
      *out = thesis_text_from_utf8(found->second.out.data(),
                                   static_cast<int64_t>(found->second.out.size()));
    if (err != nullptr)
      *err = thesis_text_from_utf8(found->second.err.data(),
                                   static_cast<int64_t>(found->second.err.size()));
    return 1;
  }

  std::string realOut;
  std::string realErr;
  int64_t realCode = -1;
  if (!runReal(line, realCode, realOut, realErr)) {
    if (reason != nullptr) *reason = 1;  // SpawnFailed
    return 0;
  }
  if (!isValidUtf8(realOut.data(), static_cast<int64_t>(realOut.size())) ||
      !isValidUtf8(realErr.data(), static_cast<int64_t>(realErr.size()))) {
    if (reason != nullptr) *reason = 2;  // InvalidOutput
    return 0;
  }
  if (code != nullptr) *code = realCode;
  if (out != nullptr)
    *out = thesis_text_from_utf8(realOut.data(), static_cast<int64_t>(realOut.size()));
  if (err != nullptr)
    *err = thesis_text_from_utf8(realErr.data(), static_cast<int64_t>(realErr.size()));
  return 1;
}
}
