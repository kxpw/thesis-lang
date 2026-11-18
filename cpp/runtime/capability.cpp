// 能力参数（ROADMAP 2.1）的运行期一侧：假能力存储、真实文件读取、按行切分。
//
// 设计见 specs/capability-design.md §4：能力在 ABI 上是一个机器字，
// `null` = 真的 OS 能力，非 null = 假能力句柄。真假之分全在调用点解决，
// 所以这里只提供「一个机器字进、结果出」的原语，不做任何分派决策。
//
// 假 `Fs` 存的是本进程内的一张表。它**不是** thesis 的 `Map<Text, Text>`：
// 假能力只能作 example 的输入、读不出内容（design §5），所以用宿主表最省。
// 键值都用 `std::string`，与 `Text` 的「带长度、可含 NUL」语义一致。

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <algorithm>
#include <atomic>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "bytes.h"
#include "capability.h"
#include "memory.h"
#include "tape.h"
#include "trap.h"
#include "value_type.h"

#ifdef _WIN32
// windows.h 放最后：它会定义 max/min 之类的宏，先包含别人的头更省事。
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

// text.cpp 里的构造函数（没有单独的 text.h，这里按 ABI 声明）。
extern "C" const char *thesis_text_data(const void *text) noexcept;
extern "C" int64_t thesis_text_byte_length(const void *text) noexcept;
extern "C" void *thesis_text_from_utf8(const char *bytes, int64_t length) noexcept;

