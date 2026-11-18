// ROADMAP 7.6「自动化」的验收测试。
//
// 三层，分别钉不同的事实：
//   * **运行期契约**：`path_match` 的三条语义（全串匹配、两个分隔符、按码点）
//     与 `env_get` 的真假两条路 —— 直接调运行期原语，不受语言层写法影响。
//   * **语言层**：临时 `.ths` 里的 example 走假能力，真路径用 `thesis run` 对照。
//   * **`tools/build.ths`**：`--dry-run` 打出来的命令行必须和 `cpp/build.cmd`
//     做的事一致（`cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Release
//     -DLLVM_DIR=…` 与 `ninja -C build`）。真构建很贵、也不该进单测，
//     所以这里钉的是**命令行**；真的跑一遍在 specs/verifications/PHASE-7.6.md。
//
// 环境问题不该让代码看起来是错的（和 cli / stdlib2 一个规矩）：没有 shell、
// 没有 `build.cmd` 的场合跳过对应用例并说明，不报 FAIL。
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

namespace fs = std::filesystem;

extern "C" {
#include "../runtime/path_match.h"
#include "../runtime/env.h"
}
#include "../runtime/memory.h"

namespace {

using thesis::ProcResult;
using thesis::captureProcess;

std::string g_exe;
std::string g_self;
int g_checks = 0;
int g_failures = 0;

// 运行期测试要造 `Text`：和 tests/runtime_test_types.h 里那份同源，
// 但这里只要一个构造函数，不值得为一个函数把那个头文件拖进来。
struct Text {
  void *value = nullptr;
  explicit Text(const std::string &raw)
      : value(thesis_text_from_utf8(raw.data(), static_cast<int64_t>(raw.size()))) {}
  ~Text() { thesis_release(value); }
  Text(const Text &) = delete;
  Text &operator=(const Text &) = delete;
};

void check(bool ok, const std::string &what) {
  ++g_checks;
  if (ok) return;
  ++g_failures;
  std::printf("FAIL %s\n", what.c_str());
}

bool matches(const std::string &pattern, const std::string &path) {
  Text p(pattern);
  Text s(path);
  return thesis_path_match(p.value, s.value) != 0;
}

struct Run {
  std::string stdoutText;
  std::string stderrText;
  int code = -1;
};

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
  return out;
}

Run run(const std::vector<std::string> &args) {
  std::vector<std::string> full;
  full.push_back(g_exe);
  for (const std::string &a : args) full.push_back(a);
  const ProcResult r =
      captureProcess(full[0], std::vector<std::string>(full.begin() + 1, full.end()));
  return Run{normalize(r.stdoutText), normalize(r.stderrText), static_cast<int>(r.code)};
}

std::string tempDir(const char *name) {
  const fs::path dir = fs::temp_directory_path() / "thesis-automation" / name;
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  return dir.string();
}

std::string writeSource(const std::string &dir, const std::string &name,
                        const std::string &text) {
  const fs::path file = fs::path(dir) / name;
  std::ofstream out(file, std::ios::binary);
  out << text;
  out.close();
  return file.string();
}

// ---- 1. path_match 的运行期契约 ----

