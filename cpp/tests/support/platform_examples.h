#pragma once
// 平台专有的示例：`examples/ffi.ths` 与 `examples/foreign_handle.ths` 用
// `library "msvcrt"` 包 **Windows 的** C 运行期（`_strdup` 也是 MSVC 的拼法）。
// POSIX 上同一个 C 符号在 libc 里（clang 默认就链），`_strdup` 叫 `strdup`。
// 于是这两个示例在 Linux 上跑 `thesis test` 会**在链接那一步**失败 —— 那是平台
// 差异，不是编译器/运行期的缺陷。
//
// 为了让「跑整个 examples/」这类回归在 Linux 上也有意义（而不是整条跳过），
// 这里提供两个小工具：
//   * `rewritePlatformLiterals`：只替换上面那两个平台专有的字面量；
//   * `stageExamples` / `stageSingleExample`：把示例复制到临时目录，复制时对
//     那两个文件做替换，其余字节原样。
// Windows 上 `stage*` 直接返回原始路径、不做任何复制——Windows 语义完全不变。
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace thesis_test {

/// 需要平台适配的示例文件名。
inline bool isPlatformSpecificExample(const std::filesystem::path &file) {
  const std::string name = file.filename().string();
  return name == "ffi.ths" || name == "foreign_handle.ths";
}

/// 把 MSVC 专有的两个字面量换成 POSIX 等价写法。其余内容一个字节都不动。
inline std::string rewritePlatformLiterals(std::string source) {
  const auto replaceAll = [&source](const std::string &from, const std::string &to) {
    if (from.empty()) return;
    for (size_t pos = source.find(from); pos != std::string::npos;
         pos = source.find(from, pos + to.size()))
      source.replace(pos, from.size(), to);
  };
  replaceAll("library \"msvcrt\"", "library \"c\"");
  replaceAll("symbol \"_strdup\"", "symbol \"strdup\"");
  return source;
}

inline bool copyWithRewrite(const std::filesystem::path &from,
                            const std::filesystem::path &to) {
  std::ifstream in(from, std::ios::binary);
  if (!in) return false;
  std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (isPlatformSpecificExample(from)) source = rewritePlatformLiterals(std::move(source));
  std::ofstream out(to, std::ios::binary);
  out << source;
  return static_cast<bool>(out);
}

/// 把 `source_dir` 下的 .ths 复制到 `staged`（两个 Windows 专有示例按 POSIX
/// 写法改写），返回给 `thesis test` 用的目录路径。Windows 上直接返回
/// `source_dir`，不复制、不改写。
inline std::string stageExamples(const std::filesystem::path &source_dir,
                                 const std::filesystem::path &staged) {
#ifdef _WIN32
  (void)staged;
  return source_dir.generic_string();
#else
  std::error_code ec;
  std::filesystem::remove_all(staged, ec);
  std::filesystem::create_directories(staged, ec);
  for (const auto &entry : std::filesystem::recursive_directory_iterator(source_dir, ec)) {
    if (ec) break;
    if (!entry.is_regular_file(ec)) continue;
    const auto relative = std::filesystem::relative(entry.path(), source_dir, ec);
    if (ec) break;
    const auto destination = staged / relative;
    std::filesystem::create_directories(destination.parent_path(), ec);
    if (ec) break;
    if (entry.path().extension() == ".ths") {
      copyWithRewrite(entry.path(), destination);
    } else {
      std::filesystem::copy_file(entry.path(), destination,
                                 std::filesystem::copy_options::overwrite_existing, ec);
      if (ec) break;
    }
  }
  return staged.generic_string();
#endif
}

/// 单个示例：Windows 上返回原路径；POSIX 上把改写后的副本写到 `staged_file`。
inline std::string stageSingleExample(const std::filesystem::path &source,
                                      const std::filesystem::path &staged_file) {
#ifdef _WIN32
  (void)staged_file;
  return source.generic_string();
#else
  if (!isPlatformSpecificExample(source)) return source.generic_string();
  std::error_code ec;
  std::filesystem::create_directories(staged_file.parent_path(), ec);
  if (!copyWithRewrite(source, staged_file)) return source.generic_string();
  return staged_file.generic_string();
#endif
}

}  // namespace thesis_test