namespace {

// 能力句柄的第一个机器字：魔数 + 种类。真假编码仍然是「null = 真 OS 能力、
// 非 null = 宿主对象」，这里只是让**假**和**重放**共用同一个非 null 通道时
// 能安全地分开——两种句柄的析构与行为完全不同，靠类型系统区分不了
// （两者在 ABI 上都是 `Fs` / `Console` 的一个机器字）。
//
// 老实现把 `FakeFs *` 直接当句柄；这个头部加在结构体最前面，所有句柄都只由
// 运行期构造，所以外部看不见布局，也不需要兼容层。
constexpr uint32_t kHandleMagic = 0x54485343u;  // "THSC"
enum HandleKind : uint32_t {
  kFakeFs = 1,
  kReplayFs = 2,
  kFakeConsole = 3,
  kReplayConsole = 4,
};

struct HandleHeader {
  uint32_t magic;
  uint32_t kind;
};

/// 假 `Fs` 的宿主存储：路径 → 内容。`std::string` 可以含 NUL，和 `Text` 一样。
struct FakeFs {
  HandleHeader header;
  std::map<std::string, std::string> files;
};

uint32_t handleKind(const void *handle) {
  if (handle == nullptr) return 0;
  // 假能力里的无状态哨兵是整数 1（`fake_foreign` 之类），它们不会走到这里；
  // 加一道地址下限只是防止误用时去读 0x1。
  if (reinterpret_cast<uintptr_t>(handle) < 0x1000) return 0;
  const auto *header = static_cast<const HandleHeader *>(handle);
  return header->magic == kHandleMagic ? header->kind : 0;
}

std::string borrowedText(const void *text) {
  if (text == nullptr) return {};
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

/// 重放句柄：磁带 + 这条能力的游标。每条能力各自消费自己的条目，
/// 别的 `cap` 的条目在前进时跳过（同一份磁带可以交错记录多种能力）。
struct Replay {
  HandleHeader header;
  std::string cap;   // "Fs" / "Console"
  std::string path;  // 错误消息里原样引用的磁带路径
  std::vector<TapeCall> calls;
  size_t cursor = 0;  // 下一条**本 cap** 条目的位置
  size_t used = 0;    // 本 cap 已经消费了几条
};

void *textFromBytes(const std::string &bytes) {
  return thesis_text_from_utf8(bytes.data(), static_cast<int64_t>(bytes.size()));
}

/// 按 `fs_list` / `text_lines` 的形状造一个 `List<Text>`，引用计数逐个抬高。
void *textListFrom(const std::vector<std::string> &items, uint32_t heap_type) {
  void *list = thesis_list_alloc(heap_type, static_cast<int64_t>(items.size()),
                                 static_cast<int64_t>(sizeof(void *)));
  auto *payload = static_cast<ThesisListPayload *>(list);
  auto **slots = reinterpret_cast<void **>(reinterpret_cast<char *>(list) +
                                           sizeof(ThesisListPayload));
  for (size_t i = 0; i < items.size(); ++i) {
    slots[i] = textFromBytes(items[i]);
    payload->count = static_cast<int64_t>(i + 1);
  }
  return list;
}

int64_t errorCodeOfVariant(const std::string &variant) {
  if (variant == "NotFound") return 0;
  if (variant == "Denied") return 1;
  return 2;  // Invalid / Other
}

const char *variantOfErrorCode(int64_t code) {
  if (code == 0) return "NotFound";
  if (code == 1) return "Denied";
  return "Invalid";
}

[[noreturn]] void replayTrap(const std::string &reason) {
  thesis_trap(reason.c_str(), nullptr, 0, nullptr);
}

/// 取下一条属于这个重放句柄的记录。错序/缺项都是**夹具错了**，走陷阱，
/// 不折进 `IoError`——否则程序用 `otherwise` 一吞，磁带的契约就静默降级了。
const TapeCall &nextTapeCall(Replay *replay, const std::string &op,
                             const std::vector<std::string> &args) {
  while (replay->cursor < replay->calls.size() &&
         replay->calls[replay->cursor].cap != replay->cap)
    ++replay->cursor;
  const std::string occurrence = std::to_string(replay->used + 1);
  if (replay->cursor >= replay->calls.size())
    replayTrap(std::string("磁带缺项（") + kTapeMissingCode + "）：第 " + occurrence +
               " 次调用 " + thesis_tape_describe(op, args) + " 在磁带 " + replay->path +
               " 里没有对应条目；改法：重录一份更长的磁带，或删掉多出来的调用");
  const TapeCall &call = replay->calls[replay->cursor];
  bool same = call.op == op && call.args.size() == args.size();
  for (size_t i = 0; same && i < args.size(); ++i) same = call.args[i] == args[i];
  if (!same)
    replayTrap(std::string("磁带重放失配（") + kTapeMismatchCode + "）：第 " + occurrence +
               " 次调用期望 " + thesis_tape_describe(call.op, call.args) + "，实际 " +
               thesis_tape_describe(op, args) + "；磁带 " + replay->path +
               "；改法：按记录的顺序/参数改调用，或重新录制");
  ++replay->cursor;
  ++replay->used;
  return call;
}

const TapeCall &replayCall(Replay *replay, const char *op,
                           std::initializer_list<std::string> args) {
  return nextTapeCall(replay, op, std::vector<std::string>(args));
}

void *replayFsRead(Replay *replay, const void *path, int64_t *errorCode, bool bytesMode) {
  const TapeCall &call = replayCall(replay, bytesMode ? "fs_read_bytes" : "fs_read",
                                    {borrowedText(path)});
  if (call.status == "error") {
    if (errorCode != nullptr) *errorCode = errorCodeOfVariant(call.error);
    return nullptr;
  }
  if (errorCode != nullptr) *errorCode = -1;
  if (bytesMode) {
    std::string raw;
    thesis_tape_hex_decode(call.bytes, raw);
    return thesis_bytes_from_raw(raw.data(), static_cast<int64_t>(raw.size()));
  }
  return textFromBytes(call.text);
}

int64_t replayFsWrite(Replay *replay, const void *path, const void *text, bool append) {
  const TapeCall &call = replayCall(replay, append ? "fs_append" : "fs_write",
                                    {borrowedText(path), borrowedText(text)});
  return call.status == "ok" ? -1 : errorCodeOfVariant(call.error);
}

void *replayFsList(Replay *replay, const void *dir, int64_t *errorCode,
                   uint32_t heap_type) {
  const TapeCall &call = replayCall(replay, "fs_list", {borrowedText(dir)});
  if (call.status == "error") {
    if (errorCode != nullptr) *errorCode = errorCodeOfVariant(call.error);
    return nullptr;
  }
  if (errorCode != nullptr) *errorCode = -1;
  return textListFrom(call.items, heap_type);
}

int64_t replayFsExists(Replay *replay, const void *path) {
  const TapeCall &call = replayCall(replay, "fs_exists", {borrowedText(path)});
  return call.value;
}

void *replayConsoleReadLine(Replay *replay) {
  const TapeCall &call = replayCall(replay, "read_line", {});
  if (call.status == "eof") return nullptr;
  return textFromBytes(call.text);
}

/// 这段字节是不是合法的 UTF-8。
///
/// `fs_read` 的契约（ROADMAP-DETAIL §2.3 的规则）：遇到不是合法 UTF-8 的内容
/// 返回 `Invalid`，要读任意字节用 `fs_read_bytes`。不校验就等于把「这个文件
/// 是不是文本」这个判断静默地交给下游 —— 而下游拿到的是一个冒充 `Text` 的
/// 非法字节序，`text_len`/`text_slice` 会按码点去切它，切出什么只有天知道。
///
/// 规则和 `text.cpp` 的 `cpWidth` 一致：拒绝过度长的编码、代理对和 > U+10FFFF。
bool isValidUtf8(const char *data, int64_t length) noexcept {
  int64_t i = 0;
  while (i < length) {
    const auto b = static_cast<unsigned char>(data[i]);
    if (b < 0x80) {
      ++i;
      continue;
    }
    int extra = 0;
    unsigned int cp = 0;
    if ((b & 0xe0) == 0xc0) {
      extra = 1;
      cp = b & 0x1fu;
    } else if ((b & 0xf0) == 0xe0) {
      extra = 2;
      cp = b & 0x0fu;
    } else if ((b & 0xf8) == 0xf0) {
      extra = 3;
      cp = b & 0x07u;
    } else {
      return false;  // 孤立的后继字节、或 0xf8 以上的开头
    }
    if (i + extra >= length) return false;  // 截断的多字节序列
    for (int k = 1; k <= extra; ++k) {
      const auto c = static_cast<unsigned char>(data[i + k]);
      if ((c & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (c & 0x3fu);
    }
    // 过度长编码（同一个码点有更短的写法）、代理对、超出 U+10FFFF。
    if (extra == 1 && cp < 0x80) return false;
    if (extra == 2 && cp < 0x800) return false;
    if (extra == 3 && cp < 0x10000) return false;
    if (cp >= 0xd800 && cp <= 0xdfff) return false;
    if (cp > 0x10ffff) return false;
    i += extra + 1;
  }
  return true;
}


/// 命令行参数的一字节源 → UTF-8 字节。
///
/// Windows 的 CRT 按进程 ANSI 代码页切分并交付 `argv`，而 thesis 的 `Text` 是
/// UTF-8：直接照抄会在非 ASCII 路径上产生非法 UTF-8。所以走
/// ANSI → UTF-16 → UTF-8 两跳。转换失败时退回原始字节，宁可留下乱码也不丢参数。
/// 更忠实的做法是 `GetCommandLineW` + `CommandLineToArgvW`（它拿的是真实的
/// Unicode 命令行，不经代码页有损转换），但那是 ROADMAP 2.7 平台包的候选，
/// 这里先不引入第二种切分规则。
std::string argumentBytes(const char *argument) {
  if (argument == nullptr) return {};
  const auto length = static_cast<int>(std::strlen(argument));
  if (length == 0) return {};
#ifdef _WIN32
  const int wide_length =
      MultiByteToWideChar(CP_ACP, 0, argument, length, nullptr, 0);
  if (wide_length <= 0) return std::string(argument, static_cast<size_t>(length));
  std::wstring wide(static_cast<size_t>(wide_length), L'\0');
  if (MultiByteToWideChar(CP_ACP, 0, argument, length, wide.data(), wide_length) <= 0)
    return std::string(argument, static_cast<size_t>(length));
  const int utf8_length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wide_length,
                                              nullptr, 0, nullptr, nullptr);
  if (utf8_length <= 0) return std::string(argument, static_cast<size_t>(length));
  std::string bytes(static_cast<size_t>(utf8_length), '\0');
  if (WideCharToMultiByte(CP_UTF8, 0, wide.data(), wide_length, bytes.data(),
                          utf8_length, nullptr, nullptr) <= 0)
    return std::string(argument, static_cast<size_t>(length));
  return bytes;
#else
  // 其它平台按 POSIX 约定：`argv` 的字节已经是调用方给的语言环境编码，
  // 而 thesis 只认 UTF-8，所以原样当作 UTF-8 使用。
  return std::string(argument, static_cast<size_t>(length));
#endif
}

}  // namespace

extern "C" {

/// `fake_fs()`：造一个空的假文件系统。返回的指针非 null —— 这就是「假」的标记。
void *thesis_fake_fs_new() noexcept {
  return new FakeFs{{kHandleMagic, kFakeFs}, {}};
}

/// `replay_fs(磁带)`：把磁带读进内存并校验，返回一个重放 `Fs`。
///
/// 构造时就失败（读不了 / 格式不对）→ T0672；之后每次调用按记录顺序取答案。
/// 这是**输入**侧的能力：它碰文件，所以语言层把它当 I/O 内建（要 `Fs` 形参），
/// 和 `fs_read` 同一条规则。
void *thesis_replay_fs_new(const void *path) noexcept {
  const std::string name = borrowedText(path);
  auto *replay = new Replay{{kHandleMagic, kReplayFs}, "Fs", name, thesis_tape_load(name)};
  return replay;
}

/// `replay_console(磁带)`：只重放 `read_line` 的输入，输出不经过磁带。
void *thesis_replay_console_new(const void *path) noexcept {
  const std::string name = borrowedText(path);
  auto *replay = new Replay{{kHandleMagic, kReplayConsole}, "Console", name,
                            thesis_tape_load(name)};
  return replay;
}

/// `fake_fs_file(fs, path, content)`：往假文件系统里放一个文件，返回同一个句柄。
/// 返回 `void *` 是为了让发射器把它当成一次普通的自更新（能力值不变，内容变了）。
void *thesis_fake_fs_put(void *fs, const void *path, const void *content) noexcept {
  if (fs == nullptr || handleKind(fs) != kFakeFs) return fs;
  static_cast<FakeFs *>(fs)->files[borrowedText(path)] = borrowedText(content);
  return fs;
}

/// `fs_read(fs, path)` 的原语。`fs == null` 走真实文件系统，否则查假表。
///
/// 返回**持有一份引用**的 `Text`（成功）或 `null`（失败）；失败原因写进
/// `*errorCode`：0 = NotFound，1 = Denied，2 = Invalid。发射器把它翻成
/// `Ok(text)` / `Err(IoError.变体(path))` —— 布局归发射器管，这里不碰。
///
/// 为什么按 `errno` 分开：`NotFound` 和 `Denied` 是调用方要分开处理的两件事
/// （前者是「路径写错了」，后者是「没权限」），一律报成 `Denied` 会让
/// `AppError.Io(IoError.NotFound(...))` 这个标准形状永远出不来。
void *thesis_fs_read_raw(void *fs, const void *path, int64_t *errorCode) noexcept {
  // -1 = 成功。**不能**用 0 起手：0 是合法的 `NotFound`，用 0 起手会让
  // 「没出错」和「文件不存在」分不开（读类函数靠负载的 null-ness 判成败，
  // 但原因码要是一致的，不然每加一个调用点就要重新想一遍这套约定）。
  if (errorCode != nullptr) *errorCode = -1;
  const std::string name = borrowedText(path);
  if (handleKind(fs) == kReplayFs)
    return replayFsRead(static_cast<Replay *>(fs), path, errorCode, false);
  if (fs == nullptr) {
    TapeCall record;
    record.cap = "Fs";
    record.op = "fs_read";
    record.args = {name};
    std::FILE *file = std::fopen(name.c_str(), "rb");
    if (file == nullptr) {
      int64_t code = 2;
      const int reason = errno;
      if (reason == ENOENT || reason == ENOTDIR)
        code = 0;  // NotFound
      else if (reason == EACCES || reason == EPERM)
        code = 1;  // Denied
      // 别的都归 Invalid：别谎称是权限问题。
      if (errorCode != nullptr) *errorCode = code;
      record.status = "error";
      record.error = variantOfErrorCode(code);
      thesis_tape_record(record);
      return nullptr;
    }
    std::string bytes;
    char buffer[8192];
    for (;;) {
      const size_t read = std::fread(buffer, 1, sizeof(buffer), file);
      if (read > 0) bytes.append(buffer, read);
      if (read < sizeof(buffer)) break;
    }
    std::fclose(file);
    // 规则（ROADMAP-DETAIL §2.3）：不是合法 UTF-8 就返回 `Invalid`，
    // 要读任意字节用 `fs_read_bytes`。
    if (!isValidUtf8(bytes.data(), static_cast<int64_t>(bytes.size()))) {
      if (errorCode != nullptr) *errorCode = 2;  // Invalid
      record.status = "error";
      record.error = variantOfErrorCode(2);
      thesis_tape_record(record);
      return nullptr;
    }
    record.status = "ok";
    record.text = bytes;
    thesis_tape_record(record);
    return thesis_text_from_utf8(bytes.data(), static_cast<int64_t>(bytes.size()));
  }
  auto *fake = static_cast<FakeFs *>(fs);
  const auto found = fake->files.find(name);
  if (found == fake->files.end()) {
    // 假表里没有 = NotFound。**必须显式写**：原因码的初值是 -1（成功），
    // 直接 return nullptr 会让调用方把「不存在」读成「成功」。
    if (errorCode != nullptr) *errorCode = 0;
    return nullptr;
  }
  // 假 `Fs` 走同一条 UTF-8 规则：example 里放进去的字节和真文件一样要校验。
  if (!isValidUtf8(found->second.data(), static_cast<int64_t>(found->second.size()))) {
    if (errorCode != nullptr) *errorCode = 2;
    return nullptr;
  }
  return thesis_text_from_utf8(found->second.data(),
                               static_cast<int64_t>(found->second.size()));
}

/// `fs_read_bytes(fs, path)` 的原语。和 `fs_read` 同构，只差两处：
///
/// 1. 结果是 `Bytes` 而不是 `Text`，所以**不做任何 UTF-8 校验** ——
///    「这个文件是不是文本」正是调用方要自己决定的事。
/// 2. 失败原因码和 `fs_read` 用同一套（0 = NotFound / 1 = Denied / 2 = Invalid）。
void *thesis_fs_read_bytes_raw(void *fs, const void *path, int64_t *errorCode) noexcept {
  if (errorCode != nullptr) *errorCode = -1;  // 同 `thesis_fs_read_raw`：-1 = 成功
  const std::string name = borrowedText(path);
  if (handleKind(fs) == kReplayFs)
    return replayFsRead(static_cast<Replay *>(fs), path, errorCode, true);
  if (fs == nullptr) {
    TapeCall record;
    record.cap = "Fs";
    record.op = "fs_read_bytes";
    record.args = {name};
    std::FILE *file = std::fopen(name.c_str(), "rb");
    if (file == nullptr) {
      int64_t code = 2;
      const int reason = errno;
      if (reason == ENOENT || reason == ENOTDIR)
        code = 0;
      else if (reason == EACCES || reason == EPERM)
        code = 1;
      if (errorCode != nullptr) *errorCode = code;
      record.status = "error";
      record.error = variantOfErrorCode(code);
      thesis_tape_record(record);
      return nullptr;
    }
    std::string bytes;
    char buffer[8192];
    for (;;) {
      const size_t read = std::fread(buffer, 1, sizeof(buffer), file);
      if (read > 0) bytes.append(buffer, read);
      if (read < sizeof(buffer)) break;
    }
    std::fclose(file);
    record.status = "ok";
    record.bytes = thesis_tape_hex_encode(bytes);
    thesis_tape_record(record);
    return thesis_bytes_from_raw(bytes.data(), static_cast<int64_t>(bytes.size()));
  }
  auto *fake = static_cast<FakeFs *>(fs);
  const auto found = fake->files.find(name);
  if (found == fake->files.end()) {
    if (errorCode != nullptr) *errorCode = 0;  // NotFound，同 `thesis_fs_read_raw`
    return nullptr;
  }
  return thesis_bytes_from_raw(found->second.data(),
                               static_cast<int64_t>(found->second.size()));
}

namespace {

/// 把一个系统错误归到 `IoError` 的变体上。
///
/// 这和 `fs_read` 里那段 `errno` 判断是同一套规则，抽成函数是因为后面
/// 写、追加、列目录都要用；复制三份迟早会漂移。
int64_t errorCodeOf(const std::error_code &ec) noexcept {
  if (!ec) return -1;  // 没有错误
  if (ec == std::errc::no_such_file_or_directory ||
      ec == std::errc::not_a_directory)
    return 0;  // NotFound
  if (ec == std::errc::permission_denied) return 1;  // Denied
  return 2;  // Invalid：别的都归这里，别谎称是权限问题
}

/// 原子写的临时文件名：同目录、带 pid 和计数器，避免并发写同一个目标时互撞。
///
/// 为什么必须同目录：跨目录改名在 Windows 上可能退化成「拷贝 + 删」，
/// 那就失去了原子性（标准④）。
std::string temporaryPathFor(const std::string &target) {
  static std::atomic<uint64_t> counter{0};
#ifdef _WIN32
  const auto pid = static_cast<uint64_t>(GetCurrentProcessId());
#else
  const auto pid = static_cast<uint64_t>(getpid());
#endif
  return target + ".tmp." + std::to_string(pid) + "." +
         std::to_string(counter.fetch_add(1));
}

}  // namespace

/// `fs_write(fs, path, text)` 的原语：原子地写整个文件。
///
/// 原子性（ROADMAP 标准④）：先写临时文件，成功后改名。绝不出现半截文件——
/// 写失败时目标要么是旧内容，要么根本没被动过。
int64_t thesis_fs_write_raw(void *fs, const void *path, const void *text) noexcept {
  const std::string name = borrowedText(path);
  const std::string content = borrowedText(text);
  if (handleKind(fs) == kReplayFs)
    return replayFsWrite(static_cast<Replay *>(fs), path, text, false);
  if (fs != nullptr) {
    // 假 `Fs` 不需要临时文件再改名：没有「进程被杀」的风险，直接写表。
    // 这是有意的差别，不是漏了（specs/io-design.md §5）。
    static_cast<FakeFs *>(fs)->files[name] = content;
    return -1;
  }
  int64_t code = -1;
  const std::string temporary = temporaryPathFor(name);
  std::error_code ec;
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) {
      code = errorCodeOf(std::make_error_code(std::errc::permission_denied));
    } else {
      out.write(content.data(), static_cast<std::streamsize>(content.size()));
      out.flush();
      if (!out.good()) {
        out.close();
        std::filesystem::remove(temporary, ec);
        code = errorCodeOf(std::make_error_code(std::errc::io_error));
      }
    }
  }
  if (code == -1) {
#ifdef _WIN32
    // Windows 的 `std::filesystem::rename` 在目标已存在时**失败**。
    // 用 `MoveFileExW(REPLACE_EXISTING)`：它是原子的替换，没有「先删后建」的窗口。
    const std::wstring from = std::filesystem::path(temporary).wstring();
    const std::wstring to = std::filesystem::path(name).wstring();
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) {
      std::filesystem::remove(temporary, ec);
      const auto reason = errorCodeOf(std::error_code(static_cast<int>(GetLastError()),
                                                      std::system_category()));
      code = reason < 0 ? 2 : reason;
    }
#else
    std::filesystem::rename(temporary, name, ec);
    if (ec) {
      std::filesystem::remove(temporary, ec);
      code = errorCodeOf(ec);
    }
#endif
  }
  TapeCall record;
  record.cap = "Fs";
  record.op = "fs_write";
  record.args = {name, content};
  if (code == -1) {
    record.status = "ok";
  } else {
    record.status = "error";
    record.error = variantOfErrorCode(code);
  }
  thesis_tape_record(record);
  return code;
}