void path_match_contract() {
  // 全串匹配，不是「包含」：`a*` 不吃 `xay`。
  check(matches("a*", "abc"), "a* 应该匹配 abc");
  check(!matches("a*", "xay"), "a* 不应该匹配 xay（全串匹配，不是包含）");
  check(matches("abc", "abc"), "字面量模式匹配自身");
  check(!matches("abc", "abcd"), "字面量模式不匹配更长的串");
  check(matches("", ""), "空模式匹配空路径");
  check(!matches("", "a"), "空模式不匹配非空路径");

  // `?`：正好一个非分隔符码点。
  check(matches("a?c", "abc"), "? 匹配一个字符");
  check(!matches("a?c", "ac"), "? 不能匹配零个字符");
  check(!matches("a?c", "abbc"), "? 不能匹配两个字符");
  check(matches("?", "汉"), "? 匹配一个多字节码点（按码点，不按字节）");
  check(!matches("a?c", "a/c"), "? 不跨路径分隔符");
  check(!matches("a?c", "a\\c"), "? 不跨反斜杠");

  // `*`：任意个非分隔符码点。
  check(matches("*", "abc"), "* 匹配一个名字");
  check(matches("*", ""), "* 可以匹配空");
  check(matches("a*c", "abc"), "* 在中间");
  check(matches("a*c", "ac"), "* 可以匹配空（模式中间）");
  check(!matches("*", "a/b"), "* 不跨 /");
  check(!matches("*", "a\\b"), "* 不跨 \\");
  check(matches("*/b", "a/b"), "* 只吃一层");
  check(!matches("*/b", "a/x/b"), "* 不能吃两层");

  // `**`：任意个码点，**跨**分隔符。
  check(matches("**", "a/b/c"), "** 跨分隔符");
  check(matches("a/**/b", "a/x/b"), "a/**/b 匹配一层");
  check(matches("a/**/b", "a/x/y/b"), "a/**/b 匹配两层");
  // 关键的一条：`**` 不是一个「零层或多层目录」运算符，它就是「任意多个字符」。
  // 所以 `a/**/b` **不**匹配 `a/b`（那里少一个分隔符）。
  check(!matches("a/**/b", "a/b"),
        "a/**/b 不匹配 a/b（** 是任意字符，不是零层目录）");
  check(matches("a**b", "a/x/y/b"), "段中间的 ** 也跨分隔符");

  // 两个分隔符一视同仁（三平台同一答案）。
  check(matches("a/*", "a/b") && matches("a/*", "a\\b"),
        "/ 与 \\ 都是分隔符");
  check(matches("a\\*", "a/b"), "模式里的 \\ 也是分隔符，不是转义");

  // 大小写敏感（三平台相同）。
  check(!matches("*.THS", "a.ths"), "大小写敏感");
  check(matches("*.ths", "a.ths"), "同名小写匹配");

  // 7.6 里唯一真实需要的模式：`.llvm` 下的 `clang+llvm-*`。
  check(matches("clang+llvm-*", "clang+llvm-23.1.5-x86_64-pc-windows-msvc"),
        "clang+llvm-* 匹配 LLVM 包目录名");
  check(!matches("clang+llvm-*", "probe"), "clang+llvm-* 不匹配别的目录");

  // `[` / `{` 是普通字符（没有字符类、没有花括号展开）。
  check(matches("[abc]", "[abc]"), "[ 是普通字符");
  check(!matches("[abc]", "a"), "[abc] 不是字符类");
  check(matches("{a,b}", "{a,b}"), "{ 是普通字符");
  check(!matches("{a,b}", "a"), "{a,b} 不是花括号展开");

  // 非法 UTF-8 不崩；每个非法字节当一个码点（和 text_len 的规则一致）。
  {
    Text p("\xff?");
    Text s("\xff\xfe");
    (void)thesis_path_match(p.value, s.value);
    ++g_checks;  // 走到这里就说明没崩
  }
}

// ---- 2. env_get 的真假两条路 ----

