// 5.3 ②：「唯一所有者免计」之后的 IR 回归门。
//
// 这个测试不跑程序，只读 `thesis emit` 的文本：纯标量函数（Int / Bool /
// Float，没有 Text 也没有 List / Map / Set）的函数体里不允许出现计数调用。
// 计数调用有三种写法，必须都算上：
//
//   1. 直接调用 `@thesis_retain` / `@thesis_release` / `@thesis_alloc`；
//   2. 经类型专用的包装 `@__thesis_value_retain_N`、`@__thesis_value_release_N`；
//   3. 集合/递归值的分配入口 `@thesis_list_alloc`、`@thesis_collection_new_typed`。
//
// 只查第 1 种会漏掉 `return param` 这种最常见的形状（它走第 2 种）。
//
// 带 Text / List / Map 的函数**不设门**：last-use（ROADMAP 2.10）还没落地，
// 当前实现就是会 retain。这里把实测计数打印出来，作为 2.10 的对照基线；
// specs/verifications/PHASE-5.3.md 记录同一组数字。
//
// 编译器的语义不能为了这个测试改变：纯标量函数今天的计数调用数本来就是 0，
// 这个门只是把它钉住，防止以后某次改动悄悄把堆路径混进标量路径。

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "thesis/toolchain.h"

namespace {

using thesis::ProcResult;
using thesis::captureProcess;

struct Counts {
  int directRetain = 0;
  int directRelease = 0;
  int directAlloc = 0;
  int wrappedRetain = 0;
  int wrappedRelease = 0;
  int heapAlloc = 0;

