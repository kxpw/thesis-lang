// IR → 目标文件:NewPM 优化 + TargetMachine 出码。
//
// 这一步以前是「把 IR 文本写给 llc 子进程」。现在是进程内的:同一份 LLVM,
// 少一次序列化/反序列化,少一个必须装到 PATH 上的可执行文件,
// 而且优化后的 IR 和最终机器码之间不再有「文本」这个中间人。
#pragma once

#include <memory>
#include <string>

#include "llvm/IR/Module.h"

#include "thesis/debug_info.h"

namespace thesis {

/// 初始化目标后端(幂等,只在第一次调用时真正做事)。
void ensureTargetsInitialized();

/// 优化 + 出 `.obj`。出错时抛 `ThesisError`；非法 IR 的诊断会带上 IR。
void emitObjectFile(llvm::Module &module, const std::string &objPath);

/// 只校验模块,不出码。`thesis check` 用它:发射器产出的 IR 不合法,说明前端放过了
/// 一个不该放过的程序 —— 这件事应该在 `check` 就知道,而不是等到 `test`。
void verifyIR(llvm::Module &module);

/// 只跑优化,不落盘。给 `emit` 命令用:打印的是优化前的 IR,
/// 因为那一层才是前端直接生成的东西,出了问题好定位。
std::string moduleToIR(llvm::Module &module);

}  // namespace thesis
