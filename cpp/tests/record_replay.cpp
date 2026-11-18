// ROADMAP 6.7 录制重放：端到端验收。
//
// 这里跑真 `thesis.exe`，钉住四件事：
//   1. `THESIS_RECORD=<路径>` 把一次真实运行的 Fs 调用录成磁带；
//   2. 同一份磁带被 `replay_fs` 按调用序重放，结果确定（不碰真实文件）；
//   3. 错序 = T0670、缺项 = T0671、磁带坏了 = T0672（都是陷阱，不静默）；
//   4. 仓内夹具磁带（cpp/fixtures/tapes）能跑通 `examples/record_replay.ths`。
//
// 磁带放在临时目录里，测试不依赖网络，也不依赖仓外的固定文件。

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

namespace fs = std::filesystem;

namespace {

int failures = 0;
std::string exe;

void require(bool ok, const std::string &message) {
  if (!ok) {
    ++failures;
    std::fprintf(stderr, "FAIL %s\n", message.c_str());
  }
}

std::string normalize(std::string text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
    out += text[i];
  }
  return out;
}

bool contains(const std::string &text, const std::string &part) {
  return text.find(part) != std::string::npos;
}

thesis::ProcResult run(const std::vector<std::string> &args) {
  auto result = thesis::captureProcess(exe, args);
  result.stdoutText = normalize(result.stdoutText);
  result.stderrText = normalize(result.stderrText);
  return result;
}

/// 临时目录 + 当前工作目录/环境变量的 RAII。测试会在里面跑真程序。
struct Scratch {
  fs::path path;
  Scratch() {
    for (int attempt = 0; attempt < 32; ++attempt) {
      path = fs::temp_directory_path() /
             ("thesis-record-replay-" + std::to_string(std::random_device{}()));
      std::error_code ec;
      if (fs::create_directory(path, ec)) return;
    }
    throw std::runtime_error("cannot create record/replay test directory");
  }
  ~Scratch() {
    std::error_code ec;
    if (path.parent_path() == fs::temp_directory_path() &&
        path.filename().string().rfind("thesis-record-replay-", 0) == 0)
      fs::remove_all(path, ec);
  }
  /// 写一个 UTF-8 文件；`binary` 保证行尾不被平台改写。
  void write(const std::string &name, const std::string &text) const {
    std::ofstream out(path / fs::u8path(name), std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out) throw std::runtime_error("cannot write " + name);
  }
  std::string read(const std::string &name) const {
    std::ifstream in(path / fs::u8path(name), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
};

struct ScopedCwd {
  fs::path saved;
  explicit ScopedCwd(const fs::path &to) {
    std::error_code ec;
    saved = fs::current_path(ec);
    fs::current_path(to, ec);
    if (ec) throw std::runtime_error("cannot change working directory");
  }
  ~ScopedCwd() {
    std::error_code ec;
    fs::current_path(saved, ec);
  }
};

struct ScopedEnv {
  std::string name;
  std::string previous;
  bool had = false;
  ScopedEnv(const std::string &key, const std::string &value) : name(key) {
    const char *old = std::getenv(key.c_str());
    if (old != nullptr) {
      had = true;
      previous = old;
    }
#ifdef _WIN32
    _putenv_s(name.c_str(), value.c_str());
#else
    setenv(name.c_str(), value.c_str(), 1);
#endif
  }
  ~ScopedEnv() {
#ifdef _WIN32
    _putenv_s(name.c_str(), had ? previous.c_str() : "");
#else
    if (had) setenv(name.c_str(), previous.c_str(), 1);
    else unsetenv(name.c_str());
#endif
  }
};

/// 一次真实运行：六种 Fs 操作各调用一次，按固定顺序。
const char *kRecordProgram = R"THS(fn main(fs: Fs) -> Result<Unit, IoError>
  intent "把六种 Fs 操作各跑一次，供录制。"
  otherwise → match fs_read(fs, "notes.txt")
    Result.Err(e) → Err(e)
    Result.Ok(_) → match fs_read_bytes(fs, "notes.txt")
      Result.Err(e) → Err(e)
      Result.Ok(_) → match fs_write(fs, "out.txt", "hi")
        Result.Err(e) → Err(e)
        Result.Ok(_) → match fs_append(fs, "out.txt", "!")
          Result.Err(e) → Err(e)
          Result.Ok(_) → match fs_list(fs, ".")
            Result.Err(e) → Err(e)
            Result.Ok(_) → when fs_exists(fs, "notes.txt") → Ok(()) otherwise → Err(IoError.NotFound("notes.txt"))
)THS";

/// 重放侧：同样的顺序、同样的实参。结果全由磁带给。
const char *kReplayProgram = R"THS(fn all_ops(fs: Fs) -> Result<Unit, IoError>
  intent "按录制时的顺序重放六种 Fs 操作。"
  example all_ops(replay_fs("tape.json")) => Ok(())
  otherwise → match fs_read(fs, "notes.txt")
    Result.Err(e) → Err(e)
    Result.Ok(_) → match fs_read_bytes(fs, "notes.txt")
      Result.Err(e) → Err(e)
      Result.Ok(_) → match fs_write(fs, "out.txt", "hi")
        Result.Err(e) → Err(e)
        Result.Ok(_) → match fs_append(fs, "out.txt", "!")
          Result.Err(e) → Err(e)
          Result.Ok(_) → match fs_list(fs, ".")
            Result.Err(e) → Err(e)
            Result.Ok(_) → when fs_exists(fs, "notes.txt") → Ok(()) otherwise → Err(IoError.NotFound("notes.txt"))
)THS";

