#include "thesis/toolchain.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() / ("thesis-http-schema-" + std::to_string(nonce));
  std::filesystem::create_directory(dir);
  int failures = 0;
  const std::string declarations[] = {
      "enum HttpRequest\n  Wrong(value: Int)\n",
      "enum HttpReply\n  HttpReply(status: Text, headers: List<Text>, body: Bytes)\n",
      "enum HttpReply\n  HttpReply(status: Int, headers: List<Text>, body: Bytes)\n  Other\n",
      "enum NetError\n  Wrong\n"};
  for (size_t i = 0; i < 4; ++i) {
    const auto path = dir / (std::to_string(i) + ".ths");
    {
      std::ofstream out(path);
      out << declarations[i]
          << "fn invalid(net: Net) -> Result<Int, NetError>\n"
             "  intent \"Malformed service records must produce a diagnostic.\"\n"
             "  otherwise -> http_serve(net, \"127.0.0.1\", 0, 1, |request: HttpRequest| → HttpReply.HttpReply(200, [], text_bytes(\"ok\")))\n";
    }
    const auto result = thesis::captureProcess(argv[1], {"check", path.string(), "--error-format=short"});
    if (result.code == 0 || result.stderrText.find("error[T") == std::string::npos) {
      std::cerr << "invalid HTTP schema did not produce a stable diagnostic\n"
                << result.stdoutText << result.stderrText;
      ++failures;
    }
  }
  {
    std::ofstream module(dir / "handler_factory.ths");
    module << "pub fn make_handler() -> Fn<HttpRequest> -> HttpReply\n"
              "  intent \"Export a private nominal protocol DTO through a handler contract.\"\n"
              "  otherwise → |request: HttpRequest| → HttpReply.HttpReply(200, [], text_bytes(\"ok\"))\n";
  }
  const auto imported = dir / "imported.ths";
  {
    std::ofstream source(imported);
    source << "import handler_factory as handlers\n"
              "fn sample(net: Net) -> Result<Int, NetError>\n"
              "  intent \"Bridge the actual imported handler layouts after schema validation.\"\n"
              "  example sample(fake_net_incoming(fake_net(), \"GET / HTTP/1.1\\r\\nHost: localhost\\r\\n\\r\\n\")) => Ok(1)\n"
              "  otherwise → http_serve(net, \"127.0.0.1\", 0, 1, handlers.make_handler())\n";
  }
  const auto importedResult = thesis::captureProcess(argv[1], {"test", imported.string(), "--leak-check"});
  if (importedResult.code != 0) {
    std::cerr << "imported HTTP handler did not execute\n" << importedResult.stdoutText << importedResult.stderrText;
    ++failures;
  }
  std::filesystem::remove_all(dir);
  return failures == 0 ? 0 : 1;
}