/// `fs_append(fs, path, text)` 的原语。
///
/// 和 `fs_write` 的**唯一**语义差别：文件不存在时创建（和 POSIX `>>` 一致），
/// 已有内容保留在后面。不要求原子性 —— 追加本来就不保证多写者安全。
int64_t thesis_fs_append_raw(void *fs, const void *path, const void *text) noexcept {
  const std::string name = borrowedText(path);
  const std::string content = borrowedText(text);
  if (handleKind(fs) == kReplayFs)
    return replayFsWrite(static_cast<Replay *>(fs), path, text, true);
  if (fs != nullptr) {
    static_cast<FakeFs *>(fs)->files[name] += content;
    return -1;
  }
  int64_t code = -1;
  std::ofstream out(name, std::ios::binary | std::ios::app);
  if (!out) {
    code = errorCodeOf(std::make_error_code(std::errc::permission_denied));
  } else {
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    if (!out.good()) code = errorCodeOf(std::make_error_code(std::errc::io_error));
  }
  TapeCall record;
  record.cap = "Fs";
  record.op = "fs_append";
  record.args = {name, content};
  if (code == -1) {
    record.status = "ok";
  } else {
    record.status = "error";
    record.error = variantOfErrorCode(code);
  }
  thesis_tape_record(record);
  return code;
}

