// 注册表索引（specs/registry-design.md）。
//
// 这一层钉三件事，对应设计稿 §7 的前三条验收：
//   ① 索引解析的三条硬规则（缺 rev/hash 被拒、坏版本键跳过并计数、git 可省）；
//   ② 版本选择复用 `semver.h`（1.10.0 胜过 1.2.0，没有满足时报错并列出有的版本）；
//   ③ 地址推导（包名 → 索引 URL；`THESIS_REGISTRY` 覆盖）。
//
// 哈希核对与写回形态（验收 3、4）需要真 git 仓库，归 `package_tests` 那一侧；
// 这里只钉纯文本层。取件用 `file://`，不碰网络。

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <filesystem>
#include <fstream>
#include <string>

#include "thesis/error.h"
#include "thesis/package.h"

namespace fs = std::filesystem;

namespace {

int failures = 0;

void require(bool condition, const std::string &what) {
  if (condition) return;
  std::printf("  FAIL %s\n", what.c_str());
  ++failures;
}

/// 期望抛错，且消息里含 `needle`。
void requireThrows(const std::function<void()> &body, const std::string &needle,
                   const std::string &what) {
  try {
    body();
  } catch (const thesis::ThesisError &e) {
    require(e.message.find(needle) != std::string::npos,
            what + "（消息里应有「" + needle + "」，实际是「" + e.message + "」）");
    return;
  }
  require(false, what + "（没有抛错）");
}

const char *kIndex = R"({
  "name": "github.com/kxpw/textkit",
  "versions": {
    "1.0.0": { "git": "https://github.com/kxpw/thesis-textkit", "rev": "3f2a1c0e5b7d9f2a4c6e8b0d2f4a6c8e0b2d4f6a", "hash": "sha256:9c1e2a3f" },
    "1.2.0": { "git": "https://github.com/kxpw/thesis-textkit", "rev": "8b1d0c2e4f6a8b0d2e4f6a8c0b2d4f6a8c0b2d4e", "hash": "sha256:1a2b3c4d" },
    "1.10.0": { "git": "https://github.com/kxpw/thesis-textkit", "rev": "1111111111111111111111111111111111111111", "hash": "sha256:aaaa" },
    "2.0.0": { "git": "https://github.com/kxpw/thesis-textkit", "rev": "2222222222222222222222222222222222222222", "hash": "sha256:bbbb" },
    "not-a-version": { "git": "x", "rev": "y", "hash": "z" }
  }
})";

void parsesIndex() {
  const thesis::RegistryIndex index = thesis::parseRegistryIndex(kIndex, "test-index");
  require(index.name == "github.com/kxpw/textkit", "name 被读出来");
  require(index.versions.size() == 4, "四个合法版本（坏键被跳过）");
  require(index.skipped == 1, "坏版本键计数为 1");
  require(index.seenKeys.size() == 5, "看到的键有五个（含坏的）");
  // 升序
  require(index.versions.front().version.major == 1 && index.versions.front().version.minor == 0,
          "按版本升序，第一个是 1.0.0");
  require(index.versions.back().version.major == 2, "最后一个是 2.0.0");
}

void rejectsBadIndexes() {
  requireThrows([] { thesis::parseRegistryIndex("[]", "x"); }, "根不是对象", "数组根被拒");
  requireThrows([] { thesis::parseRegistryIndex("{}", "x"); }, "缺少 versions", "缺 versions 被拒");
  requireThrows([] { thesis::parseRegistryIndex(R"({"versions": []})", "x"); },
                "versions 不是对象", "versions 是数组被拒");
  requireThrows([] {
    thesis::parseRegistryIndex(R"({"versions": {"1.0.0": {"git": "g", "hash": "h"}}})", "x");
  }, "缺少 rev", "缺 rev 被拒");
  requireThrows([] {
    thesis::parseRegistryIndex(R"({"versions": {"1.0.0": {"git": "g", "rev": "r"}}})", "x");
  }, "缺少 hash", "缺 hash 被拒");
  requireThrows([] {
    thesis::parseRegistryIndex(R"({"versions": {"1.0.0": {"rev": 42, "hash": "h"}}})", "x");
  }, "不是字符串", "rev 不是字符串被拒");
  requireThrows([] { thesis::parseRegistryIndex("{", "x"); }, "不是合法的 JSON", "坏 JSON 被拒");
}

void selectsVersions() {
  const thesis::RegistryIndex index = thesis::parseRegistryIndex(kIndex, "test-index");
  const std::string url = "https://registry.thesis.dev/github.com/kxpw/textkit";

  const auto pick = [&](const char *range) {
    return thesis::selectFromIndex(index, range, "github.com/kxpw/textkit", url);
  };
  const thesis::RegistryVersion caret = pick("^1.0.0");
  require(caret.version.minor == 10, "^1.0.0 选中 1.10.0（按数值比，不按字典序）");
  require(caret.rev == "1111111111111111111111111111111111111111", "选中版本的 rev 跟着走");

  const thesis::RegistryVersion wide = pick(">=1.0.0");
  require(wide.version.major == 2, ">=1.0.0 选中 2.0.0");

  requireThrows([&] { pick("^3.0.0"); }, "没有满足", "没有满足时报错");
  try {
    pick("^3.0.0");
  } catch (const thesis::ThesisError &e) {
    const std::string hint = e.hint;
    require(hint.find("1.0.0") != std::string::npos && hint.find("2.0.0") != std::string::npos,
            "报错时列出索引里有的版本");
  }
}

#ifdef _WIN32
int setenv(const char *name, const char *value, int) { return _putenv_s(name, value); }
int unsetenv(const char *name) { return _putenv_s(name, ""); }
#endif

void derivesUrls() {
  // 不带协议头：默认注册表 + 包名。
  unsetenv("THESIS_REGISTRY");
  const std::string byName = thesis::registryUrlFor("github.com/kxpw/textkit");
  require(byName == "https://registry.thesis.dev/github.com/kxpw/textkit", "包名拼默认注册表");

  // 自带协议头原样用。
  require(thesis::registryUrlFor("https://reg.example/pkg") == "https://reg.example/pkg",
          "全 URL 原样");
  require(thesis::registryUrlFor("file:///tmp/index.json") == "file:///tmp/index.json",
          "file:// 原样");

  // 环境变量覆盖，尾斜杠被吃掉。
  setenv("THESIS_REGISTRY", "http://localhost:8080/", 1);
  require(thesis::registryUrlFor("a/b") == "http://localhost:8080/a/b", "THESIS_REGISTRY 覆盖");
  unsetenv("THESIS_REGISTRY");
}

void readsFileIndex() {
  const fs::path path = fs::temp_directory_path() / "thesis-registry-test.json";
  {
    std::ofstream out(path, std::ios::binary);
    out << kIndex;
  }
  const std::string got = thesis::fetchTextResource("file://" + path.generic_string());
  require(got == kIndex, "file:// 取到逐字节相同的索引");
  requireThrows([] { thesis::fetchTextResource("file:///definitely/not/here.json"); },
                "读不了注册表索引", "缺文件被拒");
  requireThrows([] { thesis::fetchTextResource("https://x/y"); }, "TLS", "https 明确说不支持");
  std::error_code ec;
  fs::remove(path, ec);
}

}  // namespace

int main() {
  parsesIndex();
  rejectsBadIndexes();
  selectsVersions();
  derivesUrls();
  readsFileIndex();
  if (failures == 0) std::printf("registry: 索引解析、版本选择、地址推导全部通过\n");
  return failures == 0 ? 0 : 1;
}