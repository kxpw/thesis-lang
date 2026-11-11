// Runtime declarations, constants, scopes and ownership.
#include "thesis/emit_internal.h"
#include "thesis/generics.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/APInt.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"

#include "thesis/collections.h"
#include "thesis/error.h"

namespace thesis::emit_detail {

/* ==================================================================== */
/* 作用域                                                              */
/* ==================================================================== */

void Emitter::pushScope() {
  // 四个 map 必须成套保存和恢复 —— 少一个就会发出指向另一个函数栈槽的 load。
  // 用显式的保存栈而不是拷贝:`popScope` 里逐个还原。
  scopeStack_.push_back({scope_, slots_, slotTy_, writable_});
}

void Emitter::popScope() {
  SavedScope saved = std::move(scopeStack_.back());
  scopeStack_.pop_back();
  scope_ = std::move(saved.scope);
  slots_ = std::move(saved.slots);
  slotTy_ = std::move(saved.slotTy);
  writable_ = std::move(saved.writable);
}

llvm::AllocaInst *Emitter::createEntryAlloca(llvm::Type *t, const std::string &name) {
  // 所有 alloca 集中在入口块:同一块里的 alloca 和它的 store 之间不该夹别的
  // 地址计算,否则 SROA / mem2reg 要绕一圈才认得出「这条 load 只有那一条 store」。
  llvm::BasicBlock &entry = builder_.GetInsertBlock()->getParent()->getEntryBlock();
  llvm::IRBuilder<> at(&entry, entry.getFirstInsertionPt());
  return at.CreateAlloca(t, nullptr, name);
}

void Emitter::closeTo(llvm::BasicBlock *target) {
  // 以**当前插入块**为准,不是「体块」:体里最后一条如果是嵌套循环,
  // 插入点已经落在那个内层循环的出口块上了。
  llvm::BasicBlock *here = builder_.GetInsertBlock();
  if (here->getTerminatorOrNull() == nullptr) builder_.CreateBr(target);
}

/* ==================================================================== */
/* 运行时与常量                                                        */
/* ==================================================================== */

llvm::Constant *Emitter::stringConstant(const std::string &text) {
  // memory-design.md §3.2/§3.4: `{ refs = -1 (permanent), size, bytes }`, pointer at bytes,
  // so literals look like every other Text to the runtime but are never counted.
  auto it = stringPool_.find(text);
  if (it != stringPool_.end()) return it->second;
  llvm::Constant *bytes = llvm::ConstantDataArray::getString(ctx_, text, true);
  llvm::Constant *c = llvm::ConstantStruct::getAnon(
      {llvm::ConstantInt::getSigned(i64_, -1), llvm::ConstantInt::get(i64_, text.size()), bytes});
  auto *gv = new llvm::GlobalVariable(mod_, c->getType(), true,
                                      llvm::GlobalValue::PrivateLinkage, c, ".str." + std::to_string(stringCounter_++));
  gv->setAlignment(llvm::Align(8));
  llvm::Constant *payload = llvm::ConstantExpr::getInBoundsGetElementPtr(
      c->getType(), gv, llvm::ArrayRef<llvm::Constant *>{
                           llvm::ConstantInt::get(i32_, 0), llvm::ConstantInt::get(i32_, 2),
                           llvm::ConstantInt::get(i32_, 0)});
  stringPool_[text] = payload;
  return payload;
}

bool Emitter::isText(const Ty &t) { return t.kind == Ty::Text || t.kind == Ty::Path; }

llvm::Value *Emitter::ownText(llvm::Value *v, const Ty &ty) {
  // R2: whoever stores a Text owns one reference. Literals are permanent and fresh
  // runtime results already carry refs == 1; everything else is borrowed, so retain.
  if (v == nullptr || !isText(ty) || llvm::isa<llvm::Constant>(v)) return v;
  if (auto *call = llvm::dyn_cast<llvm::CallInst>(v)) {
    if (llvm::Function *f = call->getCalledFunction()) {
      const llvm::StringRef n = f->getName();
      if (n == "thesis_concat" || n == "thesis_path_join" || n == "thesis_path_name" ||
          n == "thesis_env_get" || n == "thesis_collection_read_text" ||
          n == "thesis_text_slice" || n == "thesis_text_from_int") return v;
      // User functions return Text as an owned reference (emitFunction retains before releasing).
      for (const auto &entry : fns_) if (entry.second == f) return v;
    }
  }
  return builder_.CreateCall(mod_.getFunction("thesis_retain"), {v}, "text.own");
}

llvm::Value *Emitter::listElemKind(const Ty &elem) {
  // 运行期只看得到「元素是不是指针」,看不到具体类型 —— 这是枚举出来的三种情况。
  // 嵌套列表归为 2(递归),因为它的元素本身又是一个 `{len,data}` 结构体,
  // 而结构体里的 `data` 才是要递归释放的那个指针。
  if (elem.kind == Ty::Text || elem.kind == Ty::Path) return llvm::ConstantInt::get(i64_, 1);
  if (elem.kind == Ty::List) return llvm::ConstantInt::get(i64_, 2);
  return llvm::ConstantInt::get(i64_, 0);
}

llvm::Value *Emitter::ownList(llvm::Value *v, const Ty &ty) {
  // R2: 把一个 `List` 值交给活得更久的槽。计数挂在 `data` 上,
  // 所以拆出来 retain 再装回去 —— 新建的缓冲区(`list_new` / `list_append`)
  // 已经带着 refs == 1,不在这条路径上,所以不需要再判断是不是新鲜值。
  if (v == nullptr || ty.kind != Ty::List) return v;
  llvm::Value *data = builder_.CreateExtractValue(v, 1, "list.own.data");
  llvm::Value *kept = builder_.CreateCall(mod_.getFunction("thesis_list_retain"), {data});
  return builder_.CreateInsertValue(v, kept, 1);
}

void Emitter::releaseList(llvm::Value *v, const Ty &ty) {
  // R3: 和 `ownList` 严格成对的减一。null 缓冲区由运行期跳过。
  if (v == nullptr || ty.kind != Ty::List) return;
  llvm::Value *data = builder_.CreateExtractValue(v, 1, "list.drop.data");
  builder_.CreateCall(mod_.getFunction("thesis_list_release"), {data});
}

void Emitter::ownListSlot(llvm::AllocaInst *slot) {
  if (ownedLists_.empty()) return;  // test driver: never released
  // 和 `ownSlot` 一样先置空:在 `let` 真正赋值前就退出的路径读到的必须是
  // 「空列表」而不是未初始化栈 —— 运行期把 null `data` 当作无操作。
  llvm::IRBuilder<> at(slot->getParent(), std::next(slot->getIterator()));
  at.CreateStore(llvm::Constant::getNullValue(listTy_), slot);
  ownedLists_.back().push_back(slot);
}

void Emitter::ownHandleSlot(llvm::AllocaInst *slot) {
  if (ownedHandles_.empty()) return;  // test driver: never released
  // 句柄没有「永久」哨兵值,所以这里**不能**置空初始值 —— null 句柄是合法的
  // 「还没赋值」,而运行期把 null 当成功释放。两者都能容忍提前退出。
  llvm::IRBuilder<> at(slot->getParent(), std::next(slot->getIterator()));
  at.CreateStore(llvm::Constant::getNullValue(ptr_), slot);
  ownedHandles_.back().push_back(slot);
}

llvm::Value *Emitter::ownValue(llvm::Value *v, const Ty &ty) {
  if (ty.kind == Ty::List) return ownList(v, ty);
  if (ty.kind == Ty::Collection) {
    // `Iterator<T>` 也是 `Ty::Collection`,但它的运行期表示**不是** registry 里的
    // 句柄,而是 `emitIterator` 自己 malloc 的 `{count, buffer, cursor}` 状态。
    // 两者类型系统里长得一样,必须靠 `enumName` 分开 —— 否则
    // `thesis_collection_retain` 收到一个不在表里的指针,直接
    // 「invalid collection handle」并 abort。
    if (ty.enumName == "Iterator") return v;
    if (v == nullptr || llvm::isa<llvm::Constant>(v)) return v;
    // R1/R2 的分界线,和 `ownText` 里那条「新鲜调用」的判断同一个道理:
    // `*_new` / `*_empty` 刚造出来的句柄已经带着 refs == 1,槽直接接管那一份就够了;
    // 再 retain 一次就永远降不到零(每轮循环白增一个计数)。
    if (auto *call = llvm::dyn_cast<llvm::CallInst>(v)) {
      if (llvm::Function *f = call->getCalledFunction()) {
        const llvm::StringRef n = f->getName();
        if (n == "thesis_collection_new" || n == "thesis_value_collection_new") return v;
        // 用户函数返回的句柄也是拥有引用(emitFunction 在返回前统一 retain)。
        for (const auto &entry : fns_) if (entry.second == f) return v;
      }
    }
    return builder_.CreateCall(mod_.getFunction("thesis_collection_retain"), {v}, "coll.own");
  }
  return ownText(v, ty);
}

void Emitter::ownSlot(llvm::AllocaInst *slot) {
  // Null in the entry block: an exit reached before this `let` runs releases null, a no-op.
  if (owned_.empty()) return;  // outside a user function body (test driver): never released
  llvm::IRBuilder<> at(slot->getParent(), std::next(slot->getIterator()));
  at.CreateStore(llvm::Constant::getNullValue(ptr_), slot);
  owned_.back().push_back(slot);
}

void Emitter::releaseScopes(size_t from) {
  // Null after release so a later exit on another path (next iteration, break) can't free twice.
  for (size_t i = owned_.size(); i-- > from;) {
    for (llvm::AllocaInst *slot : owned_[i]) {
      builder_.CreateCall(mod_.getFunction("thesis_release"),
                          {builder_.CreateLoad(ptr_, slot, slot->getName() + ".drop")});
      builder_.CreateStore(llvm::Constant::getNullValue(ptr_), slot);
    }
  }
  // 列表槽:取出整个 `{len,data}` 结构体,只对 `data` 减一。
  // 这必须发生在 Text 之后 —— 如果元素里装着本函数的 Text 临时值,
  // 先放列表会把那些元素连同引用一起降掉,再放 Text 就是双重释放。
  for (size_t i = ownedLists_.size(); i-- > from;) {
    for (llvm::AllocaInst *slot : ownedLists_[i]) {
      releaseList(builder_.CreateLoad(listTy_, slot, slot->getName() + ".drop"), Ty::emptyList());
      builder_.CreateStore(llvm::Constant::getNullValue(listTy_), slot);
    }
  }
  // 句柄槽:登记时 retain 过一份,这里成对 release。
  // 句柄会逃逸(`Iter`),所以只要还有别的持有者就不会归零 —— 这正是引用计数
  // 相对「作用域释放」的全部差别。
  for (size_t i = ownedHandles_.size(); i-- > from;) {
    for (llvm::AllocaInst *slot : ownedHandles_[i]) {
      builder_.CreateCall(mod_.getFunction("thesis_collection_release"),
                          {builder_.CreateLoad(ptr_, slot, slot->getName() + ".drop")});
      builder_.CreateStore(llvm::Constant::getNullValue(ptr_), slot);
    }
  }
}

llvm::Function *Emitter::runtimeFn(const std::string &name, llvm::FunctionType *type) {
  llvm::Function *f = mod_.getFunction(name);
  if (f != nullptr) return f;
  f = llvm::Function::Create(type, llvm::GlobalValue::ExternalLinkage, name, mod_);
  runtimeFns_[name] = f;
  return f;
}

void Emitter::emitRuntime() {
  // 运行时只有两个用途:拼文本和打印。两者都是纯 C ABI,所以在 IR 里只是声明。
  //
  // `thesis_concat(ptr, ptr) -> ptr`:`Text` 的 `+` 和插值都用它。
  // 字符串每次 malloc 一块新的、memcpy 两份再返回 —— 没有原地追加,也没有回收。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false);
    runtimeFn("thesis_concat", ft);
    runtimeFn("thesis_retain", llvm::FunctionType::get(ptr_, {ptr_}, false));
    runtimeFn("thesis_release", llvm::FunctionType::get(voidTy_, {ptr_}, false));
  }
  // Path and environment APIs use the same stable C ABI as collections.
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false);
    runtimeFn("thesis_env_get", ft);
    runtimeFn("thesis_path_join", ft);
    llvm::FunctionType *one = llvm::FunctionType::get(ptr_, {ptr_}, false);
    runtimeFn("thesis_path_name", one);
  }
  // Text 操作。参数与返回全是 ptr / i64,所以签名和上面的 path_* 同一族。
  {
    // text_len(ptr) -> i64
    runtimeFn("thesis_text_len", llvm::FunctionType::get(i64_, {ptr_}, false));
    // text_slice(ptr, i64, i64) -> ptr   —— 越界夹紧,总是返回新的 Text
    runtimeFn("thesis_text_slice", llvm::FunctionType::get(ptr_, {ptr_, i64_, i64_}, false));
    // text_contains(ptr, ptr) -> i1
    runtimeFn("thesis_text_contains", llvm::FunctionType::get(i1_, {ptr_, ptr_}, false));
    // text_from_int(i64) -> ptr
    runtimeFn("thesis_text_from_int", llvm::FunctionType::get(ptr_, {i64_}, false));
    // text_to_int(ptr, i64) -> i64   —— 解析失败给 fallback
    runtimeFn("thesis_text_int", llvm::FunctionType::get(i64_, {ptr_, i64_}, false));
  }
  // `printf`:打印走 C 的,不自己发 syscall。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(i32_, {ptr_}, true);
    runtimeFn("printf", ft);
  }
  // 列表缓冲区:`thesis_list_new(count, elementSize, elemKind) -> ptr`。
  //
  // 换了名字(原来是 `thesis_list_allocate`):它现在在缓冲区前面放一个
  // `refs | count | elemKind` 头,和 `thesis_retain` / `thesis_release` 同一套计数。
  // `data` 字段仍然指向 payload,所以所有 GEP / load 一个字都不用改。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {i64_, i64_, i64_}, false);
    runtimeFn("thesis_list_new", ft);
  }
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {ptr_}, false);
    runtimeFn("thesis_list_retain", ft);
    // 闭包环境在堆上:闭包值会被返回、被存进别处,环境必须活得比造它的栈帧久。
    runtimeFn("thesis_env_new", llvm::FunctionType::get(ptr_, {i64_}, false));
  }
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(voidTy_, {ptr_}, false);
    runtimeFn("thesis_list_release", ft);
  }
  // 集合:句柄 + 三组读写 + 一次查询 + 一次大小。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {i64_, i64_, i64_}, false);
    runtimeFn("thesis_collection_new", ft);
  }
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(i64_, {ptr_}, false);
    runtimeFn("thesis_collection_size", ft);
  }
  {
    llvm::FunctionType *ft =
        llvm::FunctionType::get(voidTy_, {ptr_, i64_, i64_, ptr_, i64_, ptr_}, false);
    runtimeFn("thesis_collection_write", ft);
  }
  {
    llvm::FunctionType *ft =
        llvm::FunctionType::get(i64_, {ptr_, i64_, i64_, ptr_, i64_}, false);
    runtimeFn("thesis_collection_read_int", ft);
  }
  {
    llvm::FunctionType *ft =
        llvm::FunctionType::get(ptr_, {ptr_, i64_, i64_, ptr_, ptr_}, false);
    runtimeFn("thesis_collection_read_text", ft);
  }
  {
    llvm::FunctionType *ft =
        llvm::FunctionType::get(i64_, {ptr_, i64_, i64_, ptr_, i64_, ptr_}, false);
    runtimeFn("thesis_collection_query", ft);
  }
  // Boxed Map/Set operations use compiler-generated value descriptors.
  runtimeFn("thesis_collection_equal", llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
  runtimeFn("thesis_value_collection_new", llvm::FunctionType::get(ptr_, {i64_, ptr_, ptr_}, false));
  runtimeFn("thesis_value_collection_write", llvm::FunctionType::get(voidTy_, {ptr_, i64_, ptr_, ptr_}, false));
  runtimeFn("thesis_value_collection_read", llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_}, false));
  runtimeFn("thesis_value_collection_contains", llvm::FunctionType::get(i64_, {ptr_, ptr_}, false));
  runtimeFn("thesis_value_collection_at", llvm::FunctionType::get(voidTy_, {ptr_, i64_, ptr_, ptr_}, false));
  // Typed example formatting is isolated from source-program printf/stdout.
  runtimeFn("thesis_format_raw", llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false));
  runtimeFn("thesis_format_text", llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false));
  runtimeFn("thesis_format_int", llvm::FunctionType::get(voidTy_, {ptr_, i64_}, false));
  runtimeFn("thesis_format_collection", llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false));
  runtimeFn("thesis_test_open", llvm::FunctionType::get(ptr_, {ptr_, i64_}, false));
  runtimeFn("thesis_test_record", llvm::FunctionType::get(voidTy_, {ptr_, i64_, i64_, ptr_, ptr_, ptr_}, false));
  runtimeFn("thesis_test_close", llvm::FunctionType::get(voidTy_, {ptr_}, false));
  // 句柄的引用计数。和 `thesis_retain` 一样返回裸参数:
  // 发射器要把「加过计数的那份」直接 `insertvalue` 回结构体。
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(ptr_, {ptr_}, false);
    runtimeFn("thesis_collection_retain", ft);
  }
  {
    llvm::FunctionType *ft = llvm::FunctionType::get(voidTy_, {ptr_}, false);
    runtimeFn("thesis_collection_release", ft);
  }
  // 句柄表的安全释放(memory-design.md §3.6 第 1 步):先从 `registry` 摘掉,
  // 再销毁对象。重复释放 / 用到已释放的句柄都落进 `get()` 的检查。
  //
  // **这里故意不声明、不调用它。** 曾经发过「`let` 离开作用域就释放」,
  // 131 个 phase3 case 里 7 个、45 个 iterator case 里 16 个立刻在
  // `filter` / `Iter` 路径上炸 `invalid collection handle` —— 集合句柄**会逃逸**:
  // `Iter` 外面包的就是一个句柄,它能作为返回值交给调用者、在另一个函数的
  // `while` 里被读,而那时创建它的 `let` 已经出作用域了。`let b = a` 也是
  // 同一份句柄的两个名字。句柄需要的不是「作用域退出就释放」,是引用计数
  // (和 `Text` 同一套 R1/R2/R3 的 retain/release)。
  //
  // 所以在引用计数到位之前,`map_new` / `set_new` / `stack_new` 活到进程退出。
  // 这是 memory-design.md §3.6 第 3–5 步的欠账(docs/collections.md 已写明),
  // 不是漏发。
}


}  // namespace thesis::emit_detail
