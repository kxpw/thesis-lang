// 数据库驱动的端到端测试（ROADMAP §9 的缺口，最小可用形状）。
//
// 覆盖的是「thesis 自己的 extern fn + ForeignHandle 能不能撑起一个真实的驱动层」：
//   ① 建表 → 插行 → 按列查 → 排序 → 计数，全部走 C 侧引擎；
//   ② 游标：一次一条、取完释放、剩余计数；
//   ③ 错误路径：表已存在、表不存在、列不存在、值解释不了，都是 Result 不是陷阱；
//   ④ 生命周期：先关表再读结果不悬空（结果在创建游标时已拷走）。
//
// 和 `ffi_handle` 的分工：那边钉句柄本身这个口子（一个字符串的内存），这边钉它在
// 一个**有状态**的 C 对象上够不够用 —— 数据库是 specs/foreign-handle-design.md §0
// 直接点名的目标场景（`sqlite3*`）。
//
// 库是 `tests/support/db_support.cpp`；例子在 `examples/db.ths`，这里把它的
// `library "..."` 换成构建产物的真实路径再跑，因为 `library` 是原样交给链接器的。

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "thesis/toolchain.h"

namespace fs = std::filesystem;

namespace {

using thesis::ProcResult;
using thesis::captureProcess;

const char *g_self = nullptr;

/// 从本测试自己的位置推库路径：build/bin/db_tests → build/lib/db_support.*
std::string supportLibrary() {
  const fs::path libDir = fs::path(g_self).parent_path().parent_path() / "lib";
#ifdef _WIN32
  const fs::path libPath = libDir / "db_support.lib";
#else
  const fs::path libPath = libDir / "libdb_support.a";
#endif
  std::error_code ec;
  if (!fs::exists(libPath, ec)) return std::string();
  return libPath.generic_string();
}

std::string readFile(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/// 把例子里的占位库名换成本次构建的真实路径。
///
/// 占位名是 `db_support`；替换必须带扩展名，因为 `library` 原样进链接器。
std::string withLibraryPath(std::string source, const std::string &library) {
  const std::string placeholder = "library \"db_support\"";
  for (size_t at = source.find(placeholder); at != std::string::npos;
       at = source.find(placeholder, at + library.size())) {
    source.replace(at, placeholder.size(), "library \"" + library + "\"");
  }
  return source;
}

std::string tempPath(const std::string &name) {
  std::error_code ec;
  const fs::path directory = fs::temp_directory_path(ec) / fs::path("thesis-db-test");
  fs::create_directories(directory, ec);
  return (directory / name).string();
}

int failures = 0;

void require(bool condition, const std::string &what) {
  if (condition) return;
  std::printf("  FAIL %s\n", what.c_str());
  ++failures;
}

}  // namespace

int main(int argc, char **argv) {
  g_self = argv[0];
  if (argc < 2) {
    std::printf("用法: db_tests <thesis 可执行文件>\n");
    return 2;
  }
  const std::string thesisBinary = argv[1];

  const std::string library = supportLibrary();
  if (library.empty()) {
    std::printf("  跳过 db：找不到 db_support 库\n");
    return 0;
  }

  const fs::path example = fs::path("tests") / "support" / "db_driver.ths";
  std::string source = readFile(example);
  if (source.empty()) {
    std::printf("  跳过 db：读不到 %s\n", example.string().c_str());
    return 0;
  }
  source = withLibraryPath(std::move(source), library);

  const std::string path = tempPath("db.ths");
  {
    std::ofstream out(path, std::ios::binary);
    out << source;
    if (!out) {
      std::printf("  跳过 db：写不了 %s\n", path.c_str());
      return 0;
    }
  }

  const thesis::ProcResult result = thesis::captureProcess(thesisBinary, {"test", path});
  std::printf("%s%s", result.stdoutText.c_str(), result.stderrText.c_str());
  require(result.code == 0, "examples/db.ths 的 example 应该全部通过");

  if (failures == 0)
    std::printf("db: 建表、插入、游标、排序、错误路径全部通过\n");
  return failures == 0 ? 0 : 1;
}