/// `fs_list(fs, dir)` 的原语：返回目录里的**文件名**，按字节序排好。
///
/// 空目录返回一个空列表（`errorCode` 保持 0 以外的表示），**不是**错误。
/// 目录不存在是 NotFound（0），不是目录是 Invalid（2）。
void *thesis_fs_list_raw(void *fs, const void *dir, int64_t *errorCode,
                         uint32_t heap_type) noexcept {
  // -1 = 成功（和 `errorCodeOf` 的约定一致）。**不能**用 0 起手：0 是合法的
  // `NotFound`，用 0 起手会让「没出错」和「文件不存在」分不开。
  if (errorCode != nullptr) *errorCode = -1;
  const std::string name = borrowedText(dir);
  if (handleKind(fs) == kReplayFs)
    return replayFsList(static_cast<Replay *>(fs), dir, errorCode, heap_type);
  std::vector<std::string> entries;
  if (fs != nullptr) {
    // 假 `Fs` 是扁平的 `path -> content`，没有目录结构。语义是：
    // 列出所有以 `<dir>/` 开头的 key 的剩余部分，只取**第一段**（不递归）。
    // 这样 `fake_fs_file(fs, "a/b.txt", "x")` 之后 `fs_list(fs, "a")` 得到 `["b.txt"]`。
    // 这是假能力的刻意简化（specs/io-design.md §4.3），真 `Fs` 照文件系统。
    const std::string prefix = name.empty() || name.back() == '/' ? name : name + "/";
    for (const auto &kv : static_cast<FakeFs *>(fs)->files) {
      if (kv.first.rfind(prefix, 0) != 0) continue;
      const std::string rest = kv.first.substr(prefix.size());
      if (rest.empty()) continue;
      const size_t slash = rest.find('/');
      entries.push_back(slash == std::string::npos ? rest : rest.substr(0, slash));
    }
    std::sort(entries.begin(), entries.end());
    entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
  } else {
    TapeCall record;
    record.cap = "Fs";
    record.op = "fs_list";
    record.args = {name};
    std::error_code ec;
    std::filesystem::directory_iterator it(std::filesystem::path(name), ec);
    if (ec) {
      const int64_t code = errorCodeOf(ec);
      if (errorCode != nullptr) *errorCode = code;
      record.status = "error";
      record.error = variantOfErrorCode(code);
      thesis_tape_record(record);
      return nullptr;
    }
    for (const auto &entry : it) {
      // 只返回文件名本身，不带目录前缀 —— 分隔符问题因此消失（标准②）。
      entries.push_back(entry.path().filename().string());
    }
    // 按**字节序**排，不是语言环境序：三平台结果必须逐字节相同。
    std::sort(entries.begin(), entries.end());
    record.status = "ok";
    record.items = entries;
    thesis_tape_record(record);
  }
  return textListFrom(entries, heap_type);
}

