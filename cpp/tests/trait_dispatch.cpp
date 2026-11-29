// 4.3 的规格锚点：trait 是静态分发，没有运行期查表。
//
// LANGUAGE.md §3.5.4 承诺了三件事，这个测试逐条钉住：
//   1. 泛型函数按具体类型**单态化**（每个实例是独立的 `define`）；
//   2. 分发点是**接收者**的静态类型，所以调 `Measure.measure(x)` 生成的是
//      **直接调用**，模块里没有任何间接调用；
//   3. 规格里「明确不做」的那几样是**硬错误**，不是静默接受。
//
// 第 2 条用「全模块零间接调用」来验。这是否定式断言，单独用它不够——
// 发射器改名或整体不发射也能让它假通过——所以配了第 1 条（符号确实存在）
// 和运行结果（真的算出 42）一起看。
//
// 注意符号名是**转义过的**：`measured` 在 IR 里长成
// `f____generic_463a…#measured|3:Int[]`，其中 `#measured|` 被编码成
// 十六进制（`236d656173757265647c`）。所以这里**不能**按字面找名字，
// 只按结构断言。
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "thesis/toolchain.h"

namespace {

int failures = 0;

void check(bool ok, const char *what, const std::string &detail = {}) {
  if (ok) return;
  ++failures;
  std::printf("FAIL %s\n%s\n", what, detail.c_str());
}

/// 数「不是直接调用」的形状：`call <ty> %foo(`（寄存器里的函数指针）。
/// `call i64 @f(...)` 是直接调用。按行判，避免跨行误配。
size_t indirectCalls(const std::string &ir) {
  size_t n = 0;
  size_t i = 0;
  while ((i = ir.find("call ", i)) != std::string::npos) {
    const size_t end = ir.find('\n', i);
    const std::string line = ir.substr(i, end == std::string::npos ? std::string::npos : end - i);
    if (line.find('@') == std::string::npos) ++n;
    i = end == std::string::npos ? ir.size() : end;
  }
  return n;
}

size_t countOccurrences(const std::string &hay, const std::string &needle) {
  size_t n = 0;
  for (size_t i = hay.find(needle); i != std::string::npos; i = hay.find(needle, i + 1)) ++n;
  return n;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::printf("用法: trait_dispatch_tests <thesis 可执行文件>\n");
    return 2;
  }
  const std::string exe = argv[1];
  const auto dir = std::filesystem::temp_directory_path() / "thesis-trait-dispatch";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);

  const auto write = [&](const char *name, const std::string &src) {
    const auto path = dir / name;
    std::ofstream out(path, std::ios::binary);
    out << src;
    out.close();
    return path.string();
  };

  const std::string program = R"THS(trait Measure
  fn measure(self: Self) -> Int

impl Measure for Int
  fn measure(self: Int) -> Int
    intent "measure an integer"
    example measure(1) => 2
    otherwise → self + 1

fn measured<T: Measure>(x: T) -> Int
  intent "dispatch a constrained method"
  otherwise → Measure.measure(x)

fn main(out: Console) -> Unit
  intent "static dispatch probe"
  otherwise → println(out, measured(41))
)THS";
  const auto file = write("sd.ths", program);

  const auto ir = thesis::captureProcess(exe, {"emit", file});
  check(ir.code == 0, "emit 应该成功", ir.stderrText);
  const std::string &text = ir.stdoutText;

  // ① 单态化确实发生了：IR 里要有 ≥2 个 `____generic_` 符号（一份是
  //    `measured<Int>`，一份是 `Measure.measure` 对 Int 的实现）。
  check(countOccurrences(text, "____generic_") >= 2,
        "泛型与 trait 方法都应该被单态化（IR 里至少两个 ____generic_ 符号）",
        text.substr(0, 300));

  // ② 零间接调用：没有 vtable、没有函数指针表。
  check(indirectCalls(text) == 0, "模块里不应该有间接调用（静态分发）", text);

  // ③ 没有 vtable / 类型标签一类的全局。
  check(text.find("vtable") == std::string::npos, "IR 里不应该出现 vtable");
  check(text.find("typeid") == std::string::npos, "IR 里不应该出现 typeid");

  // ④ 真的算对了：跑起来应该打印 42。前三条都是结构断言，这条是行为断言。
  {
    const auto r = thesis::captureProcess(exe, {"run", file});
    check(r.code == 0, "静态分发程序应该能跑通", r.stderrText);
    check(r.stdoutText.find("42") != std::string::npos,
          "measured(41) 应该得到 42", r.stdoutText + r.stderrText);
  }

  // ⑤ 规格里「明确不做」的那几样必须是硬错误。
  const auto rejects = [&](const char *what, const std::string &src, const char *needle) {
    const auto path = write("reject.ths", src);
    const auto r = thesis::captureProcess(exe, {"check", path});
    const std::string all = r.stdoutText + r.stderrText;
    check(r.code != 0, what, "应该被拒绝，但通过了");
    check(all.find(needle) != std::string::npos, what, all);
  };

  const std::string traitDecl = "trait Measure\n  fn measure(self: Self) -> Int\n";
  // 1.0 之后：泛型 impl 支持，但**兜底**写法（目标是类型参数本身）仍然拒绝。
  rejects("兜底 impl 必须被拒绝（规格明确不做）",
          traitDecl + "impl<T> Measure for T\n  fn measure(self: T) -> Int\n"
                      "    intent \"blanket\"\n    otherwise → 0\n",
          "impl 不支持兜底写法");
  rejects("关联类型必须被拒绝（规格明确不做）", "trait Measure\n  type Item\n",
          "trait 不支持关联类型");
  rejects("trait 类型参数必须被拒绝（规格明确不做）",
          "trait Measure<T>\n  fn measure(self: Self) -> Int\n",
          "trait 不支持类型参数");
  rejects("动态派发必须被拒绝（规格明确不做）",
          traitDecl + "fn value(x: dyn Measure) -> Int\n  intent \"dynamic\"\n  otherwise → 0\n",
          "dyn");

  // ⑥ 缺 impl 的报错必须是中文且带改法——4.3 的「报错中文化」验收项。
  {
    const auto path = write("hint.ths",
                            traitDecl + "enum Reading\n  Value(value: Int)\n"
                                        "fn measured<T: Measure>(v: T) -> Int\n"
                                        "  intent \"missing impl\"\n  otherwise → Measure.measure(v)\n"
                                        "fn main(out: Console) -> Unit\n"
                                        "  intent \"probe\"\n  otherwise → println(out, measured(Reading.Value(1)))\n");
    const auto r = thesis::captureProcess(exe, {"check", path});
    const std::string all = r.stdoutText + r.stderrText;
    check(r.code != 0, "缺 impl 应该被拒绝", "通过了");
    check(all.find("没有实现 Measure") != std::string::npos, "报错要指名缺哪份 impl", all);
    check(all.find("hint:") != std::string::npos, "缺 impl 的报错要带改法 hint", all);
    check(all.find("impl Measure") != std::string::npos, "hint 要写出该补哪份 impl", all);
  }

  std::filesystem::remove_all(dir, ec);
  if (failures == 0) std::printf("ok  trait 静态分发与范围限制（4.3 规格锚点）\n");
  return failures == 0 ? 0 : 1;
}
