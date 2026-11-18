// `Env` 能力（ROADMAP 7.6）的运行期实现。设计见 specs/automation-design.md §3。
//
// 两半：假的（一张宿主表，本文件拥有）与真的（`thesis_env_get`，2.3 就在
// `runtime/text.cpp` 里）。本文件不重写真的那一半 —— 它是「真 OS 环境」的
// 唯一原语，7.6 只是不再让**语言层**直接看到它。
//
// 名字的比较规则**跟平台**（真环境本来就是这样：Windows 的变量名不区分大小写、
// POSIX 区分）。假的那一半照抄这条，是为了让 2.1 标准④「同一个函数在 example
// 里传假的、在 `thesis run` 里拿真的行为一致」在 `Env` 上也成立。

#include "env.h"

#include <cstdint>
#include <map>
#include <string>

#include "memory.h"

#ifdef _WIN32
#include <cctype>
#endif

// text.cpp 里的构造函数（和 process.cpp / capability.cpp 一样按 ABI 声明）。
extern "C" void *thesis_text_from_utf8(const char *bytes, int64_t length) noexcept;

namespace {

std::string borrowedText(const void *text) {
  if (text == nullptr) return {};
  return std::string(thesis_text_data(text),
                     static_cast<size_t>(thesis_text_byte_length(text)));
}

/// 假的 `Env`：名字 → 值。**空表里每个名字都是「未设置」**。
struct FakeEnv {
  std::map<std::string, std::string> vars;
};

/// 查表用的键。Windows 上转成小写（`GetEnvironmentVariableA` 不区分大小写），
/// POSIX 上原样 —— 两边都跟着真环境的规则走。
std::string keyFor(const std::string &name) {
#ifdef _WIN32
  std::string folded = name;
  for (char &c : folded) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return folded;
#else
  return name;
#endif
}

}  // namespace

extern "C" {

void *thesis_fake_env_new() noexcept { return new FakeEnv(); }

void *thesis_fake_env_var(void *env, const void *name, const void *value) noexcept {
  if (env == nullptr) return nullptr;
  auto *fake = static_cast<FakeEnv *>(env);
  fake->vars[keyFor(borrowedText(name))] = borrowedText(value);
  return env;
}

void *thesis_env_lookup(void *env, const void *name) noexcept {
  // 假的那一半：查表。找不到 = null（`Option.None`）；空串仍然是一个值
  // （`Some("")`）—— 1.9 的裁定，和真环境那边一致。
  if (env != nullptr) {
    auto *fake = static_cast<FakeEnv *>(env);
    const auto found = fake->vars.find(keyFor(borrowedText(name)));
    if (found == fake->vars.end()) return nullptr;
    const std::string &value = found->second;
    // `c_str()`（而不是 `data()`）：空串也要拿到一个合法指针 ——
    // 「设为空」是 `Some("")`，不是 `None`。
    return thesis_text_from_utf8(value.c_str(), static_cast<int64_t>(value.size()));
  }
  // 真的那一半：2.3 的 `thesis_env_get` 一行不改地复用。
  return thesis_env_get(name);
}
}