void recording_then_replay_matches() {
  Scratch scratch;
  scratch.write("notes.txt", "a\nb\nc\n");
  scratch.write("record.ths", kRecordProgram);
  {
    ScopedCwd cwd(scratch.path);
    ScopedEnv env("THESIS_RECORD", "tape.json");
    const auto recorded = run({"run", "record.ths"});
    require(recorded.code == 0, "录制运行失败：\n" + recorded.stderrText);
  }
  const std::string tape = scratch.read("tape.json");
  for (const char *op : {"fs_read", "fs_read_bytes", "fs_write", "fs_append", "fs_list",
                         "fs_exists"})
    require(contains(tape, std::string("\"op\": \"") + op + "\""),
            std::string("磁带缺少操作 ") + op + "：\n" + tape);
  require(contains(tape, "\"format\": \"thesis-tape\""), "磁带没有 format 字段");
  require(contains(tape, "\"version\": 1"), "磁带没有 version 字段");

  scratch.write("replay.ths", kReplayProgram);
  {
    ScopedCwd cwd(scratch.path);
    const auto replayed = run({"test", "replay.ths"});
    require(replayed.code == 0 && contains(replayed.stdoutText, "个例子通过"),
            "重放失败：\n" + replayed.stderrText + replayed.stdoutText);
  }
}

void wrong_order_is_t0670() {
  Scratch scratch;
  scratch.write("notes.txt", "a\nb\nc\n");
  scratch.write("record.ths", kRecordProgram);
  {
    ScopedCwd cwd(scratch.path);
    ScopedEnv env("THESIS_RECORD", "tape.json");
    require(run({"run", "record.ths"}).code == 0, "录制运行失败");
  }
  scratch.write("wrong.ths", R"THS(fn wrong(fs: Fs) -> Result<Text, IoError>
  intent "第一条记录是 fs_read(\"notes.txt\")，这里故意读别的文件。"
  example wrong(replay_fs("tape.json")) => Ok("unused")
  otherwise → fs_read(fs, "other.txt")
)THS");
  ScopedCwd cwd(scratch.path);
  const auto result = run({"test", "wrong.ths"});
  require(result.code != 0, "错序应当失败");
  // 逐例跑时陷阱消息会被测试驱动捕获进报告（stdout），所以两股输出一起找。
  const std::string output = result.stdoutText + result.stderrText;
  require(contains(output, "T0670") && contains(output, "磁带重放失配"),
          "错序没有报 T0670（退出码 " + std::to_string(result.code) + "）：\n" + output);
  require(contains(output, "期望 fs_read(\"notes.txt\")") &&
              contains(output, "实际 fs_read(\"other.txt\")"),
          "错序消息没有写清期望与实际：\n" + output);
}

