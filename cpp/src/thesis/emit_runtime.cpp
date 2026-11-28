#include "thesis/emit_internal.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {
void Emitter::pushScope() { scopeStack_.push_back({scope_, slots_, slotTy_, writable_}); }
void Emitter::popScope() {
  auto saved = std::move(scopeStack_.back()); scopeStack_.pop_back();
  scope_ = std::move(saved.scope); slots_ = std::move(saved.slots);
  slotTy_ = std::move(saved.slotTy); writable_ = std::move(saved.writable);
}
llvm::AllocaInst *Emitter::createEntryAlloca(llvm::Type *type, const std::string &name) {
  auto &entry = builder_.GetInsertBlock()->getParent()->getEntryBlock();
  llvm::IRBuilder<> at(&entry, entry.getFirstInsertionPt()); return at.CreateAlloca(type, nullptr, name);
}
void Emitter::closeTo(llvm::BasicBlock *target) {
  if (!builder_.GetInsertBlock()->getTerminatorOrNull()) builder_.CreateBr(target);
}
llvm::Constant *Emitter::stringConstant(const std::string &text) {
  auto found = stringPool_.find(text); if (found != stringPool_.end()) return found->second;
  auto *bytes = llvm::ConstantDataArray::getString(ctx_, text, true);
  auto *value = llvm::ConstantStruct::getAnon({llvm::ConstantInt::get(i32_, 0),
      llvm::ConstantInt::get(i32_, 1), llvm::ConstantInt::get(i64_, text.size()), bytes});
  auto *global = new llvm::GlobalVariable(mod_, value->getType(), true, llvm::GlobalValue::PrivateLinkage,
      value, ".text." + std::to_string(stringCounter_++)); global->setAlignment(llvm::Align(8));
  auto *payload = llvm::ConstantExpr::getInBoundsGetElementPtr(value->getType(), global,
      llvm::ArrayRef<llvm::Constant *>{llvm::ConstantInt::get(i32_, 0), llvm::ConstantInt::get(i32_, 2)});
  stringPool_[text] = payload; return payload;
}
llvm::Constant *Emitter::rawStringConstant(const std::string &text) {
  auto found = rawStringPool_.find(text); if (found != rawStringPool_.end()) return found->second;
  auto *value = llvm::ConstantDataArray::getString(ctx_, text, true);
  auto *global = new llvm::GlobalVariable(mod_, value->getType(), true, llvm::GlobalValue::PrivateLinkage,
      value, ".raw." + std::to_string(stringCounter_++));
  auto *raw = llvm::ConstantExpr::getInBoundsGetElementPtr(value->getType(), global,
      llvm::ArrayRef<llvm::Constant *>{llvm::ConstantInt::get(i32_, 0), llvm::ConstantInt::get(i32_, 0)});
  rawStringPool_[text] = raw; return raw;
}
llvm::Constant *Emitter::emptyListConstant() {
  if (emptyList_) return emptyList_;
  auto *value = llvm::ConstantStruct::getAnon({llvm::ConstantInt::get(i32_, 0),
      llvm::ConstantInt::get(i32_, 4), llvm::ConstantInt::get(i64_, 0), llvm::ConstantInt::get(i64_, 0)});
  auto *global = new llvm::GlobalVariable(mod_, value->getType(), true, llvm::GlobalValue::PrivateLinkage, value, ".empty.list");
  global->setAlignment(llvm::Align(8));
  emptyList_ = llvm::ConstantExpr::getInBoundsGetElementPtr(value->getType(), global,
      llvm::ArrayRef<llvm::Constant *>{llvm::ConstantInt::get(i32_, 0), llvm::ConstantInt::get(i32_, 2)});
  return emptyList_;
}
bool Emitter::isText(const Ty &t) { return t.kind == Ty::Text || t.kind == Ty::Path; }
llvm::Function *Emitter::runtimeFn(const std::string &name, llvm::FunctionType *type) {
  auto *function = mod_.getFunction(name); if (function) return function;
  function = llvm::Function::Create(type, llvm::GlobalValue::ExternalLinkage, name, mod_);
  runtimeFns_[name] = function; return function;
}
void Emitter::emitRuntime() {
  auto declare = [&](const char *name, llvm::Type *ret, std::initializer_list<llvm::Type *> args) {
    runtimeFn(name, llvm::FunctionType::get(ret, llvm::ArrayRef<llvm::Type *>(args), false));
  };
  declare("thesis_trap", voidTy_, {ptr_, ptr_, i64_, ptr_});
  declare("thesis_stack_init", voidTy_, {ptr_});
  declare("thesis_stack_check", voidTy_, {ptr_, i64_, ptr_});
  // 调用链（4.6 / 6.5）：入口登记、出口注销、调用点更新行号；`Result` 函数在
  // 出口按 tag 记录错误链；`main` 打完错误值之后打印它。
  declare("thesis_frame_push", voidTy_, {ptr_, ptr_});
  declare("thesis_frame_pop", voidTy_, {});
  declare("thesis_frame_line", voidTy_, {i64_});
  // 6.3 B 期：函数入口 + 循环回边的安全点（runtime/sched.cpp）。没有 worker
  // 时是一条空返回；有任务时检查本 worker 的 yield 请求。
  declare("thesis_safepoint", voidTy_, {});
  declare("thesis_err_note", voidTy_, {i32_});
  declare("thesis_err_chain_print", voidTy_, {});
  declare("thesis_test_only", i64_, {});
  declare("thesis_alloc", ptr_, {i32_, i64_});
  declare("thesis_retain", ptr_, {ptr_}); declare("thesis_release", voidTy_, {ptr_});
  // 6.1：三态计数与任务运行期（runtime/task.cpp）。
  declare("thesis_share", voidTy_, {ptr_});
  declare("thesis_task_context_new", ptr_, {i64_});
  declare("thesis_spawn", ptr_, {ptr_, ptr_, i64_, ptr_});
  declare("thesis_join", ptr_, {ptr_});
  // 并发 B 期切片：带截止时刻的等待，以及有界通道的五条原语
  // （runtime/task.cpp 的 `thesis_join_until`、runtime/channel.cpp）。
  declare("thesis_join_until", i64_, {ptr_, ptr_, i64_});
  declare("thesis_channel_new", ptr_, {i64_, i64_, ptr_});
  declare("thesis_channel_send", i64_, {ptr_, ptr_});
  declare("thesis_channel_recv", i64_, {ptr_, ptr_});
  declare("thesis_channel_close", voidTy_, {ptr_});
  declare("thesis_channel_destroy", voidTy_, {ptr_});
  declare("thesis_task_destroy", voidTy_, {ptr_});
  declare("thesis_drain", voidTy_, {}); declare("thesis_live_objects", i64_, {}); declare("thesis_live_bytes", i64_, {});
  declare("thesis_builtin_type_info", ptr_, {i32_});
  declare("thesis_list_alloc", ptr_, {i32_, i64_, i64_});
  declare("thesis_text_data", ptr_, {ptr_}); declare("thesis_text_byte_length", i64_, {ptr_});
  declare("thesis_concat", ptr_, {ptr_, ptr_});
  declare("thesis_env_get", ptr_, {ptr_}); declare("thesis_path_join", ptr_, {ptr_, ptr_});
  declare("thesis_path_name", ptr_, {ptr_});
  // ROADMAP 7.6：路径匹配（纯）与 `Env` 能力的三条。`thesis_env_get` 还在，
  // 但语言层不再直接调它 —— 它现在是「真 OS 环境」的原语，合流在
  // `thesis_env_lookup` 里（runtime/env.cpp）。
  declare("thesis_path_match", i64_, {ptr_, ptr_});
  declare("thesis_env_lookup", ptr_, {ptr_, ptr_});
  declare("thesis_fake_env_new", ptr_, {});
  declare("thesis_fake_env_var", ptr_, {ptr_, ptr_, ptr_}); declare("thesis_text_len", i64_, {ptr_});
  declare("thesis_text_slice", ptr_, {ptr_, i64_, i64_}); declare("thesis_text_contains", i1_, {ptr_, ptr_});
  declare("thesis_text_from_int", ptr_, {i64_}); declare("thesis_text_parse_int", i64_, {ptr_, ptr_});
  declare("thesis_text_from_float", ptr_, {doubleTy_});
  declare("thesis_text_parse_float", i64_, {ptr_, ptr_});
  declare("thesis_format_float", voidTy_, {ptr_, doubleTy_});
  declare("thesis_text_equal", i64_, {ptr_, ptr_}); declare("thesis_text_compare", i64_, {ptr_, ptr_});
  runtimeFn("printf", llvm::FunctionType::get(i32_, {ptr_}, true));
  // `println` 写完一行后 flush（`emit_calls.cpp` 的 `println` 分支）：被管道接住时
  // stdout 是块缓冲的，服务器打印「监听在哪个端口」必须立刻可见。
  declare("fflush", i32_, {ptr_});
  declare("thesis_collection_singleton_typed", ptr_, {ptr_, ptr_, ptr_});
  declare("thesis_collection_update_take", ptr_, {ptr_, i64_, ptr_, ptr_});
  declare("thesis_collection_has", i64_, {ptr_, ptr_});
  declare("thesis_collection_read_copy", i64_, {ptr_, ptr_, ptr_});
  declare("thesis_collection_at_copy", voidTy_, {ptr_, i64_, ptr_, ptr_});
  declare("thesis_collection_next_copy", voidTy_, {ptr_, ptr_, ptr_, ptr_});
  declare("thesis_collection_size", i64_, {ptr_});
  declare("thesis_collection_equal", i64_, {ptr_, ptr_});
  declare("thesis_collection_reset_copy_stats", voidTy_, {});
  declare("thesis_collection_copy_count", i64_, {});
  declare("thesis_collection_copy_bytes", i64_, {});
  declare("thesis_list_append_take", ptr_, {ptr_, i32_, i64_, ptr_});
  declare("thesis_list_set_take", ptr_, {ptr_, i64_, i32_, i64_, ptr_});
  declare("thesis_format_raw", voidTy_, {ptr_, ptr_}); declare("thesis_format_text", voidTy_, {ptr_, ptr_});
  // `Bytes` 走 `valuePrinterFor` 的 `thesis_format_bytes`（`emit_format.cpp`），
  // 它在发射 example 驱动时就按名字取用 —— 同下面三个数值格式化的理由，漏声明
  // 就是 `CreateCall(nullptr)` 段错误，而不是一条诊断。
  declare("thesis_format_bytes", voidTy_, {ptr_, ptr_});
  declare("thesis_format_int", voidTy_, {ptr_, i64_}); declare("thesis_format_collection", voidTy_, {ptr_, ptr_});
  declare("thesis_test_open", ptr_, {ptr_, i64_}); declare("thesis_test_open_leak", ptr_, {ptr_, i64_});
  declare("thesis_test_record", voidTy_, {ptr_, i64_, i64_, ptr_, ptr_, ptr_});
  declare("thesis_test_leaks", voidTy_, {ptr_, i64_, i64_, i64_, i64_, i64_});
  declare("thesis_test_close", voidTy_, {ptr_});
  // ROADMAP 7.4 的三个数值类型：**格式化**和 **Text 转换**是无条件声明的。
  //
  // 为什么这两个例外（而其余数值原语按需声明）：`valuePrinterFor` /
  // `valueDescriptor` 在发射 example 的驱动时就要按名字找它们，那时代码块里
  // 可能一个数值调用都没有 —— `getFunction` 拿不到就会返回 null，然后
  // `CreateCall` 拿 null 当被调用者，**段错误**（而不是一条能看的诊断）。
  // 声明两个 `void`/`ptr` 函数不会改变任何程序的行为，因为没人引用它们时
  // LLVM 会把未使用的声明直接丢掉。
  declare("thesis_format_decimal", voidTy_, {ptr_, ptr_});
  declare("thesis_text_from_decimal", ptr_, {ptr_});
  declare("thesis_format_bigint", voidTy_, {ptr_, ptr_});
  declare("thesis_text_from_bigint", ptr_, {ptr_});
  declare("thesis_format_floatarray", voidTy_, {ptr_, ptr_});
  declare("thesis_text_from_floatarray", ptr_, {ptr_});
  (void)decimalTy_;
}
}  // namespace thesis::emit_detail
