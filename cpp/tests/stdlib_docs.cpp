// 工作包 5.4 的覆盖门：标准库参考必须覆盖编译器认识的每一个内建。
//
// 三件事在这里核对，任何一件不成立都退出非 0：
//   1. 编译器侧的名单（`thesis::builtinNames()`，合并 imports / numeric /
//      collections 三张表）与 `docs/stdlib/builtins.json` 一一对应：每个名字要么
//      有且只有一条正文，要么在显式排除表里（带理由）。两边都不在 = 漏了；
//      两边都在 = 自相矛盾；一条重复 = 生成页会重复。
//   2. 每条正文有非空 intent、可解析的签名、至少一条 `调用 => 期望`；能力必须是
//      六种之一（或 null）。`builtins.md` 覆盖每一个收到的名字。
//   3. 把每条 example 放进一个合成的 `.ths` 里：先 `check`，再 `test`。
//      能力函数在 example 里传 `fake_*`，纯函数直接调用。这样文档里的期望值
//      不是抄来的，是跑出来的。
//
// `fs_read_bytes` 有一条 probe 覆盖：`Result<Bytes, E>` 的 example 期望值会让
// 当前编译器的 `check` 段错误（已记在 specs/verifications/PHASE-5.4.md）。
// probe 用 `match` 把同一个调用折成 Bool，文档侧的 `调用 => 期望` 保持原样。
// 这是**已知编译器缺陷**的绕行，不是把这一条静默漏掉。
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "lsp/json.h"
#include "thesis/imports.h"
#include "thesis/toolchain.h"

namespace fs = std::filesystem;
using thesis::ProcResult;
using thesis::captureProcess;
using thesis::lsp::Json;

