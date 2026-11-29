// `thesis new <目录>`（ROADMAP 2.8）。
//
// 只做一件事：让「装完到跑出结果」之间没有空档。生成两个文件就够 ——
// `thesis.toml` 与 `src/main.ths`，后者已经是可运行、可测、带 `intent` 与
// `example` 的完整程序，所以 `thesis run` / `test` 立刻能用，不需要作者先
// 理解包布局。
//
// 写完立刻用 `parseManifest` 读回来验一遍：包名合不合法由**已有的**那条规则
// 判定，这里不复制一份字符集。不合法的名字在落盘后马上被删掉，不留半成品。
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>

#include "error.h"
#include "package.h"

namespace thesis {
namespace {

namespace fs = std::filesystem;

/// 默认包名取目录名：`thesis new my-tool` 得到 `my-tool`。
std::string defaultPackageName(const fs::path &dir) {
  std::string name = dir.filename().generic_string();
  if (name.empty()) name = dir.parent_path().filename().generic_string();
  return name;
}

std::string starterProgram() {
  return
      "fn greet(name: Text) -> Text\n"
      "  intent \"把名字拼进一句问候；这就是「例子即规格」里最小的一条。\"\n"
      "  example greet(\"world\") => \"hello, world\"\n"
      "  otherwise → \"hello, \" + name\n"
      "\n"
      "fn main(out: Console) -> Unit\n"
      "  intent \"打印一行问候。\"\n"
      "  example main(fake_console()) => ()\n"
      "  otherwise → println(out, greet(\"thesis\"))\n";
}

std::string starterManifest(const std::string &name) {
  return "# thesis.toml。字段说明见 cpp/docs/packages.md。\n"
         "[package]\n"
         "name = \"" + name + "\"\n"
         "edition = \"2027\"\n"
         "version = \"0.1.0\"\n";
}

}  // namespace

int cmdNew(const std::vector<std::string> &args, std::ostream &out) {
  if (args.empty())
    throw ThesisError("new 需要一个目录名")
        .withHint("例子：thesis new hello（在当前目录建一个 hello/ 包）");
  if (args.size() > 1)
    throw ThesisError("new 只接受一个目录名，多出来的是: " + args[1]);

  const fs::path dir = args[0];
  std::error_code ec;
  if (!fs::exists(dir, ec) && !fs::create_directories(dir, ec))
    throw ThesisError("建不了目录: " + dir.generic_string() + "（" + ec.message() + "）");

  const fs::path manifest = dir / "thesis.toml";
  const fs::path entry = dir / "src" / "main.ths";
  // 只在目录**空**的时候生成。这里不提示「要不要覆盖」：覆盖别人的
  // `src/main.ths` 是这类脚手架能犯的最坏的错，而删掉重来只要一条 `rm -rf`。
  if (fs::exists(manifest, ec) || fs::exists(entry, ec))
    throw ThesisError("目录里已经有包了: " + dir.generic_string())
        .withHint("换一个目录名，或者先删掉现有的 " + manifest.generic_string());

  writeTextFile(manifest, starterManifest(defaultPackageName(dir)));
  writeTextFile(entry, starterProgram());
  try {
    // 名字的合法性交给真正的解析器判定（`parseManifest` 报 T0468 等带位置的错）。
    (void)parseManifest(manifest);
  } catch (...) {
    fs::remove(manifest, ec);
    fs::remove(entry, ec);
    fs::remove(dir / "src", ec);
    fs::remove(dir, ec);
    throw;
  }

  out << "建好了 " << dir.generic_string() << "\n"
      << "  " << manifest.generic_string() << "\n"
      << "  " << entry.generic_string() << "\n"
      << "\n下一步：\n"
      << "  thesis test " << dir.generic_string() << "    # 跑 example\n"
      << "  thesis run  " << (dir / "src" / "main.ths").generic_string() << "\n";
  return 0;
}

}  // namespace thesis
