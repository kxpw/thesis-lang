#include "thesis/examples.h"

#include <charconv>
#include <cstdint>
#include <utility>
#include <istream>
#include <limits>
#include <string>

#include "thesis/error.h"

namespace thesis {

std::vector<ExampleSpec> collectExampleSpecs(const Program &program) {
  std::vector<ExampleSpec> examples;
  auto append = [&](const FnDecl &owner) {
    for (const auto &example : owner.examples)
      examples.push_back({&example.call, &example.expected, &owner});
  };
  for (const auto &declaration : program.decls) {
    if (declaration.kind == Decl::Fn && declaration.fn.genericOrigin.empty()) append(declaration.fn);
    if (declaration.kind == Decl::Implementation)
      for (const auto &method : declaration.implementation.methods) append(method);
  }
  return examples;
}

namespace {
[[noreturn]] void invalidReport(const std::string &detail) {
  throw ThesisError("测试结果通道无效：" + detail)
      .withHint("测试结果与程序输出使用独立通道；请保留临时目录中的结果文件并报告编译器问题");
}
std::vector<std::string> fields(const std::string &line) {
  std::vector<std::string> out;
  size_t begin = 0;
  while (begin <= line.size()) {
    const size_t end = line.find(' ', begin);
    const auto field = line.substr(begin, end == std::string::npos ? end : end - begin);
    if (field.empty()) invalidReport("空的记录字段");
    out.push_back(field);
    if (end == std::string::npos) break;
    begin = end + 1;
  }
  return out;
}
uint64_t number(const std::string &field) {
  uint64_t value = 0;
  const auto result = std::from_chars(field.data(), field.data() + field.size(), value);
  if (result.ec != std::errc{} || result.ptr != field.data() + field.size())
    invalidReport("非法的数字字段");
  return value;
}
std::string line(std::istream &input) {
  std::string value;
  char byte;
  while (input.get(byte)) {
    if (byte == '\n') return value;
    if (value.size() == 256) invalidReport("记录头过长");
    value.push_back(byte);
  }
  invalidReport("记录被截断");
}
std::string bytes(std::istream &input, uint64_t length) {
  // Reports are internal compiler artifacts; bound allocation before trusting a length.
  constexpr uint64_t limit = 64 * 1024 * 1024;
  if (length > limit || length > static_cast<uint64_t>(std::numeric_limits<std::streamsize>::max()))
    invalidReport("单个显示值超过 64 MiB");
  std::string value(static_cast<size_t>(length), '\0');
  if (length && !input.read(value.data(), static_cast<std::streamsize>(length)))
    invalidReport("值的字节数少于记录长度");
  return value;
}
}  // namespace

std::vector<ExampleResult> readExampleReport(std::istream &input, size_t expectedCount,
                                            bool requireLeakCheck) {
  const auto header = fields(line(input));
  const std::string version = requireLeakCheck ? "2" : "1";
  if (header.size() != 3 || header[0] != "THESIS-EXAMPLES" || header[1] != version ||
      number(header[2]) != expectedCount) invalidReport("版本或用例数量不匹配");
  std::vector<ExampleResult> results;
  results.reserve(expectedCount);
  for (size_t index = 0; index < expectedCount; ++index) {
    const auto record = fields(line(input));
    if (record.size() != 5 || record[0] != "R" || number(record[1]) != index)
      invalidReport("用例编号重复、缺失或顺序不正确");
    const uint64_t status = number(record[2]);
    if (status > 1) invalidReport("比较状态只能是 0 或 1");
    ExampleResult result;
    result.passed = status == 1;
    result.expected = bytes(input, number(record[3]));
    result.actual = bytes(input, number(record[4]));
    if (input.get() != '\n') invalidReport("值记录缺少终止符");
    if (requireLeakCheck) {
      const auto stats = fields(line(input));
      if (stats.size() != 6 || stats[0] != "L" || number(stats[1]) != index)
        invalidReport("内存统计缺失、重复或用例编号不正确");
      const auto before = number(stats[2]), after = number(stats[3]);
      if (before > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
          after > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
        invalidReport("内存对象计数溢出");
      result.leakChecked = true;
      result.objectsBefore = static_cast<int64_t>(before);
      result.objectsAfter = static_cast<int64_t>(after);
      result.bytesBefore = number(stats[4]);
      result.bytesAfter = number(stats[5]);
    }
    results.push_back(std::move(result));
  }
  const auto footer = fields(line(input));
  if (footer.size() != 2 || footer[0] != "END" || number(footer[1]) != expectedCount)
    invalidReport("缺少完整结束记录");
  if (input.peek() != std::char_traits<char>::eof()) invalidReport("结束记录后有额外数据");
  return results;
}

}  // namespace thesis
