// ROADMAP 2.3 的运行时契约测试：文件与流。
//
// 这里钉的是 `runtime/bytes.cpp` 和 `runtime/capability.cpp` 里那几个
// `thesis_fs_*` / `thesis_read_line_raw` 原语的**语义**，不是语法。
// 语法层的端到端在 `tests/cli.cpp`（假 `Fs` 与真文件系统各跑一遍，比对输出）。
//
// 为什么这些要单独一个文件：2.3 的标准③要求「含 NUL 的文本、非 UTF-8 的文件、
// 空文件」各一个用例。这些是**字节层**的事实，从 thesis 源码里看不全（比如
// 「读一个非 UTF-8 文件，`fs_read` 报 Invalid 而 `fs_read_bytes` 成功」这条，
// 只有直接调原语才测得干净）。

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "../runtime/bytes.h"
#include "../runtime/capability.h"
#include "../runtime/memory.h"

namespace {

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}

/// 一个临时目录，析构时删掉。名字带 pid，避免并发测试互相踩。
struct TempDir {
  std::filesystem::path path;
  TempDir() {
    std::error_code ec;
#ifdef _WIN32
    const auto pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    const auto pid = static_cast<unsigned long>(getpid());
#endif
    path = std::filesystem::temp_directory_path() /
           ("thesis-fs-" + std::to_string(pid));
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path, ec);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

std::string textOf(const void *text) {
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

void writeRaw(const std::filesystem::path &path, const std::string &bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string readRaw(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/// `Bytes` 的最小切片：空、单字节、含 NUL。
void bytes_hold_arbitrary_bytes() {
  void *empty = thesis_bytes_from_raw("", 0);
  check(thesis_bytes_length(empty) == 0, "空 Bytes 的长度是 0");

  const char withNul[] = {'a', '\0', 'b'};
  void *a = thesis_bytes_from_raw(withNul, 3);
  void *b = thesis_bytes_from_raw(withNul, 3);
  const char other[] = {'a', '\0', 'c'};
  void *c = thesis_bytes_from_raw(other, 3);

  // 这三条是标准③的核心：长度按字节算，比较不能截断在 NUL。
  check(thesis_bytes_length(a) == 3, "含 NUL 的 Bytes 长度是 3");
  check(thesis_bytes_equal(a, b) == 1, "同样的字节相等");
  check(thesis_bytes_equal(a, c) == 0, "只差 NUL 之后一个字节就不相等");
  check(thesis_bytes_equal(a, thesis_bytes_from_raw("a", 1)) == 0, "前缀不相等");

  thesis_release(empty);
  thesis_release(a);
  thesis_release(b);
  thesis_release(c);
}

/// 标准③：非 UTF-8 的文件。`fs_read` 会拒绝，`fs_read_bytes` 原样返回。
void read_bytes_accepts_non_utf8() {
  TempDir dir;
  const auto file = dir.path / "raw.bin";
  // 0xff 0xfe 不是合法 UTF-8 的开头。
  writeRaw(file, std::string("\xff\xfe\x00z", 4));

  const std::string name = file.string();
  void *path = thesis_text_from_utf8(name.data(), static_cast<int64_t>(name.size()));
  int64_t code = 0;
  void *bytes = thesis_fs_read_bytes_raw(nullptr, path, &code);
  // 0xff 0xfe 不是合法 UTF-8，但 `fs_read_bytes` **不做校验**：它就该成功。
  check(code == -1 && bytes != nullptr, "非 UTF-8 的文件能按字节读出来");
  check(thesis_bytes_length(bytes) == 4, "读回 4 个字节");
  check(thesis_bytes_data(bytes)[0] == static_cast<char>(0xff), "首字节原样保留");
  thesis_release(bytes);

  // 同一份字节走 `fs_read`：必须报 `Invalid`，而不是拿一段非法字节序冒充 `Text`。
  code = -1;
  void *text = thesis_fs_read_raw(nullptr, path, &code);
  check(code == 2 && text == nullptr, "fs_read 对非 UTF-8 报 Invalid");
  thesis_release(text);
  thesis_release(path);
}

/// 标准④：`fs_write` 是原子的 —— 覆盖后内容完整，且没有残留临时文件。
void write_is_atomic_and_leaves_no_temp() {
  TempDir dir;
  const auto file = dir.path / "target.txt";
  writeRaw(file, "OLD");

  void *path = thesis_text_from_utf8(file.string().data(),
                                     static_cast<int64_t>(file.string().size()));
  // 1 MB 的内容：足够大，能暴露「边写边读会看到半截」这类问题。
  std::string big(1 << 20, 'x');
  void *content = thesis_text_from_utf8(big.data(), static_cast<int64_t>(big.size()));

  const int64_t code = thesis_fs_write_raw(nullptr, path, content);
  check(code == -1, "fs_write 成功返回 -1");

  const std::string actual = readRaw(file);
  check(actual.size() == big.size(), "覆盖后长度正确（没有半截）");
  check(actual == big, "覆盖后内容完整");

  // 临时文件必须被改名走，不能留在目录里。
  size_t entries = 0;
  for (const auto &entry : std::filesystem::directory_iterator(dir.path)) {
    (void)entry;
    ++entries;
  }
  check(entries == 1, "目录里只剩目标文件，没有 .tmp 残留");

  thesis_release(path);
  thesis_release(content);
}

/// `fs_append` 与 `fs_write` 的唯一语义差别：不存在时创建，已有内容保留。
void append_creates_and_preserves() {
  TempDir dir;
  const auto file = dir.path / "log.txt";
  const std::string name = file.string();
  void *path = thesis_text_from_utf8(name.data(), static_cast<int64_t>(name.size()));
  void *one = thesis_text_from_utf8("one", 3);
  void *two = thesis_text_from_utf8("two", 3);

  check(thesis_fs_append_raw(nullptr, path, one) == -1, "追加到不存在的文件成功（创建）");
  check(readRaw(file) == "one", "第一次追加建了文件");
  check(thesis_fs_append_raw(nullptr, path, two) == -1, "第二次追加成功");
  check(readRaw(file) == "onetwo", "追加保留已有内容");

  thesis_release(path);
  thesis_release(one);
  thesis_release(two);
}

/// 标准②：目录列举只给文件名，且按**字节序**排 —— 不是语言环境序。
void list_returns_sorted_basenames() {
  TempDir dir;
  const auto folder = dir.path / "d";
  std::filesystem::create_directories(folder);
  // 故意用非 ASCII：语言环境排序在不同平台会给不同结果，字节序不会。
  for (const char *name : {"ccc.txt", "aaa.txt", "bbb.txt", "中文.txt"})
    writeRaw(folder / name, "x");

  const std::string folderName = folder.string();
  void *path = thesis_text_from_utf8(folderName.data(),
                                     static_cast<int64_t>(folderName.size()));
  int64_t code = -1;
  // `List<Text>` 的堆类型：`runtime_type_resolver.cpp` 里注册的
  // `listPointer`（元素是一个 `ptr`）就是它，id 是 257。
  void *list = thesis_fs_list_raw(nullptr, path, &code, THESIS_FIRST_DYNAMIC_HEAP + 1);
  check(code == -1, "fs_list 成功");

  if (list != nullptr && code == -1) {
    const auto *payload = static_cast<const ThesisListPayload *>(list);
    check(payload->count == 4, "列出四项");
    auto **slots = reinterpret_cast<void **>(
        reinterpret_cast<char *>(list) + sizeof(ThesisListPayload));
    // 字节序：'a' < 'b' < 'c' < 0xe4（中文的 UTF-8 首字节）。
    check(textOf(slots[0]) == "aaa.txt", "第一项按字节序是 aaa.txt");
    check(textOf(slots[1]) == "bbb.txt", "第二项是 bbb.txt");
    check(textOf(slots[2]) == "ccc.txt", "第三项是 ccc.txt");
    // 返回的是文件名，不是全路径 —— 分隔符问题因此消失。
    check(textOf(slots[0]).find('/') == std::string::npos, "不含目录分隔符");
    check(textOf(slots[0]).find('\\') == std::string::npos, "不含 Windows 分隔符");
  }
  thesis_release(list);
  thesis_release(path);
}

/// `fs_exists` 不返回 `Result`：「存在吗」本身不失败。
void exists_is_a_plain_bool() {
  TempDir dir;
  const auto file = dir.path / "here.txt";
  writeRaw(file, "x");
  const std::string here = file.string();
  const std::string there = (dir.path / "nope.txt").string();

  void *a = thesis_text_from_utf8(here.data(), static_cast<int64_t>(here.size()));
  void *b = thesis_text_from_utf8(there.data(), static_cast<int64_t>(there.size()));
  check(thesis_fs_exists_raw(nullptr, a) == 1, "存在的文件是 1");
  check(thesis_fs_exists_raw(nullptr, b) == 0, "不存在的文件是 0");
  thesis_release(a);
  thesis_release(b);
}

/// `read_line`：输入结束是 `None`（null），空行是 `Some("")`。这两个必须分开。
void read_line_distinguishes_empty_from_end() {
  void *console = thesis_fake_console_new();
  check(console != nullptr, "假 Console 是非 null 的句柄");

  void *empty = thesis_text_from_utf8("", 0);
  void *line = thesis_text_from_utf8("hello", 5);
  thesis_fake_console_input(console, empty);
  thesis_fake_console_input(console, line);

  void *first = thesis_read_line_raw(console);
  check(first != nullptr, "第一行是 Some");
  check(textOf(first) == "", "第一行是空行（不是 None）");
  void *second = thesis_read_line_raw(console);
  check(second != nullptr && textOf(second) == "hello", "第二行是 hello");
  void *third = thesis_read_line_raw(console);
  check(third == nullptr, "队列空了是 None");

  // `\r\n` 的 `\r` 要去掉：行尾是平台细节，不该泄漏给程序。
  void *crlf = thesis_text_from_utf8("crlf\r", 5);
  thesis_fake_console_input(console, crlf);
  void *stripped = thesis_read_line_raw(console);
  check(stripped != nullptr && textOf(stripped) == "crlf", "行尾的 \\r 被去掉");

  // 含 NUL 的一行：按长度处理，不能截断。
  const char withNul[] = {'a', '\0', 'b'};
  void *nulLine = thesis_text_from_utf8(withNul, 3);
  thesis_fake_console_input(console, nulLine);
  void *nul = thesis_read_line_raw(console);
  check(nul != nullptr && thesis_text_byte_length(nul) == 3, "含 NUL 的行保留长度 3");
}

/// 标准③：1 GB 的文件。
///
/// 用**稀疏文件**（`resize_file`）：磁盘上不真占 1 GB，读出来是 1 GB 的零。
/// 这不是走捷径 —— 要测的是「运行时按长度处理、不做 O(n²) 拷贝」和「大文件
/// 不会撞上某个隐式的 4 GB/size_t 上限」，稀疏文件在这两条上和真文件等价。
/// CI 上内存紧时可以用 `THESIS_SKIP_BIG=1` 跳过。
void one_gigabyte_file_reads_whole() {
  if (std::getenv("THESIS_SKIP_BIG") != nullptr) {
    std::printf("  跳过 1 GB 用例（THESIS_SKIP_BIG）\n");
    return;
  }
  TempDir dir;
  const auto file = dir.path / "big.bin";
  constexpr int64_t kGigabyte = int64_t{1} << 30;
  std::error_code ec;
  // `resize_file` 要求文件先存在；建一个空的再拉长就是稀疏文件。
  { std::ofstream create(file, std::ios::binary); }
  std::filesystem::resize_file(file, static_cast<uintmax_t>(kGigabyte), ec);
  if (ec) {
    std::printf("  跳过 1 GB 用例（无法建稀疏文件）\n");
    return;
  }
  const std::string name = file.string();
  void *path = thesis_text_from_utf8(name.data(), static_cast<int64_t>(name.size()));
  int64_t code = -1;
  void *bytes = thesis_fs_read_bytes_raw(nullptr, path, &code);
  check(code == -1 && bytes != nullptr, "1 GB 文件能读完");
  // 长度必须精确：差一个字节就说明中间有截断或溢出。
  check(bytes != nullptr && thesis_bytes_length(bytes) == kGigabyte, "1 GB 的长度精确");
  // 抽查首、中、尾：稀疏文件全是 0，但读到的应该是**字节**，不是别的。
  if (bytes != nullptr) {
    const char *data = thesis_bytes_data(bytes);
    check(data[0] == 0 && data[kGigabyte / 2] == 0 && data[kGigabyte - 1] == 0,
          "首、中、尾都能读到");
  }
  thesis_release(bytes);
  thesis_release(path);
}

/* ---------- 流式文件 I/O：句柄、分块、按行、变更 ---------- */

void *textArg(const std::string &text) {
  return thesis_text_from_utf8(text.data(), static_cast<int64_t>(text.size()));
}

/// `open_read` + `read_chunk`：4 字节一块读完，EOF 是 0 字节（不是错误），
/// `max_bytes <= 0` 与关闭后使用都是 Invalid。
void stream_read_chunk_reaches_eof() {
  TempDir dir;
  const auto file = dir.path / "seq.txt";
  writeRaw(file, "abcdefghij");
  void *path = textArg(file.string());

  int64_t code = 1;
  void *reader = thesis_fs_open_raw(nullptr, path, 0, &code);
  check(code == -1 && reader != nullptr, "open_read 打开已有文件");

  std::string all;
  int chunks = 0;
  for (;;) {
    code = 1;
    void *chunk = thesis_fs_read_chunk_raw(nullptr, reader, 4, &code);
    check(code == -1 && chunk != nullptr, "read_chunk 成功");
    if (chunk == nullptr) break;
    const int64_t length = thesis_bytes_length(chunk);
    if (length == 0) {
      thesis_release(chunk);
      break;
    }
    all.append(thesis_bytes_data(chunk), static_cast<size_t>(length));
    thesis_release(chunk);
    ++chunks;
  }
  check(all == "abcdefghij", "分块拼起来等于原文");
  check(chunks == 3, "10 字节按 4 字节一块 = 3 块");

  code = 1;
  void *zero = thesis_fs_read_chunk_raw(nullptr, reader, 0, &code);
  check(code == 2 && zero == nullptr, "max_bytes = 0 是 Invalid，不是 EOF");

  thesis_fs_close_raw(nullptr, reader);
  thesis_fs_close_raw(nullptr, reader);  // 幂等：重复关闭不崩、不报错
  code = 1;
  void *after = thesis_fs_read_chunk_raw(nullptr, reader, 4, &code);
  check(code == 2 && after == nullptr, "关闭后再读是 Invalid");

  code = 1;
  void *missing = thesis_fs_open_raw(nullptr, textArg((dir.path / "nope.txt").string()), 0, &code);
  check(code == 0 && missing == nullptr, "open_read 不存在是 NotFound");
  thesis_release(path);
}

/// `read_line`：EOF → null + eof=1；空行 → ""；\r\n 去掉 \r；非法 UTF-8 → Invalid。
void stream_read_line_contract() {
  TempDir dir;
  const auto file = dir.path / "lines.txt";
  writeRaw(file, "one\r\n\nthree");
  void *path = textArg(file.string());

  int64_t code = 1;
  int64_t eof = 0;
  void *reader = thesis_fs_open_raw(nullptr, path, 0, &code);
  check(code == -1 && reader != nullptr, "open_read（按行）");

  void *first = thesis_fs_read_line_raw(nullptr, reader, &code, &eof);
  check(code == -1 && eof == 0 && first != nullptr && textOf(first) == "one",
        "第一行是 one，\\r 被去掉");
  void *second = thesis_fs_read_line_raw(nullptr, reader, &code, &eof);
  check(code == -1 && eof == 0 && second != nullptr && textOf(second) == "",
        "空行是 Some(\"\")，不是 EOF");
  void *third = thesis_fs_read_line_raw(nullptr, reader, &code, &eof);
  check(code == -1 && eof == 0 && third != nullptr && textOf(third) == "three",
        "没有末尾换行的最后一行也能读到");
  void *fourth = thesis_fs_read_line_raw(nullptr, reader, &code, &eof);
  check(code == -1 && eof == 1 && fourth == nullptr, "读完之后是 None");
  thesis_fs_close_raw(nullptr, reader);
  thesis_release(first);
  thesis_release(second);
  thesis_release(third);

  const auto bad = dir.path / "bad.bin";
  writeRaw(bad, std::string("\xff\n", 2));
  void *badPath = textArg(bad.string());
  code = 1;
  reader = thesis_fs_open_raw(nullptr, badPath, 0, &code);
  check(code == -1 && reader != nullptr, "open_read（非法 UTF-8）");
  code = 1;
  eof = 0;
  void *line = thesis_fs_read_line_raw(nullptr, reader, &code, &eof);
  check(code == 2 && line == nullptr, "非法 UTF-8 的行是 Invalid");
  thesis_fs_close_raw(nullptr, reader);
  thesis_release(badPath);
  thesis_release(path);
}

/// 写句柄：`open_write` 清空、`open_append` 保留；写完必须能整文件读回。
void stream_write_modes() {
  TempDir dir;
  const auto file = dir.path / "w.txt";
  writeRaw(file, "OLD");
  void *path = textArg(file.string());

  int64_t code = 1;
  void *writer = thesis_fs_open_raw(nullptr, path, 1, &code);
  check(code == -1 && writer != nullptr, "open_write 成功");
  void *bytes = thesis_bytes_from_raw("abc", 3);
  check(thesis_fs_write_bytes_raw(nullptr, writer, bytes) == -1, "write_bytes 成功");
  thesis_fs_close_raw(nullptr, writer);
  check(readRaw(file) == "abc", "open_write 清空了旧内容并落盘");

  code = 1;
  writer = thesis_fs_open_raw(nullptr, path, 2, &code);
  check(code == -1 && writer != nullptr, "open_append 成功");
  void *more = thesis_bytes_from_raw("cd", 2);
  check(thesis_fs_write_bytes_raw(nullptr, writer, more) == -1, "append 写成功");
  thesis_fs_close_raw(nullptr, writer);
  check(readRaw(file) == "abccd", "open_append 保留已有内容（abc + cd = abccd）");

  // 读句柄不能写、写句柄不能读：类型层已分开，运行期也要拒绝。
  code = 1;
  void *reader = thesis_fs_open_raw(nullptr, path, 0, &code);
  check(thesis_fs_write_bytes_raw(nullptr, reader, more) == 2, "读句柄写入是 Invalid");
  code = 1;
  writer = thesis_fs_open_raw(nullptr, path, 2, &code);
  void *chunk = thesis_fs_read_chunk_raw(nullptr, writer, 4, &code);
  check(code == 2 && chunk == nullptr, "写句柄读块是 Invalid");
  thesis_fs_close_raw(nullptr, reader);
  thesis_fs_close_raw(nullptr, writer);

  thesis_release(bytes);
  thesis_release(more);
  thesis_release(path);
}

/// 变更类：mkdir / stat / rename / remove，成功都是 -1，缺路径是 NotFound。
void stream_mutations_and_stat() {
  TempDir dir;
  const auto file = dir.path / "a.txt";
  writeRaw(file, "abc");
  const auto folder = dir.path / "d";
  void *path = textArg(file.string());
  void *dirPath = textArg(folder.string());
  void *missing = textArg((dir.path / "gone.txt").string());

  check(thesis_fs_mkdir_raw(nullptr, dirPath) == -1, "mkdir 成功");
  check(thesis_fs_mkdir_raw(nullptr, dirPath) == -1, "mkdir 已存在不是错误");

  int64_t size = -1;
  int64_t isDir = -1;
  int64_t code = 1;
  check(thesis_fs_stat_raw(nullptr, path, &size, &isDir, &code) == 1 && code == -1,
        "stat 文件成功");
  check(size == 3 && isDir == 0, "stat 给文件大小 3、不是目录");
  code = 1;
  check(thesis_fs_stat_raw(nullptr, dirPath, &size, &isDir, &code) == 1 && isDir == 1,
        "stat 目录：is_dir = true");
  code = 1;
  check(thesis_fs_stat_raw(nullptr, missing, &size, &isDir, &code) == 0 && code == 0,
        "stat 不存在是 NotFound");

  void *moved = textArg((dir.path / "b.txt").string());
  check(thesis_fs_rename_raw(nullptr, path, moved) == -1, "rename 成功");
  check(std::filesystem::exists(dir.path / "b.txt"), "改名后目标存在");
  check(thesis_fs_remove_raw(nullptr, missing) == 0, "remove 不存在是 NotFound");
  check(thesis_fs_remove_raw(nullptr, moved) == -1, "remove 成功");
  check(!std::filesystem::exists(dir.path / "b.txt"), "删除后不存在");
  check(thesis_fs_remove_raw(nullptr, dirPath) == -1, "remove 空目录成功");

  thesis_release(path);
  thesis_release(dirPath);
  thesis_release(missing);
  thesis_release(moved);
}

/// 假 `Fs` 上的流式路径：同一套原语，同一套语义，结果可确定重放。
void fake_fs_stream_roundtrip() {
  void *fs = thesis_fake_fs_new();
  void *path = textArg("f.txt");
  int64_t code = 1;
  void *reader = thesis_fs_open_raw(fs, path, 0, &code);
  check(code == 0 && reader == nullptr, "假 Fs：open_read 不存在是 NotFound");

  void *seed = thesis_bytes_from_raw("line1\nline2", 11);
  check(thesis_fake_fs_put_bytes(fs, path, seed) != nullptr, "fake_fs_bytes 放入原始字节");
  thesis_release(seed);

  code = 1;
  reader = thesis_fs_open_raw(fs, path, 0, &code);
  check(code == -1 && reader != nullptr, "假 Fs：open_read 成功");
  code = 1;
  int64_t eof = 0;
  void *line = thesis_fs_read_line_raw(fs, reader, &code, &eof);
  check(code == -1 && line != nullptr && textOf(line) == "line1", "假 Fs：读第一行");
  void *rest = thesis_fs_read_chunk_raw(fs, reader, 100, &code);
  check(code == -1 && rest != nullptr && thesis_bytes_length(rest) == 5, "假 Fs：读剩下 5 字节");
  void *handlePath = thesis_fs_handle_path(reader);
  check(handlePath != nullptr && textOf(handlePath) == "f.txt", "句柄能反查路径（错误值用）");
  thesis_fs_close_raw(fs, reader);

  code = 1;
  void *writer = thesis_fs_open_raw(fs, path, 2, &code);
  check(code == -1 && writer != nullptr, "假 Fs：open_append 成功");
  void *bang = thesis_bytes_from_raw("!", 1);
  check(thesis_fs_write_bytes_raw(fs, writer, bang) == -1, "假 Fs：write_bytes 成功");
  thesis_fs_close_raw(fs, writer);
  code = -1;
  void *whole = thesis_fs_read_raw(fs, path, &code);
  check(code == -1 && whole != nullptr && textOf(whole) == "line1\nline2!",
        "假 Fs：追加后的内容整读回来");

  code = 1;
  writer = thesis_fs_open_raw(fs, path, 1, &code);
  check(code == -1 && writer != nullptr, "假 Fs：open_write 成功");
  void *z = thesis_bytes_from_raw("z", 1);
  check(thesis_fs_write_bytes_raw(fs, writer, z) == -1, "假 Fs：覆盖写成功");
  thesis_fs_close_raw(fs, writer);
  code = -1;
  void *truncated = thesis_fs_read_raw(fs, path, &code);
  check(code == -1 && truncated != nullptr && textOf(truncated) == "z",
        "假 Fs：open_write 清空旧内容");

  check(thesis_fs_mkdir_raw(fs, textArg("d")) == -1, "假 Fs：mkdir 成功");
  check(thesis_fs_exists_raw(fs, textArg("d")) == 1, "假 Fs：目录存在");
  code = 1;
  int64_t size = -1;
  int64_t isDir = -1;
  check(thesis_fs_stat_raw(fs, textArg("d"), &size, &isDir, &code) == 1 && isDir == 1,
        "假 Fs：stat 目录");

  thesis_release(line);
  thesis_release(rest);
  thesis_release(handlePath);
  thesis_release(whole);
  thesis_release(truncated);
  thesis_release(bang);
  thesis_release(z);
  thesis_release(path);
}

/// 端到端的内存口径（见 specs/verifications/STREAM-IO.md）：
///
/// 生成 64 MB 文件，用 `fs_read_chunk` 按 4 KB 一块读完，逐块释放。度量用的是
/// 运行期自己的 `thesis_live_bytes()`（托管堆存活字节，GC 式口径里的「在堆上」），
/// 不是进程 RSS：RSS 含分块缓冲区、分配器碎片与运行时基线，噪声比信号大。
/// 断言的是**读取过程中的峰值堆增长 < 1 MB** —— 整文件读入会让它涨到 64 MB 上下。
/// 稀疏文件让 64 MB 在磁盘上不真占空间，读出来仍是 64 MB 的零。
void stream_read_chunk_does_not_buffer_whole_file() {
  if (std::getenv("THESIS_SKIP_BIG") != nullptr) {
    std::printf("  跳过 64 MB 流式用例（THESIS_SKIP_BIG）\n");
    return;
  }
  TempDir dir;
  const auto file = dir.path / "stream64.bin";
  constexpr int64_t kBytes = int64_t{64} << 20;
  std::error_code ec;
  { std::ofstream create(file, std::ios::binary); }
  std::filesystem::resize_file(file, static_cast<uintmax_t>(kBytes), ec);
  if (ec) {
    std::printf("  跳过 64 MB 流式用例（无法建稀疏文件）\n");
    return;
  }

  void *path = textArg(file.string());
  int64_t code = 1;
  void *reader = thesis_fs_open_raw(nullptr, path, 0, &code);
  check(code == -1 && reader != nullptr, "64 MB：open_read 成功");

  const uint64_t baseline = thesis_live_bytes();
  uint64_t peak = baseline;
  int64_t total = 0;
  bool eachOk = true;
  for (;;) {
    code = -1;
    void *chunk = thesis_fs_read_chunk_raw(nullptr, reader, 4096, &code);
    if (code != -1 || chunk == nullptr) {
      eachOk = false;
      break;
    }
    const uint64_t live = thesis_live_bytes();
    if (live > peak) peak = live;
    const int64_t length = thesis_bytes_length(chunk);
    total += length;
    thesis_release(chunk);
    if (length == 0) break;
  }
  check(eachOk, "64 MB：每一块都读成功");
  check(total == kBytes, "64 MB：总量精确等于文件大小");
  const uint64_t grown = peak > baseline ? peak - baseline : 0;
  check(grown < (uint64_t{1} << 20), "64 MB：读取过程中堆增长 < 1 MB（没有整文件读入）");
  std::printf("  64 MB 流式：块 4 KB，峰值堆增长 %llu 字节\n",
              static_cast<unsigned long long>(grown));
  thesis_fs_close_raw(nullptr, reader);
  thesis_release(path);
}

}  // namespace

int main() {
  bytes_hold_arbitrary_bytes();
  read_bytes_accepts_non_utf8();
  write_is_atomic_and_leaves_no_temp();
  append_creates_and_preserves();
  list_returns_sorted_basenames();
  exists_is_a_plain_bool();
  read_line_distinguishes_empty_from_end();
  one_gigabyte_file_reads_whole();
  stream_read_chunk_reaches_eof();
  stream_read_line_contract();
  stream_write_modes();
  stream_mutations_and_stat();
  fake_fs_stream_roundtrip();
  stream_read_chunk_does_not_buffer_whole_file();
  thesis_drain();
  if (failures == 0) {
    std::printf("2.3 文件与流：运行时契约通过\n");
    return 0;
  }
  std::printf("%d 处失败\n", failures);
  return 1;
}
