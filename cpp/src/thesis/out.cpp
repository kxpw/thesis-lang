#include "thesis/out.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#ifdef _WIN32
// LEAN_AND_MEAN 要在第一个 <windows.h> 之前。iostream 可能在它之前间接牵进
// <stdio.h>，那就解不出 GetConsoleMode / WriteConsoleW 这类宏了。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <io.h>
#else
#include <clocale>
#include <unistd.h>
#endif

namespace thesis {

namespace {

#ifdef _WIN32
/// stdout 是不是直接连着控制台。
///
/// 光看 `_isatty` 不够：Windows Terminal / VS Code 的伪控制台里它是真，可句柄其实是管道，
/// `WriteConsoleW` 会直接失败。`GetConsoleMode` 只认真控制台，两个都成立才算。
bool stdoutIsConsole() {
  DWORD mode = 0;
  return _isatty(_fileno(stdout)) != 0 &&
         GetConsoleMode(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stdout))), &mode) != 0;
}

HANDLE stdoutHandle() { return reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stdout))); }

/// 把一个码点解码成 UTF-16 追加进 `wide`；不合法就返回 false，由调用方决定怎么退。
bool decodeOne(const char *s, size_t n, size_t &i, std::u16string &wide) {
  const auto byte = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
  const unsigned char b = byte(i);
  uint32_t cp = 0;
  size_t need = 0;
  if (b < 0x80) {
    need = 1;
    cp = b;
  } else if ((b & 0xE0) == 0xC0) {
    need = 2;
    cp = b & 0x1F;
  } else if ((b & 0xF0) == 0xE0) {
    need = 3;
    cp = b & 0x0F;
  } else if ((b & 0xF8) == 0xF0) {
    need = 4;
    cp = b & 0x07;
  } else {
    return false;
  }
  if (i + need > n) return false;
  for (size_t k = 1; k < need; ++k) {
    const unsigned char cb = byte(i + k);
    if ((cb & 0xC0) != 0x80) return false;
    cp = (cp << 6) | (cb & 0x3F);
  }
  if (cp >= 0xD800 && cp <= 0xDFFF) return false;  // 意外出现的代理项
  if (cp > 0x10FFFF) return false;
  if (cp >= 0x10000) {
    cp -= 0x10000;
    wide.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
    wide.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
  } else {
    wide.push_back(static_cast<char16_t>(cp));
  }
  i += need;
  return true;
}

/// 控制台出口：UTF-8 解码成 UTF-16，整块 `WriteConsoleW` 写出去。
///
/// 解不出来的那一段原样 `WriteFile`。这里也会收到子进程的输出（`thesis run` 的
/// 示例程序直接写控制台），或者别的工具塞进来的非 UTF-8 字节——那些字节属于对方，
/// 不该在这被替成 U+FFFD，也不该被静默丢掉。
class ConsoleStdoutBuf : public std::streambuf {
 protected:
  // 和 std::filebuf 一样攒满一块再写：控制台看不出差别，但每次 WriteConsoleW
  // 都是一次系统调用，一次一块比一行一次便宜得多。
  static constexpr size_t kBufferSize = 8192;

  int flushBuffer() {
    if (used_ == 0) return 0;
    const bool ok = writeBytes(buffer_, used_);
    used_ = 0;
    return ok ? 0 : -1;
  }

  int_type overflow(int_type c) override {
    if (flushBuffer() != 0) return traits_type::eof();
    if (traits_type::eq_int_type(c, traits_type::eof())) return traits_type::not_eof(c);
    buffer_[used_++] = traits_type::to_char_type(c);
    return c;
  }

  std::streamsize xsputn(const char *s, std::streamsize n) override {
    if (flushBuffer() != 0) return 0;
    if (static_cast<size_t>(n) >= kBufferSize) {
      return writeBytes(s, static_cast<size_t>(n)) ? n : 0;
    }
    std::memcpy(buffer_ + used_, s, static_cast<size_t>(n));
    used_ += static_cast<size_t>(n);
    return n;
  }

  // flush / endl 走到这里：把缓冲区推出去。
  int sync() override { return flushBuffer(); }

 private:
  static_assert(sizeof(char16_t) == 2, "UTF-16 码元必须是 2 字节");

  static bool writeRaw(const char *s, size_t n) {
    DWORD written = 0;
    return WriteFile(stdoutHandle(), s, static_cast<DWORD>(n), &written, nullptr) != 0;
  }

  static bool writeWide(const std::u16string &text) {
    if (text.empty()) return true;
    DWORD written = 0;
    return WriteConsoleW(stdoutHandle(), text.data(), static_cast<DWORD>(text.size()), &written,
                         nullptr) != 0;
  }

