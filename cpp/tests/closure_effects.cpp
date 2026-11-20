#include "thesis/toolchain.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() / ("thesis-closure-effects-" + std::to_string(nonce));
  std::filesystem::create_directory(dir);
  int failures = 0;
  auto run = [&](const std::string &name, const std::string &source, bool positive, const char *diagnostic) {
    const auto path = dir / (name + ".ths");
    { std::ofstream out(path); out << source; }
    const auto result = thesis::captureProcess(argv[1], {positive ? "test" : "check", path.string(), "--error-format=short"});
    if ((result.code == 0) != positive ||
        (!positive && result.stderrText.find(diagnostic) == std::string::npos)) {
      std::cerr << "closure effect control failed: " << name << '\n'
                << result.stdoutText << result.stderrText;
      ++failures;
    }
  };
  run("own_capability",
      "fn make_reader() -> Fn<Fs> -> Result<Text, IoError>\n"
      "  intent \"An explicit callback parameter carries its own capability.\"\n"
      "  otherwise -> |store: Fs| → fs_read(store, \"value.txt\")\n"
      "fn read_value(store: Fs) -> Result<Text, IoError>\n"
      "  intent \"The pure factory returns a callback without capturing resources.\"\n"
      "  example read_value(fake_fs_file(fake_fs(), \"value.txt\", \"value\")) => Ok(\"value\")\n"
      "  let reader = make_reader()\n"
      "  otherwise -> reader(store)\n", true, "");
  run("outer_authority",
      "fn invalid(store: Fs) -> Fn<Int> -> Result<Text, IoError>\n"
      "  intent \"An unrelated outer parameter cannot authorize a pure callback.\"\n"
      "  otherwise -> |n: Int| → fs_read(fake_fs(), \"value.txt\")\n", false, "T0462");
  run("captured_capability",
      "fn invalid(store: Fs) -> Fn<Int> -> Result<Text, IoError>\n"
      "  intent \"Capabilities cannot be captured.\"\n"
      "  otherwise -> |n: Int| → fs_read(store, \"value.txt\")\n", false, "T0461");
  run("returned_capability",
      "fn invalid() -> Fn<Int> -> Fs\n"
      "  intent \"A callback cannot return capability authority.\"\n"
      "  otherwise -> |n: Int| → fake_fs()\n", false, "T0461");
  run("nested_capability",
      "fn invalid() -> Fn<List<Fs>> -> Int\n"
      "  intent \"A capability cannot be stored in a parameter container.\"\n"
      "  otherwise -> |values: List<Fs>| → 0\n", false, "T0461");
  run("callback_collection",
      "fn make_reader() -> Fn<Fs> -> Result<Text, IoError>\n"
      "  intent \"An explicit signature stores no capability value.\"\n"
      "  otherwise -> |store: Fs| → fs_read(store, \"value.txt\")\n"
      "fn readers() -> List<Fn<Fs> -> Result<Text, IoError>>\n"
      "  intent \"A list of pure environments can describe effectful callbacks.\"\n"
      "  otherwise -> [make_reader()]\n"
      "fn read_value(store: Fs) -> Result<Text, IoError>\n"
      "  intent \"Use a stored callback only with explicit authorization.\"\n"
      "  example read_value(fake_fs_file(fake_fs(), \"value.txt\", \"value\")) => Ok(\"value\")\n"
      "  let loader = match list_get(readers(), 0)\n"
      "    Option.Some(reader) -> reader\n    Option.None -> make_reader()\n"
      "  otherwise -> loader(store)\n", true, "");
  {
    std::ofstream module(dir / "lib_reader.ths");
    module << "fn make_reader() -> Fn<Fs> -> Result<Text, IoError>\n"
              "  intent \"Imported callbacks retain their module error identity.\"\n"
              "  otherwise -> |store: Fs| → fs_read(store, \"value.txt\")\n";
  }
  run("imported_capability",
      "import lib_reader as readers\n"
      "fn read_value(store: Fs) -> Result<Text, readers.IoError>\n"
      "  intent \"Keep the imported error type in the callback body.\"\n"
      "  example read_value(fake_fs_file(fake_fs(), \"value.txt\", \"value\")) => Ok(\"value\")\n"
      "  let reader = readers.make_reader()\n  otherwise -> reader(store)\n", true, "");
  run("generic_bound",
      "trait Measure\n  fn measure(self: Self) -> Int\n"
      "fn invalid<T>(x: T) -> Int\n"
      "  intent \"Closure effect scope must not discard generic trait obligations.\"\n"
      "  let read = |y: T| → Measure.measure(y)\n"
      "  otherwise -> read(x)\n", false, "T");
  run("bounded_generic",
      "trait Measure\n  fn measure(self: Self) -> Int\n"
      "impl Measure for Int\n  fn measure(self: Int) -> Int\n"
      "    intent \"Return the input integer.\"\n    otherwise -> self\n"
      "fn bounded<T: Measure>(x: T) -> Int\n"
      "  intent \"Declared generic bounds survive closure effect scopes.\"\n"
      "  let read = |y: T| → Measure.measure(y)\n  otherwise -> read(x)\n"
      "fn control() -> Int\n  intent \"Execute the bounded specialization.\"\n"
      "  example control() => 7\n  otherwise -> bounded(7)\n", true, "");
  std::filesystem::remove_all(dir);
  return failures == 0 ? 0 : 1;
}