void env_contract() {
  // 假表：空表里每个名字都是「未设置」。
  void *fake = thesis_fake_env_new();
  check(fake != nullptr, "fake_env() 返回非 null（这就是「假」的标记）");
  {
    Text name("thesis-76-missing");
    check(thesis_env_lookup(fake, name.value) == nullptr, "假表默认什么都不认");
  }
  // 预置一条：`fake_env_var` 返回同一个句柄（和 fake_fs_file 同形状）。
  {
    Text name("thesis-76-set");
    Text value("hello");
    check(thesis_fake_env_var(fake, name.value, value.value) == fake,
          "fake_env_var 返回同一个句柄（自更新）");
    void *got = thesis_env_lookup(fake, name.value);
    check(got != nullptr, "预置过的变量查得到");
    if (got != nullptr) {
      check(std::string(thesis_text_data(got),
                        static_cast<size_t>(thesis_text_byte_length(got))) == "hello",
            "查到的就是预置的值");
      thesis_release(got);
    }
  }
  // 空串是 Some("")，不是 None（1.9 的裁定）。
  {
    Text name("thesis-76-empty");
    Text value("");
    thesis_fake_env_var(fake, name.value, value.value);
    void *got = thesis_env_lookup(fake, name.value);
    check(got != nullptr, "空串是「有值」");
    if (got != nullptr) {
      check(thesis_text_byte_length(got) == 0, "空串的长度是 0");
      thesis_release(got);
    }
  }
  // 真的那一半：设一个本进程的环境变量再查（和 2.3 的 env_get 共用实现）。
  {
    const char *name = "THESIS_AUTOMATION_REAL";
    const char *value = "real-76";
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
    Text n(name);
    void *got = thesis_env_lookup(nullptr, n.value);
    check(got != nullptr, "真环境里设置过的变量查得到");
    if (got != nullptr) {
      check(std::string(thesis_text_data(got),
                        static_cast<size_t>(thesis_text_byte_length(got))) == value,
            "真环境查到的值正确");
      thesis_release(got);
    }
    Text missing("THESIS_AUTOMATION_MISSING");
    check(thesis_env_lookup(nullptr, missing.value) == nullptr,
          "真环境里没设置的是 null（Option.None）");
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
  }
  // 假表与真环境互不影响：往假表里放真环境里没有的名字，反过来也一样。
  {
    Text name("THESIS_AUTOMATION_FAKE_ONLY");
    Text value("fake-only");
    thesis_fake_env_var(fake, name.value, value.value);
    check(thesis_env_lookup(nullptr, name.value) == nullptr,
          "假表里预置的东西不会出现在真环境里");
  }
  // 假表本身是宿主表，进程结束时统一回收（这个目标不做 leak 判定）。
}

// ---- 3. 语言层：example 走假能力，真路径用 `thesis run` 对照 ----