/// `fs_exists(fs, path)`：1 = 存在。
///
/// **不返回 `Result`**：「存在吗」这个问题本身不失败。权限不足时返回 0
/// （看不见就是没有）—— 这是 ROADMAP 表格里唯一一个不返回 `Result` 的文件函数。
int64_t thesis_fs_exists_raw(void *fs, const void *path) noexcept {
  const std::string name = borrowedText(path);
  if (handleKind(fs) == kReplayFs) return replayFsExists(static_cast<Replay *>(fs), path);
  if (fs != nullptr)
    return static_cast<FakeFs *>(fs)->files.count(name) != 0 ? 1 : 0;
  std::error_code ec;
  const int64_t exists =
      std::filesystem::exists(std::filesystem::path(name), ec) && !ec ? 1 : 0;
  TapeCall record;
  record.cap = "Fs";
  record.op = "fs_exists";
  record.args = {name};
  record.status = "ok";
  record.value = exists;
  thesis_tape_record(record);
  return exists;
}

/// `text_lines(s)`：按 `\n` 切行，`\r\n` 当作一个分隔符，末尾换行不产生空行。
///
/// `heap_type` 是发射器为 `List<Text>` 生成的动态堆类型；运行期靠它把每个
/// `Text` 元素的引用计数接上（`thesis_type_info` 提供 visitor）。
void *thesis_text_lines(const void *text, uint32_t heap_type) noexcept {
  const char *data = text == nullptr ? "" : thesis_text_data(text);
  const int64_t length = text == nullptr ? 0 : thesis_text_byte_length(text);
  std::vector<std::pair<int64_t, int64_t>> spans;
  int64_t start = 0;
  for (int64_t i = 0; i < length; ++i) {
    if (data[i] != '\n') continue;
    int64_t end = i;
    if (end > start && data[end - 1] == '\r') --end;
    spans.emplace_back(start, end);
    start = i + 1;
  }
  if (start < length) spans.emplace_back(start, length);

  void *list = thesis_list_alloc(heap_type, static_cast<int64_t>(spans.size()),
                                 static_cast<int64_t>(sizeof(void *)));
  auto *payload = static_cast<ThesisListPayload *>(list);
  auto **slots = reinterpret_cast<void **>(reinterpret_cast<char *>(list) +
                                           sizeof(ThesisListPayload));
  for (size_t i = 0; i < spans.size(); ++i) {
    slots[i] = thesis_text_from_utf8(data + spans[i].first, spans[i].second - spans[i].first);
    // 逐个抬高 count：已经填进去的元素在异常路径上也要被 visitor 看到。
    payload->count = static_cast<int64_t>(i + 1);
  }
  return list;
}

