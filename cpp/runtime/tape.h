#pragma once

// 录制重放（ROADMAP 6.7）的磁带：v1 的 JSON 读写与录制器。
//
// 设计见 specs/record-replay-design.md。这里的接口是**运行期内部**的 C++ 接口，
// 不进 ABI：语言层只看得见 `replay_fs(磁带)` / `replay_console(磁带)` 两个
// 构造器，磁带本身是测试夹具，不是可编程的值。
//
// 一条记录只描述「运行期原语看到了什么」：能力、操作名、实参、结果。它不带
// 源码位置——重放要的是同样的**输入**，不是同一个调用点。

#include <cstdint>
#include <string>
#include <vector>

/// 磁带里的一条调用（v1）。字段按 `result.status` 取用，未用的保持空。
struct TapeCall {
  std::string cap;                 ///< "Fs" / "Console"；未来可以有 "Net"
  std::string op;                  ///< fs_read / fs_write / … / read_line
  std::vector<std::string> args;   ///< 原语的 Text 实参，按实参顺序
  std::string status;              ///< "ok" / "error" / "eof"
  std::string text;                ///< Text 负载（可含 NUL）
  std::string bytes;               ///< Bytes 负载的十六进制
  std::vector<std::string> items;  ///< fs_list 的文件名，已按字节序
  int64_t value = 0;               ///< fs_exists 的 Bool（0 / 1）
  std::string error;               ///< NotFound / Denied / Invalid
};

/// 运行时（陷阱消息里）用的三个稳定码。它们是**夹具诊断**，不是编译期诊断：
/// 不进 `codes.h` 的码表（那张表驱动 `thesis explain` 与夹具覆盖检查），
/// 但和编译期诊断一样只增不改。
inline constexpr const char *kTapeMismatchCode = "T0670";
inline constexpr const char *kTapeMissingCode = "T0671";
inline constexpr const char *kTapeUnavailableCode = "T0672";

/// 读出并校验整份磁带；任何问题都直接陷阱（T0672），不返回半份数据。
std::vector<TapeCall> thesis_tape_load(const std::string &path);

/// 记录一次真实调用。`THESIS_RECORD` 未设置时什么都不做；设了就从空磁带
/// 开始（第一次调用时覆盖），每次调用后原子地重写整份文件。
void thesis_tape_record(const TapeCall &call);

/// 把一次调用渲染成 `fs_read("a.txt")` 的形状，供错误消息使用。
std::string thesis_tape_describe(const std::string &op,
                                 const std::vector<std::string> &args);

/// 十六进制编解码。解码失败返回 false（调用方按磁带不可用处理）。
std::string thesis_tape_hex_encode(const std::string &bytes);
bool thesis_tape_hex_decode(const std::string &hex, std::string &out);