void language_level() {
  const std::string dir = tempDir("language");
  const std::string source =
      "fn hit(pattern: Text, path: Text) -> Bool\n"
      "  intent \"path_match 是纯内建：纯函数里可以调，不需要任何能力形参。\"\n"
      "  example hit(\"a*/b\", \"ax/b\") => true\n"
      "  example hit(\"a*/b\", \"ax/y/b\") => false\n"
      "  otherwise → path_match(pattern, path)\n"
      "\n"
      "fn lookup(env: Env, name: Text) -> Option<Text>\n"
      "  intent \"env_get 要 Env 能力；假环境里预置过的名字才查得到。\"\n"
      "  example lookup(fake_env(), \"k\") => None\n"
      "  example lookup(fake_env_var(fake_env(), \"k\", \"v\"), \"k\") => Some(\"v\")\n"
      "  otherwise → env_get(env, name)\n"
      "\n"
      "fn real_value(env: Env) -> Text\n"
      "  intent \"真环境里设过 THESIS_AUTOMATION_REAL 时给出它的值。\"\n"
      "  otherwise → match lookup(env, \"THESIS_AUTOMATION_REAL\")\n"
      "    Option.Some(v) → v\n"
      "    Option.None → \"missing\"\n"
      "\n"
      "fn main(out: Console, env: Env) -> Unit\n"
      "  intent \"打出一句话，证明 `main` 拿到的是真的 Env。\"\n"
      "  otherwise → println(out, real_value(env))\n";
  const std::string file = writeSource(dir, "language.ths", source);

  const Run tested = run({"test", file});
  check(tested.code == 0, "语言层 example 全过（假 Env + 纯 path_match）：\n" +
                              tested.stderrText + tested.stdoutText);

  // 真路径对照：同一个函数，`thesis run` 拿到真的 `Env`。
#ifdef _WIN32
  _putenv_s("THESIS_AUTOMATION_REAL", "from-os");
#else
  setenv("THESIS_AUTOMATION_REAL", "from-os", 1);
#endif
  const Run real = run({"run", file});
#ifdef _WIN32
  _putenv_s("THESIS_AUTOMATION_REAL", "");
#else
  unsetenv("THESIS_AUTOMATION_REAL");
#endif
  check(real.code == 0 && real.stdoutText.find("from-os") != std::string::npos,
        "thesis run 走真的 Env：\n" + real.stdoutText + real.stderrText);

  // 能力规则：没有 `Env` 形参的函数里调 `env_get` 是 T0462。
  const std::string impure =
      "fn leak() -> Option<Text>\n"
      "  intent \"纯函数不能读环境变量。\"\n"
      "  otherwise → env_get(\"PATH\")\n";
  const std::string impureFile = writeSource(dir, "impure.ths", impure);
  const Run bad = run({"check", "--error-format=short", impureFile});
  check(bad.code != 0 && bad.stderrText.find("T0462") != std::string::npos,
        "纯函数里 env_get 是 T0462：\n" + bad.stderrText);

  // `path_match` 是纯的：纯函数里调它**不**是 T0462。
  const std::string pure =
      "fn ok(pattern: Text) -> Bool\n"
      "  intent \"纯函数里可以调 path_match。\"\n"
      "  otherwise → path_match(pattern, \"x\")\n";
  const std::string pureFile = writeSource(dir, "pure.ths", pure);
  const Run good = run({"check", pureFile});
  check(good.code == 0, "纯函数里 path_match 合法：\n" + good.stderrText);
}

// ---- 4. tools/build.ths 的 --dry-run ----

void build_script_dry_run() {
  const fs::path script = fs::current_path().parent_path() / "tools" / "build.ths";
  if (!fs::exists(script)) {
    std::printf("skip tools/build.ths --dry-run（找不到 %s）\n", script.string().c_str());
    return;
  }
  const Run dry = run({"run", script.string(), "--dry-run"});
  if (dry.code != 0) {
    // 没有 VS / LLVM 的机器上 `--dry-run` 会诚实地失败（它要先探测工具链，
    // 否则打出来的命令行是假的）。这属于环境问题，跳过。
    std::printf("skip tools/build.ths --dry-run（探测失败：%s）\n",
                dry.stderrText.c_str());
    return;
  }
  // 与 `cpp/build.cmd` 一致的三条：生成器、构建类型、LLVM_DIR。
  check(dry.stdoutText.find("cmake -G Ninja") != std::string::npos,
        "--dry-run 里有 `cmake -G Ninja`：\n" + dry.stdoutText);
  check(dry.stdoutText.find("-DCMAKE_BUILD_TYPE=Release") != std::string::npos,
        "--dry-run 里有 Release：" + dry.stdoutText);
  check(dry.stdoutText.find("-DLLVM_DIR=") != std::string::npos,
        "--dry-run 里有 -DLLVM_DIR：" + dry.stdoutText);
  check(dry.stdoutText.find("ninja -C ") != std::string::npos,
        "--dry-run 里有 ninja -C：" + dry.stdoutText);
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::printf("用法: automation_tests <thesis 可执行文件>\n");
    return 2;
  }
  g_exe = argv[1];
  g_self = argc > 0 ? argv[0] : "automation_tests";

  path_match_contract();
  env_contract();
  language_level();
  build_script_dry_run();

  if (g_failures) {
    std::printf("automation acceptance: %d 个失败（共 %d 项）\n", g_failures, g_checks);
    return 1;
  }
  std::printf("automation acceptance: %d 项全部通过\n", g_checks);
  return 0;
}