/// `main(args: List<Text>)` 的真参数。
///
/// 跳过 `argv[0]`：程序名不是这个程序的输入，`list_get(args, 0)` 必须就是用户
/// 给的第一个参数（design §3）。没有用户参数时 `thesis_list_alloc` 直接返回
/// 空列表单例，所以 `argc <= 1` 不需要单独分支。
///
/// 返回**持有一份引用**的列表；每个元素都是新建的 `Text`，所有权随列表走。
void *thesis_args_list(uint32_t heap_type, int32_t argc, const char *const *argv) noexcept {
  const int64_t count =
      (argv == nullptr || argc <= 1) ? 0 : static_cast<int64_t>(argc) - 1;
  void *list =
      thesis_list_alloc(heap_type, count, static_cast<int64_t>(sizeof(void *)));
  if (count == 0) return list;
  auto *payload = static_cast<ThesisListPayload *>(list);
  auto **slots = reinterpret_cast<void **>(reinterpret_cast<char *>(list) +
                                           sizeof(ThesisListPayload));
  for (int64_t i = 0; i < count; ++i) {
    const std::string bytes = argumentBytes(argv[i + 1]);
    slots[i] = thesis_text_from_utf8(bytes.data(), static_cast<int64_t>(bytes.size()));
    // 逐个抬高 count：已经填进去的元素在异常路径上也要被 visitor 看到。
    payload->count = i + 1;
  }
  return list;
}

