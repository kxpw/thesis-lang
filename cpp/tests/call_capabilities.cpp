#include "thesis/toolchain.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() / ("thesis-call-effects-" + std::to_string(nonce));
  std::filesystem::create_directory(dir);
  int failures = 0;
  auto run = [&](const char *name, const std::string &source, bool allowed) {
    const auto path = dir / (std::string(name) + ".ths");
    { std::ofstream out(path); out << source; }
    const auto result = thesis::captureProcess(argv[1], {allowed ? "test" : "check", path.string(), "--error-format=short"});
    if ((result.code == 0) != allowed || (!allowed && result.stderrText.find("T0462") == std::string::npos)) {
      std::cerr << "call authorization control failed: " << name << '\n'
                << result.stdoutText << result.stderrText;
      ++failures;
    }
  };
  const std::string generate =
      "fn generate(permit: Foreign) -> Int\n  intent \"The capability is part of the contract.\"\n  otherwise → 1\n";
  run("stored", "fn invalid() -> Int\n  intent \"Fake values are not authority.\"\n"
      "  let gen = |permit: Foreign| → 1\n  otherwise → gen(fake_foreign())\n", false);
  run("immediate", "fn invalid() -> Int\n  intent \"Immediate calls need the same permission.\"\n"
      "  otherwise → (|permit: Foreign| → 1)(fake_foreign())\n", false);
  run("ordinary", generate + "fn invalid() -> Int\n  intent \"Wrapper functions cannot hide permission.\"\n"
      "  otherwise → generate(fake_foreign())\n", false);
  const std::string generic = "fn generate<T>(permit: Foreign, value: T) -> T\n"
      "  intent \"Generic payloads do not change the capability contract.\"\n  otherwise → value\n";
  run("generic", generic + "fn invalid() -> Int\n  intent \"Specialized calls check permission.\"\n"
      "  otherwise → generate(fake_foreign(), 1)\n", false);
  run("unused_generic", generate + "fn invalid<T>(value: T) -> Int\n"
      "  intent \"Unused declarations are still checked.\"\n  otherwise → generate(fake_foreign())\n", false);
  run("unused_stored", "fn invalid<T>(value: T) -> Int\n"
      "  intent \"A symbolic closure retains its capability contract.\"\n"
      "  let gen = |permit: Foreign| → 1\n  otherwise → gen(fake_foreign())\n", false);
  run("substituted_generic", "fn generate<T>(value: T) -> Int\n  intent \"Only pass through.\"\n  otherwise → 1\n"
      "fn invalid<U>(value: U) -> Int\n  intent \"Concrete capabilities cannot hide in a type variable.\"\n"
      "  otherwise → generate(fake_foreign())\n", false);
  run("executor", "fn execute(gen: Fn<Foreign> -> Int) -> Int\n"
      "  intent \"Receiving a callback is not permission to execute it.\"\n"
      "  otherwise → gen(fake_foreign())\n", false);
  run("defaulted", "fn generate(permit: Foreign = fake_foreign()) -> Int\n"
      "  intent \"A default capability cannot grant authority.\"\n  otherwise → 1\n"
      "fn invalid() -> Int\n  intent \"Omitted arguments keep their contract.\"\n  otherwise → generate()\n", false);
  const std::string tlsFsBody =
      "  let result = http_serve_tls_with_fs(net, fs, text_bytes(\"pem\"), text_bytes(\"key\"), "
      "\"127.0.0.1\", 0, 1, |files: Fs, request: HttpRequest| → "
      "HttpReply.HttpReply(200, [], text_bytes(\"ok\")))\n  otherwise → ()\n";
  run("unused_tls_fs", "fn invalid<T>(net: Net, value: T) -> Unit\n"
      "  intent \"TLS cannot hide the second capability in an unused declaration.\"\n"
      "  let fs = fake_fs()\n" + tlsFsBody, false);
  run("authorized_unused_tls_fs", "fn valid<T>(net: Net, fs: Fs, value: T) -> Unit\n"
      "  intent \"An explicit filesystem contract permits TLS handler injection.\"\n" + tlsFsBody, true);
  {
    std::ofstream module(dir / "factory.ths");
    module << "fn make() -> Fn<Foreign> -> Int\n  intent \"Factory creates code, not authority.\"\n"
              "  otherwise → |permit: Foreign| → 1\n";
  }
  run("module", "import factory as callbacks\nfn invalid() -> Int\n  intent \"Module factories do not grant authority.\"\n"
      "  let gen = callbacks.make()\n  otherwise → gen(fake_foreign())\n", false);
  run("authorized", generate +
      "fn allowed(access: Foreign) -> Int\n  intent \"Explicit authorization propagates through every boundary.\"\n"
      "  example allowed(fake_foreign()) => 1\n"
      "  let gen = |permit: Foreign| → generate(permit)\n  otherwise → gen(access)\n", true);
  run("authorized_generic", generic +
      "fn allowed(access: Foreign) -> Int\n  intent \"Keep the explicit generic permission.\"\n"
      "  example allowed(fake_foreign()) => 1\n  otherwise → generate(access, 1)\n", true);
  run("authorized_module", "import factory as callbacks\nfn allowed(access: Foreign) -> Int\n"
      "  intent \"The caller grants the imported callback permission.\"\n"
      "  example allowed(fake_foreign()) => 1\n  let gen = callbacks.make()\n  otherwise → gen(access)\n", true);
  run("example_driver", "fn allowed(access: Foreign) -> Int\n"
      "  intent \"The example driver can supply fake capabilities to an authorized signature.\"\n"
      "  example allowed(fake_foreign()) => 1\n  otherwise → 1\n", true);
  run("main_authority", generate + "fn main(access: Foreign) -> Unit\n"
      "  intent \"Main receives the capability and passes it explicitly.\"\n"
      "  let value = generate(access)\n  otherwise → ()\n", true);
  std::filesystem::remove_all(dir);
  return failures == 0 ? 0 : 1;
}
