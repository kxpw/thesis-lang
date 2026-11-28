// 诊断快照(golden)测试。
//
// 这批测试锁定的是**诊断文本**——错误消息、位置、提示长什么样。
// 它们不需要链接器,因为 `check` 在类型检查阶段就结束了,一行 IR 都不发。
//
// 真正的代码生成验证在 `tests/cli.cpp` 里(那批需要 clang)。
//
// 快照为什么值得留:诊断文本是这个语言的一部分。用户读到的是
// `fixtures/err-tab-indent.ths:4:1: 不能用制表符缩进`,而不是「解析失败」。
// 改错字、改位置、丢 hint 都会让快照响。
//
// 需要更新快照时:
//
// ```text
// THESIS_BLESS=1 ./build/tests/golden_tests <exe>
// ```
//
// 这个环境变量会重写 `tests/diagnostics.golden.json`。改完记得看 diff——
// 快照是「我以为的样子」,不是「正确」;确认每一处变化都是想要的。
//
// 每条快照除了文本还记一个 `diag_code`(从 `--error-format=json` 那次运行取的)。
// 有了码,就能分清「这条诊断换了措辞」和「报的已经是另一件事」:前者 stderr
// 变、码不变,后者码变。反过来说,`format()` 的输出必须逐字节稳定——
// 这 14 条护栏全靠这一点。

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "thesis/codes.h"
#include "thesis/toolchain.h"

namespace {

using thesis::ProcResult;
using thesis::captureProcess;

const char *const kGoldenPath = "tests/diagnostics.golden.json";

std::string g_exe;

/* ---------- 一个够用就好的 JSON 读写 ---------- */

struct Json {
  enum Kind { Str, Int, Arr, Obj, Nil };
  Kind kind = Nil;
  std::string str;
  long long num = 0;
  std::vector<Json> arr;
  std::map<std::string, Json> obj;

  const Json *get(const std::string &key) const {
    auto it = obj.find(key);
    return it == obj.end() ? nullptr : &it->second;
  }
  std::string asStr() const { return kind == Str ? str : std::string(); }
  long long asInt() const { return kind == Int ? num : 0; }
};

/// 快照文件与 `--error-format=json` 里的 JSON 子集:对象、数组、字符串、整数、
/// `true` / `false` / `null`。`bad` 一旦置上，调用方就停止往下读——
/// 一份坏快照应当报错，不应当让测试进程转个不停。
struct JsonReader {
  const std::string &text;
  size_t i = 0;
  bool bad = false;