/// `main` 返回 `Err(e)` 时把 `e` 渲染到 stderr。
///
/// 渲染不在这里新写一套：`type->print` 就是 `example` 用的那个递归打印 thunk
/// （`Emitter::valuePrinterFor`），所以 `AppError.Io(IoError.NotFound("x"))`
/// 的文本形状和测试报告里完全一致。sink 约定也与 `test_report.cpp` 相同：
/// `void *` 背后是一个 `std::string`，被借用、只追加。
///
/// `value` 是借用的，这里既不 retain 也不 release。渲染失败一律降级成一行
/// 提示：入口已经在失败的路径上了，再崩一次只会盖掉真正的错误。
void thesis_print_value_stderr(const struct ThesisValueType *type,
                               const void *value) noexcept {
  try {
    if (type == nullptr || type->print == nullptr || value == nullptr) {
      std::fputs("thesis: <无法渲染的错误值>\n", stderr);
    } else {
      std::string sink;
      type->print(value, &sink);
      if (!sink.empty()) std::fwrite(sink.data(), 1, sink.size(), stderr);
      std::fputc('\n', stderr);
    }
  } catch (...) {
    // 分配失败之类的问题不该把退出码变成运行时陷阱：错误文本是诊断，不是契约。
    std::fputs("thesis: <无法渲染的错误值>\n", stderr);
  }
  std::fflush(stderr);
}

