#include "test_report.h"
#include "trap.h"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

extern "C" int64_t thesis_test_only(void) noexcept {
  static const int64_t only = [] {
    const char *text = std::getenv("THESIS_EXAMPLE_INDEX");
    if (text == nullptr || *text == '\0') return int64_t{-1};
    return static_cast<int64_t>(std::strtoll(text, nullptr, 10));
  }();
  return only;
}

namespace {
[[noreturn]] void reportFailure(const char *message) noexcept {
  (void)message;
  thesis_trap("运行时内部错误", nullptr, 0, nullptr);
}
template<class F> auto boundary(F body) noexcept -> decltype(body()) {
  try { return body(); }
  catch (const std::exception &error) { reportFailure(error.what()); }
  catch (...) { reportFailure("unknown report failure"); }
}
std::string &buffer(void *sink) {
  if (!sink) reportFailure("null formatting buffer");
  return *static_cast<std::string *>(sink);
}
struct TestWriter {
  std::ofstream stream;
  int64_t count;
  int64_t next = 0;
  bool leakMode;
  bool pendingLeak = false;
  TestWriter(const char *path, int64_t total, bool leaks)
      : stream(std::filesystem::u8path(path), std::ios::binary), count(total), leakMode(leaks) {}
};
void checked(TestWriter &writer) {
  if (!writer.stream) reportFailure("cannot write example result file");
}
}

extern "C" void thesis_format_raw(void *sink, const char *text) noexcept {
  boundary([&] {
    if (!text) reportFailure("null raw formatting text");
    buffer(sink).append(text);
  });
}
// 6.4 派生：`derive Show` 的 sink 生命周期。`new` 之后同一串 `thesis_format_*`
// 往里追加；`finish` 拿走内容（拷贝成 Text）并释放 builder。中途 trap 会漏掉
// 这个 builder —— 和 example 报告路径一样，只在不正常退出时发生。
extern "C" void *thesis_format_sink_new() noexcept {
  return boundary([]() -> void * { return new std::string(); });
}
extern "C" void *thesis_format_sink_finish(void *sink) noexcept {
  return boundary([&]() -> void * {
    std::unique_ptr<std::string> owned(static_cast<std::string *>(sink));
    if (!owned) reportFailure("null formatting buffer");
    return thesis_text_from_utf8(owned->data(), static_cast<int64_t>(owned->size()));
  });
}
extern "C" void thesis_format_int(void *sink, int64_t value) noexcept {
  boundary([&] { buffer(sink).append(std::to_string(value)); });
}
extern "C" void thesis_format_quoted_bytes(void *sink, const char *bytes, int64_t length) noexcept {
  boundary([&] {
    if (length < 0 || (!bytes && length)) reportFailure("invalid formatting byte range");
    auto &out = buffer(sink);
    out.push_back('"');
    constexpr char hex[] = "0123456789abcdef";
    for (int64_t i = 0; i < length; ++i) {
      const auto byte = static_cast<unsigned char>(bytes[i]);
      switch (byte) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
          if (byte < 32) {
            out += "\\u00";
            out.push_back(hex[byte >> 4]);
            out.push_back(hex[byte & 15]);
          } else out.push_back(static_cast<char>(byte));
      }
    }
    out.push_back('"');
  });
}

namespace {
void *openReport(const char *utf8Path, int64_t count, bool leaks) noexcept {
  return boundary([&]() -> void * {
    if (!utf8Path || !*utf8Path || count < 0) reportFailure("invalid example result destination");
    auto writer = std::make_unique<TestWriter>(utf8Path, count, leaks);
    if (!writer->stream) reportFailure("cannot open example result file");
    if (thesis_test_only() >= 0) { count = 1; writer->count = 1; }
    writer->stream << "THESIS-EXAMPLES " << (leaks ? 2 : 1) << ' ' << count << '\n';
    writer->stream.flush();
    checked(*writer);
    return writer.release();
  });
}
}
extern "C" void *thesis_test_open(const char *utf8Path, int64_t count) noexcept {
  return openReport(utf8Path, count, false);
}
extern "C" void *thesis_test_open_leak(const char *utf8Path, int64_t count) noexcept {
  return openReport(utf8Path, count, true);
}
extern "C" void thesis_test_record(void *opaque, int64_t index, int64_t passed,
                                    const ThesisValueType *type, const void *actual,
                                    const void *expected) noexcept {
  boundary([&] {
    if (!opaque || !type || !type->print || !actual || !expected)
      reportFailure("invalid typed example result");
    auto &writer = *static_cast<TestWriter *>(opaque);
    if (thesis_test_only() >= 0) index = 0;
    if (writer.pendingLeak || index != writer.next || index >= writer.count || (passed != 0 && passed != 1))
      reportFailure("invalid example result order or status");
    std::string expectedText, actualText;
    type->print(expected, &expectedText);
    type->print(actual, &actualText);
    writer.stream << "R " << index << ' ' << passed << ' ' << expectedText.size()
                  << ' ' << actualText.size() << '\n';
    writer.stream.write(expectedText.data(), static_cast<std::streamsize>(expectedText.size()));
    writer.stream.write(actualText.data(), static_cast<std::streamsize>(actualText.size()));
    writer.stream.put('\n');
    writer.stream.flush();
    checked(writer);
    ++writer.next;
    writer.pendingLeak = writer.leakMode;
  });
}
extern "C" void thesis_test_leaks(void *opaque, int64_t index,
                                   int64_t beforeObjects, int64_t afterObjects,
                                   uint64_t beforeBytes, uint64_t afterBytes) noexcept {
  boundary([&] {
    if (!opaque) reportFailure("null example result writer");
    auto &writer = *static_cast<TestWriter *>(opaque);
    if (thesis_test_only() >= 0) index = 0;
    if (!writer.leakMode || !writer.pendingLeak || index != writer.next - 1 ||
        beforeObjects < 0 || afterObjects < 0)
      reportFailure("invalid example leak statistics order");
    writer.stream << "L " << index << ' ' << beforeObjects << ' ' << afterObjects
                  << ' ' << beforeBytes << ' ' << afterBytes << '\n';
    writer.stream.flush();
    checked(writer);
    writer.pendingLeak = false;
  });
}
extern "C" void thesis_test_close(void *opaque) noexcept {
  boundary([&] {
    if (!opaque) reportFailure("null example result writer");
    std::unique_ptr<TestWriter> writer(static_cast<TestWriter *>(opaque));
    if (writer->next != writer->count || writer->pendingLeak) reportFailure("incomplete example result stream");
    writer->stream << "END " << writer->count << '\n';
    writer->stream.close();
    checked(*writer);
  });
}