  int retain() const { return directRetain + wrappedRetain; }
  int release() const { return directRelease + wrappedRelease; }
  int alloc() const { return directAlloc + heapAlloc; }
  bool clean() const { return retain() == 0 && release() == 0 && alloc() == 0; }
};

bool startsWith(const std::string &text, const char *prefix) {
  const std::string p(prefix);
  return text.size() >= p.size() && text.compare(0, p.size(), p) == 0;
}

/// 从 `call ... @callee(` 里取出 callee；不是调用行就给空串。
std::string calleeOf(const std::string &line) {
  if (line.find("call ") == std::string::npos) return {};
  const size_t at = line.find('@');
  if (at == std::string::npos) return {};
  size_t end = at + 1;
  while (end < line.size()) {
    const char c = line[end];
    if (c == '(' || c == ')' || c == ',' || c == ' ' || c == '\t') break;
    ++end;
  }
  return line.substr(at + 1, end - at - 1);
}

void countCall(const std::string &callee, Counts &counts) {
  if (callee == "thesis_retain") ++counts.directRetain;
  else if (callee == "thesis_release") ++counts.directRelease;
  else if (callee == "thesis_alloc") ++counts.directAlloc;
  else if (startsWith(callee, "__thesis_value_retain_") || callee == "__thesis_edge_retain")
    ++counts.wrappedRetain;
  else if (startsWith(callee, "__thesis_value_release_") || callee == "__thesis_edge_release")
    ++counts.wrappedRelease;
  else if (callee == "thesis_list_alloc" || callee == "thesis_collection_new_typed" ||
           callee == "thesis_concat")
    ++counts.heapAlloc;
}

struct Function {
  std::string name;
  Counts counts;
};

std::vector<Function> scanFunctions(const std::string &ir) {
  std::vector<Function> functions;
  size_t pos = 0;
  Function *current = nullptr;
  while (pos <= ir.size()) {
    size_t end = ir.find('\n', pos);
    if (end == std::string::npos) end = ir.size();
    const std::string line = ir.substr(pos, end - pos);
    pos = end + 1;

    if (startsWith(line, "define ")) {
      const size_t at = line.find('@');
      const size_t open = line.find('(', at == std::string::npos ? 0 : at);
      if (at != std::string::npos && open != std::string::npos) {
        Function fn;
        fn.name = line.substr(at + 1, open - at - 1);
        functions.push_back(std::move(fn));
        current = &functions.back();
      } else {
        current = nullptr;
      }
      continue;
    }
    if (line == "}") {
      current = nullptr;
      continue;
    }
    if (current != nullptr) countCall(calleeOf(line), current->counts);
    if (end == ir.size()) break;
  }
  return functions;
}

const Function *findFunction(const std::vector<Function> &functions, const std::string &name) {
  for (const Function &fn : functions) {
    if (fn.name == name) return &fn;
  }
  return nullptr;
}

int g_failures = 0;

void fail(const std::string &what) {
  ++g_failures;
  std::printf("  FAIL %s\n", what.c_str());
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "用法: ir_scalar_tests <thesis 可执行文件>\n");
    return 2;
  }
  const char *fixture = "tests/fixtures/ir_scalar.ths";
  const ProcResult result = captureProcess(argv[1], {"emit", fixture});
  if (result.code != 0) {
    std::fprintf(stderr, "thesis emit 失败（退出码 %lld）\n%s\n%s\n",
                 static_cast<long long>(result.code), result.stdoutText.c_str(),
                 result.stderrText.c_str());
    return 2;
  }

  const std::vector<Function> functions = scanFunctions(result.stdoutText);
  if (functions.empty()) {
    std::fprintf(stderr, "IR 里一个函数都没找到：扫描器坏了，先修测试\n");
    return 2;
  }

  // 纯标量：Int / Bool / Float，无 Text、无集合。计数调用必须全部为 0。
  const std::vector<std::string> pure = {"f__add", "f__is_even", "f__scale", "f__fib",
                                         "f__sum_to", "f__classify"};
  // 只读借用：签名带 Text / List，但函数体只读、不保存、不返回。
  // 这是 6.3 的「只读传参不动计数」门：retain / release / alloc 都必须为 0。
  const std::vector<std::string> borrowed = {"f__borrow_text_len", "f__borrow_list_len"};
  // 堆值：记录当前实际计数，作为 last-use（2.10）的基线，不设阈值。
  const std::vector<std::string> heap = {"f__keep", "f__pack", "f__tally"};

  std::printf("纯标量函数（门槛：retain / release / alloc 都为 0）\n");
  std::printf("  %-16s %8s %8s %8s   %s\n", "函数", "retain", "release", "alloc", "直接调用");
  for (const std::string &name : pure) {
    const Function *fn = findFunction(functions, name);
    if (fn == nullptr) {
      fail("IR 里找不到 " + name + "（fixture 改了？）");
      continue;
    }
    std::printf("  %-16s %8d %8d %8d   retain=%d release=%d alloc=%d\n", fn->name.c_str(),
                fn->counts.retain(), fn->counts.release(), fn->counts.alloc(),
                fn->counts.directRetain, fn->counts.directRelease, fn->counts.directAlloc);
    if (!fn->counts.clean()) {
      fail(name + " 的 IR 里有计数调用");
    }
  }

  std::printf("\n只读借用（门槛：retain / release / alloc 都为 0）\n");
  std::printf("  %-20s %8s %8s %8s\n", "函数", "retain", "release", "alloc");
  for (const std::string &name : borrowed) {
    const Function *fn = findFunction(functions, name);
    if (fn == nullptr) {
      fail("IR 里找不到 " + name + "（fixture 改了？）");
      continue;
    }
    std::printf("  %-20s %8d %8d %8d\n", fn->name.c_str(), fn->counts.retain(),
                fn->counts.release(), fn->counts.alloc());
    if (!fn->counts.clean()) fail(name + " 只读借用却改了计数");
  }

  std::printf("\n堆值函数（只记录，不断言：last-use / 唯一所有者免计仍归 2.10）\n");
  std::printf("  %-16s %8s %8s %8s   %s\n", "函数", "retain", "release", "alloc", "直接调用");
  bool sawHeapCounts = false;
  for (const std::string &name : heap) {
    const Function *fn = findFunction(functions, name);
    if (fn == nullptr) {
      fail("IR 里找不到 " + name + "（fixture 改了？）");
      continue;
    }
    std::printf("  %-16s %8d %8d %8d   retain=%d release=%d alloc=%d\n", fn->name.c_str(),
                fn->counts.retain(), fn->counts.release(), fn->counts.alloc(),
                fn->counts.directRetain, fn->counts.directRelease, fn->counts.directAlloc);
    sawHeapCounts = sawHeapCounts || !fn->counts.clean();
  }
  if (!sawHeapCounts) {
    fail("堆值函数一个计数调用都没有：扫描器或 fixture 不对，基线不可信");
  }

  if (g_failures != 0) {
    std::printf("\n%d 项失败\n", g_failures);
    return 1;
  }
  std::printf("\nIR 门通过：纯标量 6 个 + 只读借用 2 个，计数调用 0\n");
  return 0;
}