  void ws() {
    while (i < text.size() &&
           (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r')) {
      ++i;
    }
  }

  /// 三个裸字面量：跳过去，值本身在这里用不上（`null` 就是「没有」）。
  void literal(const char *word) {
    const size_t n = std::string(word).size();
    if (text.compare(i, n, word) == 0) i += n;
    else bad = true;
  }

  Json value() {
    ws();
    if (i >= text.size()) return Json{};
    char c = text[i];
    if (c == '{') return object();
    if (c == '[') return array();
    if (c == '"') {
      Json j;
      j.kind = Json::Str;
      j.str = string();
      return j;
    }
    if (c == 'n') { literal("null"); return Json{}; }
    if (c == 't') { literal("true"); return Json{}; }
    if (c == 'f') { literal("false"); return Json{}; }
    return number();
  }

  Json object() {
    Json j;
    j.kind = Json::Obj;
    ++i;  // {
    for (;;) {
      ws();
      if (i < text.size() && text[i] == '}') {
        ++i;
        break;
      }
      std::string key = string();
      ws();
      if (i < text.size() && text[i] == ':') ++i;
      j.obj[key] = value();
      if (bad) break;
      ws();
      if (i < text.size() && text[i] == ',') ++i;
    }
    return j;
  }

  Json array() {
    Json j;
    j.kind = Json::Arr;
    ++i;  // [
    for (;;) {
      ws();
      if (i < text.size() && text[i] == ']') {
        ++i;
        break;
      }
      j.arr.push_back(value());
      if (bad) break;
      ws();
      if (i < text.size() && text[i] == ',') ++i;
    }
    return j;
  }

  std::string string() {
    std::string s;
    if (i >= text.size() || text[i] != '"') {
      bad = true;
      return s;
    }
    ++i;
    while (i < text.size() && text[i] != '"') {
      if (text[i] == '\\') {
        ++i;
        if (i >= text.size()) break;
        char c = text[i];
        switch (c) {
          case 'n': s.push_back('\n'); break;
          case 'r': s.push_back('\r'); break;
          case 't': s.push_back('\t'); break;
          case 'b': s.push_back('\b'); break;
          case 'f': s.push_back('\f'); break;
          case '/': s.push_back('/'); break;
          case '"': s.push_back('"'); break;
          case '\\': s.push_back('\\'); break;
          case 'u': {
            // \uXXXX:直接编码成 UTF-8(代理对在这里不会出现——快照里的中文是原文)
            if (i + 4 < text.size()) {
              unsigned cp = 0;
              for (int k = 1; k <= 4; ++k) {
                char h = text[i + k];
                cp <<= 4;
                if (h >= '0' && h <= '9') cp += static_cast<unsigned>(h - '0');
                else if (h >= 'a' && h <= 'f') cp += static_cast<unsigned>(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') cp += static_cast<unsigned>(h - 'A' + 10);
              }
              i += 4;
              appendUtf8(s, cp);
            }
            break;
          }
          default: s.push_back(c);
        }
        ++i;
      } else {
        s.push_back(text[i]);
        ++i;
      }
    }
    if (i < text.size()) ++i;  // 收尾的 "
    return s;
  }

  Json number() {
    Json j;
    j.kind = Json::Int;
    ws();
    size_t start = i;
    if (i < text.size() && text[i] == '-') ++i;
    size_t digits = i;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
    if (i == digits) bad = true;
    j.num = std::strtoll(text.substr(start, i - start).c_str(), nullptr, 10);
    return j;
  }

  static void appendUtf8(std::string &s, unsigned cp) {
    if (cp < 0x80) {
      s.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
};

/// 序列化。键顺序来自 `std::map`,所以输出逐字节稳定。
std::string escapeJson(const std::string &s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  out += "\"";
  return out;
}

std::string renderJson(const Json &j, size_t depth);

void indentTo(std::string &out, size_t n) {
  for (size_t i = 0; i < n; ++i) out += "  ";
}

std::string renderJson(const Json &j, size_t depth) {
  switch (j.kind) {
    case Json::Int: return std::to_string(j.num);
    case Json::Str: return escapeJson(j.str);
    case Json::Arr: {
      if (j.arr.empty()) return "[]";
      std::string out = "[\n";
      for (size_t i = 0; i < j.arr.size(); ++i) {
        indentTo(out, depth + 1);
        out += renderJson(j.arr[i], depth + 1);
        out += (i + 1 < j.arr.size()) ? ",\n" : "\n";
      }
      indentTo(out, depth);
      out += "]";
      return out;
    }
    case Json::Obj: {
      if (j.obj.empty()) return "{}";
      std::string out = "{\n";
      size_t i = 0;
      for (const auto &kv : j.obj) {
        indentTo(out, depth + 1);
        out += escapeJson(kv.first) + ": " + renderJson(kv.second, depth + 1);
        out += (++i < j.obj.size()) ? ",\n" : "\n";
      }
      indentTo(out, depth);
      out += "}";
      return out;
    }
    default: return "null";
  }
}

/* ---------- 快照 ---------- */

struct Case {
  std::string name;
  std::string command;
  int code = 0;
  std::string stdoutText;
  std::string stderrText;
  // 诊断码单独存一份：文本可以重写，码是契约。bless 的 diff 因此能回答
  // 「这条只是换了措辞」还是「报的已经是另一件事了」。
  std::string diagCode;
};

std::vector<Case> casesFromGolden(const Json &root) {
  std::vector<Case> out;
  const Json *cases = root.get("cases");
  if (cases == nullptr) return out;
  for (const Json &item : cases->arr) {
    Case c;
    if (const Json *v = item.get("name")) c.name = v->asStr();
    if (const Json *v = item.get("command")) c.command = v->asStr();
    if (const Json *v = item.get("code")) c.code = static_cast<int>(v->asInt());
    if (const Json *v = item.get("stdout")) c.stdoutText = v->asStr();
    if (const Json *v = item.get("stderr")) c.stderrText = v->asStr();
    if (const Json *v = item.get("diag_code")) c.diagCode = v->asStr();
    out.push_back(std::move(c));
  }
  return out;
}

/// 快照里的半固定路径：`runFixture` 传给编译器的是 `fixtures/<name>`（正斜杠，
/// 三个平台都这么传）。Windows 的 `std::filesystem` 在回显路径时把它改写成
/// `fixtures\<name>`，于是同一份期望不可能同时在 Windows 与 Linux 成立。
///
/// 这里只折**以 `fixtures` 开头的那一段路径**的分隔符：诊断文本里别处的反斜杠
/// （比如 `"abc\\"` 这种转义示例）一个字节都不动。Windows 的行为没有放松——
/// 它照样把 `\` 当作分隔符，只是快照里记的是归一化后的写法。
std::string normalizeFixturePaths(std::string s) {
  const std::string root = "fixtures";
  size_t pos = 0;
  while ((pos = s.find(root, pos)) != std::string::npos) {
    size_t i = pos + root.size();
    if (i >= s.size() || (s[i] != '/' && s[i] != '\\')) {
      pos = i;
      continue;
    }
    while (i < s.size()) {
      const unsigned char c = static_cast<unsigned char>(s[i]);
      const bool pathChar = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                            c == '-' || c == '/' || c == '\\';
      if (!pathChar) break;
      if (s[i] == '\\') s[i] = '/';
      ++i;
    }
    pos = i;
  }
  return s;
}

std::string normalize(std::string s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') {
      out.push_back('\n');
      ++i;
      continue;
    }
    out.push_back(s[i]);
  }
  return normalizeFixturePaths(out);
}

ProcResult runFixture(const std::string &command, const std::string &name) {
  return captureProcess(g_exe, {command, "fixtures/" + name});
}

ProcResult runFixtureJson(const std::string &command, const std::string &name) {
  return captureProcess(g_exe, {command, "--error-format=json", "fixtures/" + name});
}

/// 从 JSON 诊断里取 `code`。没有诊断（ok-* 快照）就是空串。
std::string diagCodeFromJson(const std::string &text) {
  JsonReader reader{text, 0};
  // root 必须是个具名对象:`get` 返回的指针指向它内部的 map。
  Json root = reader.value();
  const Json *code = root.get("code");
  return code == nullptr ? std::string() : code->asStr();
}

/// 逐行 diff:只说「不一致」帮不上忙,得指出第几行。
std::string diff(const std::string &labelText, const std::string &want, const std::string &got) {
  auto lines = [](const std::string &s) {
    std::vector<std::string> out;
    size_t row = 0;
    while (row <= s.size()) {
      size_t nl = s.find('\n', row);
      if (nl == std::string::npos) {
        if (row < s.size()) out.push_back(s.substr(row));
        break;
      }
      out.push_back(s.substr(row, nl - row));
      row = nl + 1;
    }
    return out;
  };
  std::vector<std::string> w = lines(want);
  std::vector<std::string> g = lines(got);
  size_t n = std::max(w.size(), g.size());
  std::string msg = "\n--- " + labelText + " 不一致 ---\n";
  int shown = 0;
  for (size_t i = 0; i < n; ++i) {
    const std::string a = i < w.size() ? w[i] : "<缺行>";
    const std::string b = i < g.size() ? g[i] : "<缺行>";
    if (a != b) {
      msg += "  第 " + std::to_string(i + 1) + " 行:\n    期望: " + escapeJson(a) +
             "\n    实际: " + escapeJson(b) + "\n";
      if (++shown >= 5) {
        msg += "  （还有更多差异，已省略）\n";
        break;
      }
    }
  }
  return msg;
}

std::vector<std::string> fixtureNames() {
  std::vector<std::string> names;
  for (const auto &entry : std::filesystem::directory_iterator("fixtures")) {
    if (entry.path().extension() == ".ths") names.push_back(entry.path().filename().string());
  }
  std::sort(names.begin(), names.end());
  return names;
}

int diagnoseFailures(const std::vector<Case> &cases) {
  std::string failures;
  for (const Case &c : cases) {
    ProcResult r = runFixture(c.command, c.name);
    std::string out = normalize(r.stdoutText);
    std::string err = normalize(r.stderrText);
    // 期望值也走同一条归一化（CRLF + fixture 路径分隔符）：快照里记的是
    // 归一化后的写法，Windows 与 Linux 用同一份期望。
    const std::string wantOut = normalize(c.stdoutText);
    const std::string wantErr = normalize(c.stderrText);
    if (r.code != c.code) {
      failures += "\n" + c.name + " 退出码 " + std::to_string(r.code) + "，期望 " +
                  std::to_string(c.code);
    }
    if (out != wantOut) failures += diff(c.name + " stdout", wantOut, out);
    if (err != wantErr) failures += diff(c.name + " stderr", wantErr, err);

    std::string code = diagCodeFromJson(normalize(runFixtureJson(c.command, c.name).stderrText));
    if (code != c.diagCode) {
      failures += "\n" + c.name + " 诊断码是 " + (code.empty() ? "（无）" : code) +
                  "，快照里记的是 " + (c.diagCode.empty() ? "（无）" : c.diagCode);
    }
  }
  if (!failures.empty()) {
    std::printf("%s\n\n确认改动是想要的之后，用 THESIS_BLESS=1 重刷快照\n", failures.c_str());
    return 1;
  }
  std::printf("%d 条诊断快照一致\n", static_cast<int>(cases.size()));
  return 0;
}

int checkManifest(const std::vector<Case> &cases) {
  std::set<std::string> onDisk;
  for (const std::string &n : fixtureNames()) onDisk.insert(n);
  std::map<std::string, int> inGolden;
  for (const Case &c : cases) ++inGolden[c.name];

  std::set<std::string> names;
  for (const auto &kv : inGolden) names.insert(kv.first);

  int bad = 0;
  if (onDisk != names) {
    std::printf("fixtures/ 和快照清单对不上——用 THESIS_BLESS=1 重刷\n");
    for (const std::string &n : onDisk) {
      if (!names.count(n)) std::printf("  只在磁盘上: %s\n", n.c_str());
    }
    for (const std::string &n : names) {
      if (!onDisk.count(n)) std::printf("  只在快照里: %s\n", n.c_str());
    }
    bad = 1;
  }
  for (const auto &kv : inGolden) {
    if (kv.second != 1) {
      std::printf("%s 应该正好一条 check 快照，实际 %d 条\n", kv.first.c_str(), kv.second);
      bad = 1;
    }
  }
  if (!bad) std::printf("fixture 清单完整\n");
  return bad;
}

int bless() {
  if (const char *v = std::getenv("THESIS_BLESS")) {
    if (std::string(v) == "1") return 1;
  }
  return 0;
}

int runBless() {
  Json root;
  root.kind = Json::Obj;
  Json casesJson;
  casesJson.kind = Json::Arr;

  for (const std::string &name : fixtureNames()) {
    ProcResult r = runFixture("check", name);
    Json item;
    item.kind = Json::Obj;
    item.obj["name"] = Json{Json::Str, name, 0, {}, {}};
    item.obj["command"] = Json{Json::Str, "check", 0, {}, {}};
    item.obj["code"] = Json{Json::Int, "", r.code, {}, {}};
    item.obj["stdout"] = Json{Json::Str, normalize(r.stdoutText), 0, {}, {}};
    item.obj["stderr"] = Json{Json::Str, normalize(r.stderrText), 0, {}, {}};
    std::string diag =
        diagCodeFromJson(normalize(runFixtureJson("check", name).stderrText));
    item.obj["diag_code"] = Json{Json::Str, diag, 0, {}, {}};
    casesJson.arr.push_back(std::move(item));
  }

  root.obj["note"] =
      Json{Json::Str, "诊断文本快照，每条另记诊断码。THESIS_BLESS=1 重刷。", 0, {}, {}};
  root.obj["cases"] = std::move(casesJson);

  std::ofstream out(kGoldenPath, std::ios::binary);
  out << renderJson(root, 0) << "\n";
  std::printf("快照已重刷:%d 条\n", static_cast<int>(root.obj["cases"].arr.size()));
  return 0;
}

}  // namespace

#include <filesystem>

/// 1.11 标准②：每一条诊断码都必须有能触发它的夹具。
///
/// 覆盖来源三处：golden 快照里的 `diag_code`；每个 `fixtures/**.ths`（含
/// phase0/phase1）跑 `check --error-format=json` 时实际报出的码（错误与警告
/// 都算）；以及只在内存程序里触发的码（`kInlineOnlyCodes`，每条都有断言
/// 了码本身的测试）。任何一条码三处都不在，测试就红。
const char *const kInlineOnlyCodes[] = {
    "T0442",  // 导入冲突：modules.cpp 的 alias/own-declaration 用例
    "T0419",  // 只写一支的 Result：unit.cpp:751 直接调 inferTypes 断言（CLI 被 T0304 抢先）
    "T0467",  // 找不到库：链接期诊断，`ffi_tests` 的 missing_library_is_reported 断言
    // 4.2 的五条包管理诊断。它们**不可能**由 `fixtures/**.ths` 触发：那四个目录
    // 里只有 `.ths`，而 `check` 根本不读 `thesis.toml` —— 这几条来自另一条输入
    // 面（manifest / 锁文件 / git）。每条都在 package_tests 里有断言：
    //   T0468 manifest_rejects_what_it_should（edition / registry / rev / hash …）
    //   T0469 lock_file_round_trips_and_tolerates_crlf（缺字段、版本号不对）
    //   T0470 add_fetch_and_hash_rejection（改一个字节，fetch 拒绝）
    //   T0471 add_fetch_and_hash_rejection（删掉缓存 + --offline）
    //   T0472 git_unavailable_is_reported（地址不是一个 git 仓库）
    "T0468",
    "T0469",
    "T0470",
    "T0471",
    "T0472",
    // 7.2 的两条脚本头诊断。和上面五条同一个道理：`fixtures/**.ths` 里只有源码，
    // 而这两条要一个**真的 git 仓库**当依赖才会触发（`T0473` 其实只要一个坏头部
    // 就够，但它出现的位置是脚本，而 `fixtures/` 里的 `.ths` 都不带 `#!dep`）。
    // 每条都在 script_tests 里有断言：
    //   T0473 header_rejects_every_broken_shape（十三条形状）+ header_rejects_a_dep_after_the_header
    //   T0474 a_dependency_that_is_not_a_package_reports_t0474
    "T0473",
    "T0474",
};

int checkCodeCoverage(const std::vector<Case> &cases) {
  std::set<std::string> covered;
  for (const Case &c : cases)
    if (!c.diagCode.empty()) covered.insert(c.diagCode);

  auto collect = [&](const std::string &text) {
    const std::string key = "\"code\":\"";
    size_t at = 0;
    while ((at = text.find(key, at)) != std::string::npos) {
      at += key.size();
      const size_t end = text.find('"', at);
      if (end == std::string::npos) break;
      const std::string id = text.substr(at, end - at);
      if (id.size() == 5 && id[0] == 'T' && id[1] >= '0' && id[1] <= '9' && id[2] >= '0' &&
          id[2] <= '9' && id[3] >= '0' && id[3] <= '9' && id[4] >= '0' && id[4] <= '9')
        covered.insert(id);
    }
  };
  for (const char *dir : {"fixtures", "fixtures/phase0", "fixtures/phase1", "fixtures/phase4"}) {
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
      if (ec) break;
      if (entry.path().extension() != ".ths") continue;
      const ProcResult r =
          captureProcess(g_exe, {"check", "--error-format=json", entry.path().generic_string()});
      collect(normalize(r.stdoutText));
      collect(normalize(r.stderrText));
    }
  }
  for (const char *id : kInlineOnlyCodes) covered.insert(id);

