#include "thesis/toolchain.h"

#include <cstdio>
#include <string>

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  int failures = 0;
  for (const char *fixture : {"resource-assign-inner.ths", "resource-assign-reader.ths",
                             "resource-assign-writer.ths", "resource-assign-result.ths"}) {
    const auto result = thesis::captureProcess(argv[1],
        {"check", "--error-format=short", std::string("tests/fixtures/") + fixture});
    if (result.code != 1 || (result.stdoutText + result.stderrText).find("T0475") == std::string::npos) {
      std::fprintf(stderr, "FAIL resource diagnostic %s: %s%s\n", fixture,
                   result.stdoutText.c_str(), result.stderrText.c_str());
      ++failures;
    }
  }
  std::printf("resource assignment diagnostics: %d failures\n", failures);
  return failures ? 1 : 0;
}