void missing_entry_is_t0671() {
  Scratch scratch;
  scratch.write("tape.json",
                "{\n  \"format\": \"thesis-tape\",\n  \"version\": 1,\n  \"calls\": [\n"
                "    {\"cap\": \"Fs\", \"op\": \"fs_read\", \"args\": [\"notes.txt\"], "
                "\"result\": {\"status\": \"ok\", \"text\": \"a\\n\"}}\n  ]\n}\n");
  scratch.write("missing.ths", R"THS(fn twice(fs: Fs) -> Result<Text, IoError>
  intent "磁带只有一条 fs_read，第二次调用是缺项。"
  example twice(replay_fs("tape.json")) => Ok("unused")
  otherwise → match fs_read(fs, "notes.txt")
    Result.Err(e) → Err(e)
    Result.Ok(_) → fs_read(fs, "notes.txt")
)THS");
  ScopedCwd cwd(scratch.path);
  const auto result = run({"test", "missing.ths"});
  require(result.code != 0, "缺项应当失败");
  const std::string output = result.stdoutText + result.stderrText;
  require(contains(output, "T0671") && contains(output, "磁带缺项"),
          "缺项没有报 T0671：\n" + output);
  require(contains(output, "第 2 次调用"), "缺项消息没有写第几次调用：\n" + output);
}

void broken_tape_is_t0672() {
  Scratch scratch;
  const std::vector<std::string> broken = {
      "{\"format\": \"not-a-tape\", \"version\": 1, \"calls\": []}\n",
      "{\"format\": \"thesis-tape\", \"version\": 2, \"calls\": []}\n",
      "{\"format\": \"thesis-tape\", \"version\": 1, \"calls\": [{\"cap\": \"Fs\"}]}\n",
      "not json at all\n",
  };
  const char *program = R"THS(fn probe(fs: Fs) -> Bool
  intent "磁带坏了应当在构造时就停下。"
  example probe(replay_fs("tape.json")) => true
  otherwise → fs_exists(fs, "x")
)THS";
  scratch.write("probe.ths", program);
  for (size_t i = 0; i < broken.size(); ++i) {
    scratch.write("tape.json", broken[i]);
    ScopedCwd cwd(scratch.path);
    const auto result = run({"test", "probe.ths"});
    require(result.code != 0, "坏磁带 " + std::to_string(i) + " 应当失败");
    const std::string output = result.stdoutText + result.stderrText;
    require(contains(output, "T0672") && contains(output, "磁带不可用"),
            "坏磁带 " + std::to_string(i) + " 没有报 T0672：\n" + output);
  }
}

void fixture_tapes_pass() {
  // ctest 的工作目录是 cpp/；夹具磁带在 fixtures/tapes/。
  const auto result = run({"test", "../examples/record_replay.ths"});
  require(result.code == 0 && contains(result.stdoutText, "10 个例子通过"),
          "仓内磁带夹具没有全部通过：\n" + result.stderrText + result.stdoutText);
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "用法: record_replay_tests <thesis 可执行文件路径>\n");
    return 2;
  }
  exe = argv[1];
  recording_then_replay_matches();
  wrong_order_is_t0670();
  missing_entry_is_t0671();
  broken_tape_is_t0672();
  fixture_tapes_pass();
  std::printf("录制重放：%d 个失败\n", failures);
  return failures == 0 ? 0 : 1;
}