namespace {

int failures = 0;

void fail(const std::string &message) {
  ++failures;
  std::printf("FAIL %s\n", message.c_str());
}

std::string readFile(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string quote(const std::string &text) {
  std::string out;
  for (const char c : text) {
    if (c == '"' || c == '\\') out.push_back('\\');
    if (c == '\n') {
      out.push_back(' ');
      continue;
    }
    out.push_back(c);
  }
  return out;
}

std::string pad3(size_t value) {
  const std::string digits = std::to_string(value);
  return std::string(digits.size() >= 3 ? 0 : 3 - digits.size(), '0') + digits;
}

const std::map<std::string, std::string> &capabilityParameters() {
  static const std::map<std::string, std::string> names = {
      {"Console", "out"}, {"Fs", "fs"},  {"Env", "env"},
      {"Clock", "clock"}, {"Process", "proc"}, {"Net", "net"}, {"Foreign", "ffi"}};
  return names;
}

std::string defaultFake(const std::string &capability) {
  if (capability == "Console") return "fake_console()";
  if (capability == "Fs") return "fake_fs()";
  if (capability == "Env") return "fake_env()";
  if (capability == "Clock") return "fake_clock(0)";
  if (capability == "Net") return "fake_net()";
  if (capability == "Foreign") return "fake_foreign()";
  return "fake_process()";
}

std::string asString(const Json &value, const char *what, const std::string &where) {
  if (!value.isString() || value.text.empty()) {
    fail(where + " 的 " + what + " 必须是非空字符串");
    return {};
  }
  return value.text;
}

std::string returnTypeOf(const std::string &signature, const std::string &where) {
  const size_t arrow = signature.rfind(" -> ");
  if (arrow == std::string::npos) {
    fail(where + " 的签名里没有 ` -> `：" + signature);
    return "Unit";
  }
  return signature.substr(arrow + 4);
}

std::vector<std::string> capabilitiesOf(const Json &entry) {
  std::vector<std::string> result;
  if (entry["capabilities"].isArray()) {
    for (const auto &capability : entry["capabilities"].items)
      if (capability.isString()) result.push_back(capability.text);
  } else if (entry["capability"].isString() && !entry["capability"].text.empty()) {
    result.push_back(entry["capability"].text);
  }
  return result;
}

/// 生成一份合成程序：每个 example 一个 probe 函数。
/// `prelude` 是 builtins.json 顶层的可选声明块（例如 `enum Point derive Json`），
/// 给需要用户类型的内建（`json_decode`）用。
std::string synthesize(const std::vector<std::pair<std::string, const Json *>> &entries,
                       const std::string &prelude) {
  std::ostringstream out;
  out << "enum BigIntError\n  DivideByZero\n\n";
  if (!prelude.empty()) out << prelude << "\n";
  size_t probe = 0;
  for (const auto &[name, entry] : entries) {
    const auto capabilities = capabilitiesOf(*entry);
    std::string params;
    for (const auto &capability : capabilities) {
      const auto parameter = capabilityParameters().find(capability);
      if (parameter == capabilityParameters().end()) continue;
      if (!params.empty()) params += ", ";
      params += parameter->second + ": " + capability;
    }
    const std::string signature = (*entry)["signature"].text;
    const std::string declared = (*entry)["example_type"].isString() ? (*entry)["example_type"].text : "";
    for (const Json &example : (*entry)["examples"].items) {
      const Json &probeOverrides = example["probe"];
      const std::string type = probeOverrides["type"].isString()
                                   ? probeOverrides["type"].text
                                   : (declared.empty() ? returnTypeOf(signature, name) : declared);
      std::string fake;
      for (size_t i = 0; i < capabilities.size(); ++i) {
        if (!fake.empty()) fake += ", ";
        if (example["fake_args"].isArray() && i < example["fake_args"].items.size())
          fake += example["fake_args"].items[i].text;
        else if (i == 0 && example["fake"].isString()) fake += example["fake"].text;
        else fake += defaultFake(capabilities[i]);
      }
      const std::string call =
          "probe_" + pad3(probe) + "(" + fake + ")";
      const std::string expected = probeOverrides["expected"].isString()
                                       ? probeOverrides["expected"].text
                                       : example["expected"].text;
      const std::string body = probeOverrides["body"].isString() ? probeOverrides["body"].text
                                                                 : example["call"].text;
      out << "fn probe_" << pad3(probe) << "(" << params << ") -> " << type << "\n";
      out << "  intent \"builtins 示例：" << quote(name) << "。\"\n";
      out << "  example " << call << " => " << expected << "\n";
      std::istringstream rows(body);
      std::string row;
      bool first = true;
      while (std::getline(rows, row)) {
        if (first) {
          out << "  otherwise → " << row << "\n";
          first = false;
        } else {
          out << "    " << row << "\n";
        }
      }
      if (first) out << "  otherwise → ()\n";
      out << "\n";
      ++probe;
    }
  }
  return out.str();
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::printf("用法: stdlib_docs_tests <thesis 可执行文件>\n");
    return 2;
  }
  const std::string exe = argv[1];
  const fs::path repo = fs::current_path().parent_path();  // ctest 的 cwd 是 cpp/
  const fs::path jsonPath = repo / "docs" / "stdlib" / "builtins.json";
  const fs::path pagePath = repo / "docs" / "stdlib" / "builtins.md";

  Json root;
  try {
    root = thesis::lsp::parseJson(readFile(jsonPath));
  } catch (const thesis::lsp::JsonError &error) {
    std::printf("FAIL 读不了 %s：%s（偏移 %zu）\n", jsonPath.string().c_str(),
                error.message.c_str(), error.at);
    return 1;
  }
  if (!root.isObject() || !root["builtins"].isArray() || !root["excluded"].isArray()) {
    std::printf("FAIL builtins.json 顶层必须是 {builtins: [...], excluded: [...]}\n");
    return 1;
  }

  const std::vector<std::string> compilerNames = thesis::builtinNames();
  const std::set<std::string> known(compilerNames.begin(), compilerNames.end());
  std::map<std::string, int> documented;
  std::map<std::string, int> excluded;
  std::vector<std::pair<std::string, const Json *>> entries;

  for (const Json &entry : root["builtins"].items) {
    const std::string name = asString(entry["name"], "name", "builtins[]");
    if (name.empty()) continue;
    ++documented[name];
    entries.emplace_back(name, &entry);
    if (!known.count(name)) fail("builtins.json 里有编译器不认识的名字 " + name);
    asString(entry["signature"], "signature", name);
    asString(entry["intent"], "intent", name);
    if (!entry["examples"].isArray() || entry["examples"].items.empty())
      fail(name + " 没有 example");
    for (const Json &example : entry["examples"].items) {
      asString(example["call"], "call", name);
      asString(example["expected"], "expected", name);
      const Json &probe = example["probe"];
      if (!probe.isNull()) {
        asString(probe["type"], "probe.type", name);
        asString(probe["expected"], "probe.expected", name);
        asString(probe["body"], "probe.body", name);
      }
    }
    for (const auto &capability : capabilitiesOf(entry))
      if (!capabilityParameters().count(capability))
        fail(name + " 的 capability 不在能力表中：" + capability);
  }

  for (const Json &entry : root["excluded"].items) {
    const std::string name = asString(entry["name"], "name", "excluded[]");
    if (name.empty()) continue;
    ++excluded[name];
    if (!known.count(name)) fail("排除表里有编译器不认识的名字 " + name);
    asString(entry["reason"], "reason", name);
  }

  auto countOf = [](const std::map<std::string, int> &map, const std::string &name) {
    const auto found = map.find(name);
    return found == map.end() ? 0 : found->second;
  };
  for (const std::string &name : compilerNames) {
    const int inDocs = countOf(documented, name);
    const int inExcluded = countOf(excluded, name);
    if (inDocs == 0 && inExcluded == 0)
      fail("内建 " + name + " 既没有正文也没有排除理由（文档漏了）");
    if (inDocs > 1) fail("内建 " + name + " 在 builtins.json 里出现了 " + std::to_string(inDocs) + " 次");
    if (inExcluded > 1) fail("内建 " + name + " 在排除表里出现了 " + std::to_string(inExcluded) + " 次");
    if (inDocs && inExcluded) fail("内建 " + name + " 同时被写进正文和排除表");
  }

  const std::string page = readFile(pagePath);
  if (page.empty()) {
    std::printf("FAIL 找不到或读不了 %s\n", pagePath.string().c_str());
    return 1;
  }
  for (const std::string &name : compilerNames) {
    if (countOf(documented, name)) {
      if (page.find("## " + name + "\n") == std::string::npos)
        fail("builtins.md 没有 " + name + " 的段落");
    } else if (page.find("`" + name + "`") == std::string::npos) {
      fail("builtins.md 的排除表没有列出 " + name);
    }
  }

  // 每条 example 都真的跑一遍。先 check（快、报位置），再 test（验期望值）。
  std::string prelude;
  if (!root["prelude"].isNull())
    prelude = asString(root["prelude"], "prelude", "builtins.json");
  const std::string probeText = synthesize(entries, prelude);
  const fs::path scratch = fs::temp_directory_path() / "thesis-stdlib-docs-probe";
  std::error_code ec;
  fs::create_directories(scratch, ec);
  const fs::path probeFile = scratch / "probe.ths";
  {
    std::ofstream out(probeFile, std::ios::binary | std::ios::trunc);
    out << probeText;
  }
  const ProcResult check = captureProcess(exe, {"check", probeFile.string()});
  if (check.code != 0) {
    std::printf("FAIL 内建 example 的合成文件没通过 check：\n%s\n", check.stderrText.c_str());
    ++failures;
  } else {
    const ProcResult test = captureProcess(exe, {"test", probeFile.string()});
    if (test.code != 0) {
      std::printf("FAIL 内建 example 没通过 test：\n%s\n%s\n", test.stdoutText.c_str(),
                  test.stderrText.c_str());
      ++failures;
    } else {
      size_t count = 0;
      for (const auto &entry : entries) count += entry.second->operator[]("examples").items.size();
      std::printf("内建 example：%zu 条全部通过 check 与 test\n", count);
    }
  }
  fs::remove_all(scratch, ec);

  if (failures) {
    std::printf("%d 处标准库参考不满足覆盖门\n", failures);
    return 1;
  }
  std::printf("标准库参考：编译器名单 %zu 个，正文 %zu 条，排除 %zu 条\n", compilerNames.size(),
              documented.size(), excluded.size());
  return 0;
}
