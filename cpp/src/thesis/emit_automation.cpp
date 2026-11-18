// ROADMAP 7.6「自动化」的发射：路径匹配与 `Env` 能力。
//
// 为什么单开一个文件：`emit_calls.cpp` 的分派函数已经很长，而这两组内建的
// 形状差别很大 —— `path_match` 是纯的（一次运行期调用 + 一个 `!= 0`），
// `env_get` 要装配一个 `Option<Text>`，假 `Env` 要分配一张宿主表。
// 分派（三行 `if`）留在 `emit_calls.cpp`，组装留在本文件，和 4.5 的
// `emit_stdlib2.cpp` 同一个分工。
//
// 这里的东西都不碰「真假能力怎么编码」这条规则：`null` = 真 OS 环境、
// 非 null = 假句柄（specs/capability-design.md §4）。真正把两半合起来的是
// 运行期入口 `thesis_env_lookup`（runtime/env.cpp）。
#include "thesis/emit_internal.h"

#include <string>

#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"

namespace thesis::emit_detail {

/// `path_match(pattern: Text, path: Text) -> Bool`。
///
/// 它是**纯**内建：不读目录、不读文件、不碰环境。所以这里没有能力形参、
/// 也没有「真假」两条路 —— 两个实参都是借用的 `Text`，运行期只比较字节内容。
llvm::Value *Emitter::emitPathMatch(const Expr &e) {
  llvm::Value *pattern = emitArgument(e.argAt(0)).ir;
  llvm::Value *path = emitArgument(e.argAt(1)).ir;
  auto *matched = builder_.CreateCall(
      runtimeFn("thesis_path_match",
                llvm::FunctionType::get(i64_, {ptr_, ptr_}, false)),
      {pattern, path}, "path.matched");
  // 0 = 不匹配。`Bool` 在 IR 里是 i1（和 `thesis_text_contains` 的形状相同），
  // 所以这里是一次 `!= 0`。
  return builder_.CreateICmpNE(matched, llvm::ConstantInt::get(i64_, 0), "path.match");
}

/// `env_get(env: Env, name: Text) -> Option<Text>`。
///
/// 运行期用 `null` 表示「未设置」；空串仍然是 `Some("")`（1.9 的裁定，
/// `thesis_env_get` 里那句注释说的也是这件事）。两半的合流在
/// `thesis_env_lookup(env, name)`：`env == null` 走真 OS 环境，否则走假句柄
/// 那张宿主表 —— 两边都是「按名字查一个值」，所以发射层不需要知道真假。
llvm::Value *Emitter::emitEnvGet(const Expr &e) {
  llvm::Value *env = emitArgument(e.argAt(0)).ir;
  llvm::Value *name = emitArgument(e.argAt(1)).ir;
  auto *value = builder_.CreateCall(
      runtimeFn("thesis_env_lookup",
                llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false)),
      {env, name}, "env.value");
  auto *present = builder_.CreateICmpNE(value, llvm::Constant::getNullValue(ptr_));
  llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
  result = builder_.CreateInsertValue(result, builder_.CreateZExt(present, i8_), 0,
                                      "env.some");
  return builder_.CreateInsertValue(result, value, 1, "env.text");
}

/// `fake_env()` / `fake_env_var(env, name, value)` -> `Env`。
///
/// 和 `fake_fs` / `fake_process` 同一个形状：**真的分配一张宿主表**，
/// 返回的指针非 null 就是「假」。这里不能沿用「哨兵指针 1」那条分支 ——
/// 那条路造出来的句柄**没有状态**，而 `fake_env_var` 要往里放东西
/// （设计稿 §3.5 说清楚了为什么 7.6 必须换掉它）。
llvm::Value *Emitter::emitFakeEnv(const Expr &e, const std::string &name) {
  if (name == "fake_env") {
    return builder_.CreateCall(
        runtimeFn("thesis_fake_env_new", llvm::FunctionType::get(ptr_, {}, false)), {},
        "fake.env");
  }
  llvm::Value *env = emitArgument(e.argAt(0)).ir;
  llvm::Value *key = emitArgument(e.argAt(1)).ir;
  llvm::Value *value = emitArgument(e.argAt(2)).ir;
  return builder_.CreateCall(
      runtimeFn("thesis_fake_env_var",
                llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_}, false)),
      {env, key, value}, "fake.env.var");
}

}  // namespace thesis::emit_detail