  std::string missing;
  for (std::size_t i = 0; i < thesis::diagCodeCount(); ++i) {
    const char *id = thesis::codeId(thesis::diagCodeAt(i));
    if (id == nullptr || covered.count(id)) continue;
    if (!missing.empty()) missing += "、";
    missing += id;
  }
  if (!missing.empty()) {
    std::printf("这些诊断码没有任何夹具触发：%s\n", missing.c_str());
    return 1;
  }
  std::printf("诊断码覆盖 %zu/%zu\n", covered.size(), thesis::diagCodeCount());
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    std::printf("用法: golden_tests <thesis 可执行文件路径>\n");
    return 2;
  }
  g_exe = argv[1];

  std::ifstream in(kGoldenPath, std::ios::binary);
  if (!in) {
    std::printf("读不了 %s\n", kGoldenPath);
    return 2;
  }
  std::ostringstream buf;
  buf << in.rdbuf();

  if (bless()) return runBless();

  JsonReader reader{buf.str(), 0};
  Json root = reader.value();
  std::vector<Case> cases = casesFromGolden(root);
  if (cases.empty()) {
    std::printf("快照是空的\n");
    return 1;
  }

  int bad = diagnoseFailures(cases);
  bad |= checkManifest(cases);
  bad |= checkCodeCoverage(cases);
  return bad;
}