  static bool writeBytes(const char *s, size_t n) {
    std::u16string wide;
    wide.reserve(n);
    size_t i = 0;
    while (i < n) {
      if (!decodeOne(s, n, i, wide)) break;
    }
    // 先写解得出来的部分，再写解不出来的尾巴——顺序必须和字节顺序一致，
    // 所以两半各写一次，而不是先攒着。
    if (!wide.empty() && !writeWide(wide)) return false;
    if (i < n) return writeRaw(s + i, n - i);
    return true;
  }

  char buffer_[kBufferSize] = {};
  size_t used_ = 0;
};
#endif

#ifdef __EMSCRIPTEN__
/// Emscripten 的 stdout 默认走 `write(1, ...)`，跳过了 std::cout 的用户层缓冲：
/// 两个缓冲区各持有半行输出，`flush()` 也管不到 libc 那边，顺序就会乱。
/// 接到 `emscripten_fwrite` 上，用户层和 C 层就都经过同一份缓冲了。
class EmscriptenStdoutBuf : public std::streambuf {
 protected:
  static constexpr size_t kBufferSize = 8192;

  int flushBuffer() {
    if (used_ == 0) return 0;
    const size_t n = emscripten_fwrite(buffer_, 1, used_, stdout);
    const bool complete = n == used_;
    used_ = 0;
    return complete ? 0 : -1;
  }

  int_type overflow(int_type c) override {
    if (flushBuffer() != 0) return traits_type::eof();
    if (traits_type::eq_int_type(c, traits_type::eof())) return traits_type::not_eof(c);
    buffer_[used_++] = traits_type::to_char_type(c);
    return c;
  }

  std::streamsize xsputn(const char *s, std::streamsize n) override {
    if (flushBuffer() != 0) return 0;
    if (static_cast<size_t>(n) >= kBufferSize) {
      const size_t written = emscripten_fwrite(s, 1, static_cast<size_t>(n), stdout);
      return written == static_cast<size_t>(n) ? n : static_cast<std::streamsize>(written);
    }
    std::memcpy(buffer_ + used_, s, static_cast<size_t>(n));
    used_ += static_cast<size_t>(n);
    return n;
  }

  int sync() override { return flushBuffer(); }

 private:
  char buffer_[kBufferSize] = {};
  size_t used_ = 0;
};
#endif

}  // namespace

/* ---------- StdoutText ---------- */

void StdoutText::attach(std::ostream &os) {
  os_ = &os;
#ifdef _WIN32
  if (stdoutIsConsole()) {
    // 故意不析构：exit() 期间标准流还会写，静态析构顺序靠不住。
    static ConsoleStdoutBuf *buf = new ConsoleStdoutBuf();
    os.rdbuf(buf);
  }
#endif
#ifdef __EMSCRIPTEN__
  static EmscriptenStdoutBuf *buf = new EmscriptenStdoutBuf();
  os.rdbuf(buf);
  // 网页那边 std::cout 和 C 的 printf 是两个出口，都得在退出前冲一次。
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#endif
  std::atexit([] {
    StdoutText &out = stdoutText();
    if (out.attached()) out.flush();
  });
}

void StdoutText::write(std::string_view text) {
  if (os_ != nullptr) os_->write(text.data(), static_cast<std::streamsize>(text.size()));
}

void StdoutText::flush() {
  if (os_ != nullptr) os_->flush();
  std::fflush(stdout);
}

std::string StdoutText::displayable(std::string_view utf8) const {
  if (terminalShowsUnicode()) return std::string(utf8);
  std::string out;
  out.reserve(utf8.size());
  for (size_t i = 0; i < utf8.size();) {
    const unsigned char b = static_cast<unsigned char>(utf8[i]);
    if (b < 0x80) {
      out.push_back(static_cast<char>(b));
      ++i;
      continue;
    }
    // 一个多字节序列整体换成一个 `?`：别的程序读到的仍然是合法的 ASCII。
    size_t need = (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 1;
    i += need;
    out.push_back('?');
  }
  return out;
}

StdoutText &stdoutText() {
  static StdoutText instance;
  return instance;
}

bool terminalShowsUnicode() {
#if defined(_WIN32)
  // 控制台走 WriteConsoleW，码页不参与，中文一定显示得出来；
  // 管道和重定向归调用方自己的编码约定管（那是 UTF-8），也不该在这降级。
  return true;
#else
  // POSIX 终端按 locale 解释，`LC_ALL=C` 下是真的只能显示 ASCII。
  if (isatty(fileno(stdout)) == 0) return true;
  const char *ctype = std::setlocale(LC_CTYPE, nullptr);
  if (ctype == nullptr) return false;
  std::string text(ctype);
  for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text.find("utf-8") != std::string::npos || text.find("utf8") != std::string::npos;
#endif
}

}  // namespace thesis
