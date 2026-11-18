// ROADMAP 7.5 的端到端验收：`DataFrame` / CSV / 分组汇总。
//
// 三条验收（ROADMAP-DETAIL §8）在这里落成可执行的断言：
//   ① 读写 CSV 的往返一致（`csv_parse(csv_text(frame)) == Ok(frame)`）
//   ② 分组汇总在**大文件**上跑得动，并且两条实现路径给出同一个答案
//   ③ Arrow / Parquet **未接** —— 如实断言它没接，而不是让它悄悄漏掉
//
// 结构照 `tests/numeric.cpp`：跑真的 `thesis.exe`，断言退出码和输出。
// 需要文件的地方（非 UTF-8、十万行规模的扫描）用临时目录，跑完删掉。
//
// 为什么非 UTF-8 与十万行那两条要**生成**一个程序：语言里造不出非法 UTF-8 的
// `Bytes`（`text_bytes` 只收合法 `Text`），也造不出 20 MB 的字面量。所以测试把
// `examples/tabular.ths` 拼上一小段 `main` 写进临时文件，再用真 `Fs` 读真的文件。

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

namespace fs = std::filesystem;

namespace {

int failures = 0;
std::string executable;

void require(bool condition, const std::string &message) {
  if (!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL %s\n", message.c_str());
  }
}

bool contains(const std::string &text, const std::string &part) {
  return text.find(part) != std::string::npos;
}

thesis::ProcResult run(const std::vector<std::string> &arguments) {
  return thesis::captureProcess(executable, arguments);
}

/// 临时目录，析构时删掉（照 `tests/package.cpp` 的 Scratch）。
struct Scratch {
  fs::path path;
  Scratch() {
    std::error_code ec;
    for (int attempt = 0; attempt < 64; ++attempt) {
      path = fs::temp_directory_path(ec) /
             ("thesis-tabular-" + std::to_string(std::random_device{}()) + "-" +
              std::to_string(attempt));
      if (fs::create_directory(path, ec)) return;
    }
    std::fprintf(stderr, "无法建立临时目录\n");
    std::exit(2);
  }
  ~Scratch() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string readFile(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
}

void writeFile(const fs::path &path, const std::string &bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

/// 把库和一段 `main` 拼成一个完整程序，写进临时目录（单文件 = 既是库也是示例）。
fs::path program(const Scratch &scratch, const std::string &name, const std::string &tail) {
  const fs::path target = scratch.path / (name + ".ths");
  writeFile(target, readFile("../examples/tabular.ths") + "\n" + tail);
  return target;
}

/// 从 `thesis test` 的输出里读出「N 个例子通过」的 N。
long exampleCount(const std::string &text) {
  const std::string marker = " 个例子通过";
  const size_t at = text.find(marker);
  if (at == std::string::npos) return -1;
  size_t begin = at;
  while (begin > 0 && text[begin - 1] >= '0' && text[begin - 1] <= '9') --begin;
  if (begin == at) return -1;
  return std::strtol(text.substr(begin, at - begin).c_str(), nullptr, 10);
}

/// 跑 example 文件：全过、没有内存不平衡、例子数不少于 expected（只增不减）。
void exampleFilePasses(const std::string &file, long minimum, std::string *output) {
  const thesis::ProcResult tested = run({"test", "--leak-check", file});
  require(tested.code == 0, file + ": test failed\n" + tested.stderrText + tested.stdoutText);
  require(contains(tested.stdoutText, "0 个不平衡"),
          file + ": memory baseline not restored\n" + tested.stdoutText);
  const long count = exampleCount(tested.stdoutText);
  require(count >= minimum,
          file + ": only " + std::to_string(count) + " examples, expected at least " +
              std::to_string(minimum) + "\n" + tested.stdoutText);
  if (output) *output = tested.stdoutText;
}

/* ------------------------------------------------------------------ */
/* ① CSV 往返一致                                                      */
/* ------------------------------------------------------------------ */

void csvRoundTrip() {
  std::string output;
  exampleFilePasses("../examples/tabular.ths", 240, &output);
  for (const char *expected : {
           // 往返：空表、空字段、逗号、引号、换行
           "csv_round_trip(DataFrame.Frame([], [])) => true",
           "csv_round_trip(DataFrame.Frame([\"a\", \"b\"], [Column.Texts([\"1\", \"\"]), Column.Texts([\"\", \"x\"])])) => true",
           "csv_round_trip(DataFrame.Frame([\"a\"], [Column.Texts([\"1,2\", \"3\\\"4\", \"5\\n6\", \"\"])])) => true",
           // 文本侧：写→读→写 逐字节相同
           "csv_idempotent(text_bytes(\"a,b\\n1,2\\n\")) => true",
           "csv_idempotent_crlf() => true",
           // 三种行尾、BOM、单独的 CR
           "csv_parse_bom() => true",
           "csv_parse_crlf() => true",
           "csv_parse_cr_only() => true",
           // 边界规则的错误渲染
           "error_of_parse(text_bytes(\"a,b\\n1,2\\n\")) => \"ok\"",
           "error_of_parse(text_bytes(\"\\\"a\")) => \"第 0 个字节开始的引号没有闭合\"",
           "error_of_parse(text_bytes(\"a,b\\n1\\n\")) => \"第 1 行的列数不齐：表头有 2 列，这一行 1 列\"",
       })
    require(contains(output, expected),
            std::string("missing CSV behavior: ") + expected + "\n" + output);
}

/* ------------------------------------------------------------------ */
/* ② 分组汇总：三种聚合 × 两种数值类型，两条路径同一个答案             */
/* ------------------------------------------------------------------ */

void grouping() {
  std::string output;
  exampleFilePasses("../examples/tabular.ths", 240, &output);
  for (const char *expected : {
           // 表上：求和 / 最大 / 最小，Decimal
           "case_sum_decimal() => [\"east=30.0000\", \"west=5.0000\"]",
           "case_max_decimal() => [\"east=20.0000\", \"west=5.0000\"]",
           "case_min_decimal() => [\"east=10.0000\", \"west=5.0000\"]",
           // 表上：Int
           "case_sum_int() => [\"east=30\", \"west=5\"]",
           "case_max_int() => [\"east=20\", \"west=5\"]",
           "case_min_int() => [\"east=10\", \"west=5\"]",
           // 计数
           "case_count() => [\"east=2\", \"west=1\"]",
           // CSV → 提升 → 聚合 的完整路
           "case_promote_then_group() => [\"east=30.0000\", \"west=5.0000\"]",
           // 扫描路径的三种聚合
           "scan_cases() => [\"east=30.0000|west=5.0000\", \"east=20.0000|west=5.0000\", \"east=2|west=1\"]",
           // **两条路必须给出同一个答案**（这是「大文件走快路不改答案」的证明）
           "paths_agree_decimal() => true",
           "paths_agree_int() => true",
           "paths_agree_max() => true",
           "paths_agree_count() => true",
           // 字节解析与文本解析逐位一致
           "decimal_paths_agree() => true",
           "int_paths_agree() => true",
           // 坏输入要报出来，不跳过
           "scan_rejects_ragged() => true",
           "scan_rejects_bad_cell() => true",
           "case_bad_column() => true",
           "case_bad_cell() => true",
       })
    require(contains(output, expected),
            std::string("missing grouping behavior: ") + expected + "\n" + output);
}

/* ------------------------------------------------------------------ */
/* ③ Arrow / Parquet 未接 —— 断言「没接」，不是让它漏掉                */
/* ------------------------------------------------------------------ */

void parquetIsExplicitlyNotDone() {
  std::string output;
  exampleFilePasses("../examples/tabular.ths", 240, &output);
  require(contains(output, "parquet_available() => false"),
          "parquet_available 必须恒为 false（Arrow/Parquet 未接）\n" + output);
  require(contains(output, "tabular_formats() => [\"csv\"]"),
          "tabular_formats 必须只列 csv\n" + output);
}

/* ------------------------------------------------------------------ */
/* 非 UTF-8：语言里造不出来，只能读真文件                              */
/* ------------------------------------------------------------------ */

void nonUtf8IsReported() {
  Scratch scratch;
  // "r,v\n east,<0xFF>\n" —— 0xFF 在下标 9
  std::string bytes = "r,v\neast,";
  bytes.push_back(static_cast<char>(0xFF));
  bytes.push_back('\n');
  const fs::path bad = scratch.path / "bad.csv";
  writeFile(bad, bytes);
  const fs::path source = program(scratch, "nonutf8", R"(
fn main(out: Console, args: List<Text>, fs: Fs) -> Unit
  intent "读一个文件、解析它、把错误渲染出来。"
  otherwise → probe(out, args, fs)

fn probe(out: Console, args: List<Text>, fs: Fs) -> Unit
  intent "读、解析、打印一行结论。"
  otherwise → match list_get(args, 0)
    Option.None → println(out, "noargs")
    Option.Some(path) → match fs_read_bytes(fs, path)
      Result.Err(cause) → println(out, "read-failed")
      Result.Ok(src) → println(out, error_of_parse(src))
)");
  const thesis::ProcResult result = run({"run", source.string(), bad.string()});
  require(result.code == 0, "non-UTF-8 程序没跑完\n" + result.stderrText);
  require(contains(result.stdoutText, "不是合法的 UTF-8"),
          "非法 UTF-8 没有被报出来\n" + result.stdoutText);
  require(contains(result.stdoutText, "第 9 个字节"),
          "非法 UTF-8 的位置不对（应当是第 9 个字节）\n" + result.stdoutText);
}

/* ------------------------------------------------------------------ */
/* 十万行规模的扫描：与 C++ 算出来的期望值逐个桶对                      */
/* ------------------------------------------------------------------ */

/// 生成一份确定性 CSV，并算出期望的「求和 + 计数」。
std::string buildCsvAndExpectation(const fs::path &target, int rows, std::string *counts) {
  static const char *regions[] = {"Beijing", "Shanghai", "Guangzhou", "Shenzhen",
                                  "Chengdu", "Hangzhou", "Wuhan", "Xian"};
  constexpr int regionCount = 8;
  std::int64_t cents[regionCount] = {0, 0, 0, 0, 0, 0, 0, 0};
  std::int64_t seen[regionCount] = {0, 0, 0, 0, 0, 0, 0, 0};
  std::mt19937 random(20261118u);
  std::uniform_int_distribution<int> whole(1, 9999);
  std::uniform_int_distribution<int> fraction(0, 99);
  std::string body = "id,region,note,amount\r\n";
  for (int i = 0; i < rows; ++i) {
    const int r = i % regionCount;
    const int amount = whole(random);
    const int frac = fraction(random);
    body += std::to_string(i) + "," + regions[r] + ",n" + std::to_string(i) + "," +
            std::to_string(amount) + "." + (frac < 10 ? "0" : "") + std::to_string(frac) + "\r\n";
    cents[r] += static_cast<std::int64_t>(amount) * 100 + frac;
    ++seen[r];
  }
  writeFile(target, body);
  // 期望值：`text_from_decimal` 永远 4 位小数。金额 `123.45` 的 Decimal 未缩放值是
  // `1234500`，也就是「分」再乘 100；所以 cents 要先乘 100 才是未缩放值。
  // 用定长格式拼出来就能逐字节比。
  std::string sums;
  std::string seenText;
  for (int r = 0; r < regionCount; ++r) {
    const std::int64_t unscaled = cents[r] * 100;
    const std::int64_t digits = unscaled / 10000;
    const std::int64_t rest = unscaled % 10000;
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%lld.%04lld", static_cast<long long>(digits),
                  static_cast<long long>(rest));
    if (!sums.empty()) sums += "|";
    if (!seenText.empty()) seenText += "|";
    sums += std::string(regions[r]) + "=" + buffer;
    seenText += std::string(regions[r]) + "=" + std::to_string(seen[r]);
  }
  *counts = seenText;
  return sums;
}

void manyRowsAgree() {
  Scratch scratch;
  const fs::path csv = scratch.path / "many.csv";
  std::string expectedCounts;
  const std::string expectedSums = buildCsvAndExpectation(csv, 200000, &expectedCounts);
  const fs::path source = program(scratch, "manyrows", R"(
fn main(out: Console, args: List<Text>, fs: Fs) -> Unit
  intent "扫描一份 CSV：按 region 对 amount 求和，并计数。"
  otherwise → probe(out, args, fs)

fn probe(out: Console, args: List<Text>, fs: Fs) -> Unit
  intent "读文件、两条扫描、打印一行。"
  otherwise → match list_get(args, 0)
    Option.None → println(out, "noargs")
    Option.Some(path) → match fs_read_bytes(fs, path)
      Result.Err(cause) → println(out, "read-failed")
      Result.Ok(src) → report(out, src)

fn report(out: Console, src: Bytes) -> Unit
  intent "一行输出：求和 ; 计数。"
  otherwise → match scan_table_decimal(src, 1, 3, 0)
    Result.Err(cause) → println(out, error_text(cause))
    Result.Ok(sums) → match scan_table_count(src, 1)
      Result.Err(cause) → println(out, error_text(cause))
      Result.Ok(counts) → println(out, show(sums, counts))

fn show(sums: Map<Text, Decimal>, counts: Map<Text, Int>) -> Text
  intent "把两个结果连成一行。"
  otherwise → join_text(groups_decimal_text(sums)) + " ; " + join_text(groups_int_text(counts))
)");
  const thesis::ProcResult result = run({"run", source.string(), csv.string()});
  require(result.code == 0, "十万行扫描没跑完\n" + result.stderrText);
  const std::string expected = expectedSums + " ; " + expectedCounts;
  require(contains(result.stdoutText, expected),
          "十万行扫描的结果与 C++ 的期望不一致\n  期望: " + expected +
              "\n  实际: " + result.stdoutText);
}

/* ------------------------------------------------------------------ */
/* ①/② 的可缩放实测：设了 THESIS_TABULAR_BENCH 就跑那个文件            */
/* ------------------------------------------------------------------ */

void optionalBigFile() {
  const char *path = std::getenv("THESIS_TABULAR_BENCH");
  if (!path || !*path) {
    std::printf("tabular: 跳过 1 GB 实测（设 THESIS_TABULAR_BENCH=<csv 路径> 可跑）\n");
    return;
  }
  require(fs::exists(path), std::string("THESIS_TABULAR_BENCH 指向的文件不存在: ") + path);
  const fs::path csv = fs::path(path);
  Scratch scratch;
  const fs::path source = program(scratch, "bigfile", R"(
fn main(out: Console, args: List<Text>, fs: Fs) -> Unit
  intent "对一个 CSV 按 region 分组求和。"
  otherwise → probe(out, args, fs)

fn probe(out: Console, args: List<Text>, fs: Fs) -> Unit
  intent "读、扫、打印桶数与总和。"
  otherwise → match list_get(args, 0)
    Option.None → println(out, "noargs")
    Option.Some(path) → match fs_read_bytes(fs, path)
      Result.Err(cause) → println(out, "read-failed")
      Result.Ok(src) → report(out, src)

fn report(out: Console, src: Bytes) -> Unit
  intent "扫描并打印。"
  otherwise → match scan_table_decimal(src, 1, 3, 0)
    Result.Err(cause) → println(out, error_text(cause))
    Result.Ok(found) → println(out, text_from_int(len(found)) + " groups; " + join_text(groups_decimal_text(found)))
)");
  const thesis::ProcResult result = run({"run", source.string(), csv.string()});
  require(result.code == 0, "大文件扫描失败\n" + result.stderrText + result.stdoutText);
  require(contains(result.stdoutText, "8 groups"),
          "大文件扫描的桶数不对\n" + result.stdoutText);
  std::printf("tabular: 大文件实测（%s）通过\n", path);
}

/* ------------------------------------------------------------------ */
/* 文档与实现的对照                                                    */
/* ------------------------------------------------------------------ */

void documentation() {
  const std::string doc = readFile("docs/tabular.md");
  require(!doc.empty(), "docs/tabular.md 不存在");
  for (const char *name : {"csv_parse", "csv_text", "frame_promote_decimal", "frame_promote_int",
                           "frame_group_count", "frame_group_decimal", "frame_group_int",
                           "scan_table_decimal", "scan_table_int", "scan_table_count",
                           "column_to_decimals", "column_to_ints", "error_text",
                           "parquet_available", "group_decimal", "group_int", "group_count"})
    require(contains(doc, name), std::string("docs/tabular.md 没有提到 ") + name);
  // 「未接」这件事必须在文档里说得清楚，否则读者会以为 Arrow/Parquet 已经接了。
  require(contains(doc, "Parquet"), "docs/tabular.md 必须说明 Parquet 的位置");
  require(contains(doc, "未接") || contains(doc, "未实现"),
          "docs/tabular.md 必须明确 Parquet 未接");
  require(contains(doc, "Arrow"), "docs/tabular.md 必须说明 Arrow 的位置");
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: tabular_tests <thesis executable>\n");
    return 2;
  }
  executable = fs::absolute(argv[1]).string();
  try {
    csvRoundTrip();
    grouping();
    parquetIsExplicitlyNotDone();
    nonUtf8IsReported();
    manyRowsAgree();
    optionalBigFile();
    documentation();
  } catch (const std::exception &error) {
    require(false, std::string("tabular acceptance threw: ") + error.what());
  }
  std::printf("tabular acceptance: %d failures\n", failures);
  return failures ? 1 : 0;
}