// ---- 假 `Console` 与控制台输入（ROADMAP 2.3）----

namespace {

/// 假 `Console` 的宿主存储：一个输入行队列。
///
/// `read_line` 从队首取，取空了返回 `None`。行里的 NUL 必须保留，
/// 所以用 `std::string`（带长度）而不是 C 字符串。
struct FakeConsole {
  HandleHeader header;
  std::deque<std::string> input;
};

}  // namespace

/// `fake_console()`：造一个空的假控制台（输入队列为空）。
/// 返回的指针非 null —— 这就是「假」的标记（和 `fake_fs` 同一套编码）。
void *thesis_fake_console_new() noexcept {
  return new FakeConsole{{kHandleMagic, kFakeConsole}, {}};
}

/// `fake_console_input(console, "一行")`：往假控制台的输入队列里放一行。
/// 返回同一个句柄，让发射器把它当成一次普通的自更新。
void *thesis_fake_console_input(void *console, const void *line) noexcept {
  if (console == nullptr || handleKind(console) != kFakeConsole) return console;
  static_cast<FakeConsole *>(console)->input.push_back(borrowedText(line));
  return console;
}

/// `read_line(in: Console)` 的原语。
///
/// 真能力（`console == null`）→ 从 stdin 读一行。假能力 → 从队列取。
/// 返回**持有一份引用**的 `Text`，或 `null`（输入结束 = `None`）。
/// **空行是 `Some("")`，不是 `None`** —— 这两个必须分开，所以判「结束了没有」
/// 只能在读之前看流状态，不能看读到的长度。
void *thesis_read_line_raw(void *console) noexcept {
  if (handleKind(console) == kReplayConsole)
    return replayConsoleReadLine(static_cast<Replay *>(console));
  std::string line;
  if (console == nullptr) {
    if (!std::getline(std::cin, line)) {
      // EOF，一个字节都没读到。录下来的是 `eof`，重放才能区分
      // 「输入结束」和「空行」。
      TapeCall record;
      record.cap = "Console";
      record.op = "read_line";
      record.status = "eof";
      thesis_tape_record(record);
      return nullptr;
    }
  } else {
    auto *fake = static_cast<FakeConsole *>(console);
    if (fake->input.empty()) return nullptr;  // 队列空了 = 输入结束
    line = std::move(fake->input.front());
    fake->input.pop_front();
  }
  // `\r\n` 的 `\r` 去掉。`std::getline` 只吃 `\n`，假队列里也可能有人放了 `\r`，
  // 所以两条路径都要处理——行尾的 `\r` 是平台细节，不该泄漏给程序。
  if (!line.empty() && line.back() == '\r') line.pop_back();
  if (console == nullptr) {
    TapeCall record;
    record.cap = "Console";
    record.op = "read_line";
    record.status = "ok";
    record.text = line;
    thesis_tape_record(record);
  }
  // 按**长度**构造：一行里可能有 NUL（`Text` 可以含 NUL，ROADMAP §10 第 1 条）。
  return thesis_text_from_utf8(line.data(), static_cast<int64_t>(line.size()));
}

/// `eprintln` 要往 stderr 写，但发射出来的 IR 只会调 `fprintf`。
/// 与其在 IR 里引用 `@stderr` 全局符号（跨平台符号名不一样），不如把一个
/// 取流指针的小原语放在运行期 —— 这里拿到的就是本进程的 `stderr`。
void *thesis_stderr_stream() noexcept {
  return stderr;
}

}  // extern "C"
