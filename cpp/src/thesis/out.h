// 终端输出出口。
//
// thesis 自己的每一段文字（诊断、帮助、codes 表）都是 UTF-8 字节。管道、文件、CI、
// VS Code 的终端都按 UTF-8 解释，所以**不改终端编码**：问题只在控制台那一头。
//
// cmd.exe 默认 `chcp 936`，PowerShell 5.1 也一样，它们会把程序写出的字节按 OEM 码页
// （936 = GBK）再译一遍。UTF-8 的「用法」是 E7 94 A8 E6 B3 95，按 GBK 读就成了「鐢ㄦ硶」。
//
// 正确做法是绕开码页，而不是跟着它改编码：stdout 连着真控制台时，用 WriteConsoleW
// 直接送 UTF-16。重定向和管道仍然写 UTF-8 字节——`cli_tests` 抓的就是那一份，
// 一个字节都没变。
//
// 这条路覆盖不到的只有一件事：Windows 自带的 `conhost` 显示不了 BMP 之外的字符
// （😀 之类）。那种字符在真控制台里显示成方框，原因在字体和 conhost 的实现，
// 不在写出去的字节。

#ifndef THESIS_OUT_H
#define THESIS_OUT_H

#include <ostream>
#include <string>
#include <string_view>

namespace thesis {

/// 整个程序唯一的 stdout 出口。
///
/// 运行时决定走哪条路：
///   - Windows 且 stdout 是真控制台（`_isatty` + `GetConsoleMode` 同时成立）：
///     UTF-8 解码成 UTF-16 后 `WriteConsoleW`，码页根本不参与；
///   - 其他情况（管道、文件、POSIX 终端）：UTF-8 字节原样写出去；
///   - Emscripten：接到 `emscripten_fwrite` 上，std::cout 和 C 的 stdout 共用缓冲。
class StdoutText {
 public:
  /// 在第一次写之前调用：换成对应的缓冲实现，并登记退出时的 flush。
  void attach(std::ostream &os);

  /// 已经 attach 过了？
  bool attached() const { return os_ != nullptr; }

  /// 追加一段 UTF-8。
  void write(std::string_view text);
  void write(const std::string &text) { write(std::string_view(text)); }
  void write(const char *text) { write(std::string_view(text)); }

  /// 换行。
  void newline() { write("\n"); }

  /// 立刻把缓冲区推出去。`run` 起子进程之前要调用，否则顺序会乱。
  void flush();

  /// 终端显示不了中文时，把非 ASCII 字符换成 `?`。
  ///
  /// 只给 `thesis explain` 的正文用：那是唯一一处「整段都是中文、又不是错误信息」的
  /// 输出，而控制台又不是宽字符出口。`?` 至少能表明这里有内容，还不会把稳定 ID 弄坏。
  std::string displayable(std::string_view utf8) const;

 private:
  std::ostream *os_ = nullptr;
};

/// 进程内唯一的出口。
StdoutText &stdoutText();

/// 当前终端能不能显示中文。
///
/// 控制台走宽字符出口，答案是「能」；管道和重定向归调用方自己的编码约定管，也算「能」。
bool terminalShowsUnicode();

}  // namespace thesis

#endif  // THESIS_OUT_H
