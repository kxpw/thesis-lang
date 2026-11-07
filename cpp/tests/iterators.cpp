#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include "thesis/toolchain.h"

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const auto dir = std::filesystem::temp_directory_path() /
      ("thesis-iterators-" + std::to_string(std::random_device{}()));
  if (!std::filesystem::create_directory(dir)) return 2;
  int failures = 0, cases = 0;
  const auto test = [&](const char *name, const std::string &source,
                        const std::string &expected, bool good = true) {
    ++cases;
    const auto file = dir / "main.ths";
    { std::ofstream out(file, std::ios::binary); out << source; if (!out.good()) { ++failures; return; } }
    const auto r = thesis::captureProcess(argv[1], {good ? "test" : "check", file.string()});
    if ((good ? r.code != 0 : r.code == 0) ||
        (r.stdoutText + r.stderrText).find(expected) == std::string::npos) {
      ++failures; std::printf("FAIL %s (%d)\n%s%s\n", name, r.code, r.stdoutText.c_str(), r.stderrText.c_str());
    }
  };
  test("List snapshot and safe next", R"THS(fn value() -> Int
  intent "Read a typed snapshot"
  example value() => 7
  let it = iter([7])
  otherwise → match next(it)
    Option.Some(x) → x
    Option.None → 0
)THS", "value() => 7");
  std::printf("%d iterator cases, %d failures\n", cases, failures);
  if (!failures) std::filesystem::remove_all(dir);
  return failures ? 1 : 0;
}
