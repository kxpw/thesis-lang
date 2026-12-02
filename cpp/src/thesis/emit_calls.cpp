// Constructors, function calls and builtins.
#include "thesis/bit_builtins.h"
#include "thesis/sized_types.h"
#include "thesis/emit_internal.h"
#include "thesis/types_internal.h"
#include "thesis/generics.h"
#include "thesis/numeric_builtins.h"
#include "thesis/service_builtins.h"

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
#include "../../runtime/memory.h"

namespace thesis::emit_detail {

llvm::Value *Emitter::emitCtor(const Expr &e, bool isOk) {
  // The checker resolves constructor context before emission, including call arguments.
  const Ty &target = e.ty;
  if (target.kind != Ty::Result) bug("Ok / Err 的类型不是 Result");
  // 调用链（4.6 / 6.5）：`Err(...)` 所在的行号记到本帧上。出口记录错误链时
  // 最内层那一帧因此指向「错误是在哪里造出来的」，而不是函数的首行。
  if (!isOk)
    builder_.CreateCall(mod_.getFunction("thesis_frame_line"),
                        {llvm::ConstantInt::get(i64_, static_cast<long long>(e.line))});
  llvm::StructType *st = resultStruct(target);  // 半成品在这里报错
  const Ty branch = isOk ? *target.ok : *target.err;
  // 存进去的那一份自己占一份引用(R2):Result 会被返回、被存进别处。
  llvm::Value *v = take(emitArgument(e.argAt(0)));
  // 另一支的位置清零,而不是 undef:它是合法的「空」,以后按类型释放时读到的是 null。
  llvm::Value *out = llvm::Constant::getNullValue(st);
  // tag 1 = Ok,0 = Err。
  out = builder_.CreateInsertValue(out, llvm::ConstantInt::get(i8_, isOk ? 1 : 0), 0, "tag");
  if (!branch.isUnit()) {
    const unsigned lane = isOk ? 1 : 2;
    if (v == nullptr || v->getType() != st->getElementType(lane))
      bug("Result 这一支的值和声明的类型对不上:" + branch.displayName());
    out = builder_.CreateInsertValue(out, v, lane, isOk ? "ok" : "err");
  }
  return out;
}

llvm::Value *Emitter::emitCall(const Expr &e) {
  auto *value = emitCallRaw(e);
  if (needsRc(e.ty) && !evalFrames_.back().result) return ownedResult(value, e.ty);
  return value;
}

llvm::Value *Emitter::emitCallRaw(const Expr &e) {
  // P0-4：调用点带行号 —— 断点最常落在调用上，这一条让 lldb 的 `bt` 有源码行。
  setDebugLoc(e.line);
  const Expr &callee = e.callee();
  if (callee.kind == ExprKind::Field) {
    const Expr &enumNode = callee.childAt(0);
    if (enumNode.kind != ExprKind::Ident) bug("枚举构造器的左边不是类型名");
    const EnumLayout &layout = layoutOf(enumNode.text);
    auto tag = layout.tags.find(callee.text);
    if (tag == layout.tags.end()) bug("没有编号的变体 " + enumNode.text + "." + callee.text);
    const std::vector<Ty> &fields = layout.fields.at(callee.text);
    if (fields.size() != e.argCount()) bug("枚举构造器字段数与声明不一致");
    llvm::Value *slot = llvm::Constant::getNullValue(slotType(enumNode.text));
    slot = builder_.CreateInsertValue(slot, llvm::ConstantInt::get(i64_, tag->second), 0);
    llvm::Value *out = llvm::Constant::getNullValue(layout.type);
    out = builder_.CreateInsertValue(out, llvm::ConstantInt::get(i64_, tag->second), 0, "variant.tag");
    out = builder_.CreateInsertValue(out, slot, 1, "variant.payload");
    // Keep a fully typed parent root while subsequent field expressions execute.
    auto result = trackOwned(out, e.ty);
    for (size_t i = 0; i < fields.size(); ++i) {
      auto argument = emitArgument(e.argAt(i));
      llvm::Value *value = boxedField(enumNode.text, callee.text, i) ? boxValue(argument) : take(argument);
      if (fields[i].isUnit()) value = llvm::ConstantInt::get(i8_, 0);
      slot = builder_.CreateInsertValue(slot, value, layout.indices.at(callee.text).at(i), "variant.field");
      out = builder_.CreateInsertValue(out, slot, 1, "variant.payload");
      if (result.root) builder_.CreateStore(out, roots_.at(result.root).slot);
    }
    result.ir = out;
    return publish(result);
  }
  if (callee.kind == ExprKind::Ident) {
    const std::string &name = callee.text;
    if (name == "Ok" || name == "Err") return emitCtor(e, name == "Ok");
    // 6.1 规则一：`join` 是内建（不是关键字），用户同名函数优先。
    if (!fns_.count(name) && name == "join") return emitJoin(e);
    if (!fns_.count(name) && name == "join_until") return emitJoinUntil(e);
    // 并发 B 期切片：有界通道的四个内建（规则七到九）。名字同样可以被
    // 用户函数遮蔽，遮蔽时走普通调用。
    if (!fns_.count(name) && name == "channel") return emitChannelNew(e);
    if (!fns_.count(name) && name == "send") return emitChannelSend(e);
    if (!fns_.count(name) && name == "recv") return emitChannelRecv(e);
    if (!fns_.count(name) && name == "close") return emitChannelClose(e);
    if (name == "float_from_int" || name == "int_from_float" ||
        name == "text_from_float" || name == "text_to_float") return emitFloatBuiltin(e, name);
    // ROADMAP 7.4：三个数值类型的全部内建（`emit_numeric.cpp`）。
    if (isNumericBuiltinName(name)) return emitNumericBuiltin(e, name);
    // P0-3：`json_decode::<T>(text)` —— derive Json 的解码方向。
    if (!fns_.count(name) && name == "json_decode") return emitJsonDecode(e);
    if (name == "path_join" || name == "path_name") {
      llvm::Value *a = emitArgument(e.argAt(0)).ir;
      if (name == "path_name") return builder_.CreateCall(mod_.getFunction("thesis_path_name"), {a}, "path.name");
      llvm::Value *b = emitArgument(e.argAt(1)).ir;
      return builder_.CreateCall(mod_.getFunction("thesis_path_join"), {a, b}, "stdlib.text");
    }
    // ROADMAP 7.6：路径匹配（纯）与环境变量（`Env` 能力）。两个都带
    // `!fns_.count(name)` —— 内建名可以被用户函数遮蔽（1.9 释放了这些名字），
    // 遮蔽时走的是普通调用，不能在这里被拦下。
    if (!fns_.count(name) && name == "path_match") return emitPathMatch(e);
    if (!fns_.count(name) && name == "env_get") return emitEnvGet(e);
    // These language runtime operations declare owned Text returns; scalar results are trivial.
    if (name == "text_len" || name == "text_slice" || name == "text_contains" ||
        name == "text_from_int" || name == "text_to_int") {
      llvm::Value *a = emitArgument(e.argAt(0)).ir;
      if (name == "text_len")
        return builder_.CreateCall(mod_.getFunction("thesis_text_len"), {a}, "text.len");
      if (name == "text_from_int")
        return builder_.CreateCall(mod_.getFunction("thesis_text_from_int"), {a}, "text.of.int");
      if (name == "text_to_int") {
        auto *out = createEntryAlloca(i64_, "parse.int");
        builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), out);
        auto *success = builder_.CreateCall(mod_.getFunction("thesis_text_parse_int"), {a, out});
        auto *present = builder_.CreateICmpNE(success, llvm::ConstantInt::get(i64_, 0));
        llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
        result = builder_.CreateInsertValue(result, builder_.CreateZExt(present, i8_), 0);
        return builder_.CreateInsertValue(result, builder_.CreateLoad(i64_, out), 1);
      }
      llvm::Value *b = emitArgument(e.argAt(1)).ir;
      if (name == "text_contains")
        return builder_.CreateCall(mod_.getFunction("thesis_text_contains"), {a, b}, "text.has");
      llvm::Value *c = emitArgument(e.argAt(2)).ir;
      return builder_.CreateCall(mod_.getFunction("thesis_text_slice"), {a, b, c}, "text.slice");
    }
    if (!fns_.count(name) && name == "println") {
      // `println(out, …)`：第一个实参是 `Console` 能力。它只是**授权**，不是要打印的值。
      //
      // 真假之分就在这里：null = 真的 stdout（走原来的 printf 路径，一个字节不改，
      // golden 钉住的输出因此不变）；非 null = 假 console，**什么也不打印** ——
      // 这就是 ROADMAP 标准①「println 污染例子」的修法：例子里的输出不进入比较。
      size_t first = 0;
      llvm::Value *console = nullptr;
      llvm::BasicBlock *done = nullptr;
      if (e.argCount() > 0 && e.argAt(0).ty.isCapability()) {
        console = emitArgument(e.argAt(0)).ir;
        first = 1;
      }
      // 实参一律先求值：它们可能有副作用（嵌套的 I/O 调用），跳过求值会改变语义。
      std::vector<llvm::Value *> values;
      for (size_t i = first; i < e.argCount(); ++i) values.push_back(emitArgument(e.argAt(i)).ir);

      if (console != nullptr) {
        auto *fn = builder_.GetInsertBlock()->getParent();
        auto *real = llvm::BasicBlock::Create(ctx_, "console.real", fn);
        done = llvm::BasicBlock::Create(ctx_, "console.done", fn);
        auto *isReal = builder_.CreateIsNull(console, "console.real?");
        builder_.CreateCondBr(isReal, real, done);
        builder_.SetInsertPoint(real);
      }
      for (size_t i = 0; i < values.size(); ++i) {
        llvm::Value *v = values[i];
        const Ty t = e.argAt(i + first).ty;
        const bool last = i + 1 == values.size();
        llvm::Function *printfFn = mod_.getFunction("printf");
        if (t.kind == Ty::Option) {
      emitOptionValue(v, t);
      builder_.CreateCall(printfFn, {rawStringConstant(last ? "\n" : " ")});
    } else if (t.kind == Ty::Text || t.kind == Ty::Path) {
          llvm::Value *fmt = rawStringConstant(last ? "%s\n" : "%s");
          builder_.CreateCall(printfFn, {fmt, textData(v)});
        } else if (t.kind == Ty::Float) {
          auto *format = rawStringConstant(last ? "%.17g\n" : "%.17g ");
          builder_.CreateCall(printfFn, {format, v});
        } else if (t.kind == Ty::Bool) {
          llvm::Value *fmt = rawStringConstant(last ? "%s\n" : "%s ");
          llvm::Value *pick = builder_.CreateSelect(
              v, rawStringConstant("true"), rawStringConstant("false"), "bool.text");
          builder_.CreateCall(printfFn, {fmt, pick});
        } else {
          // Int 用 `%lld`:Int 是 i64,而 MSVC CRT 的 long 只有 32 位。
          llvm::Value *fmt = rawStringConstant(last ? "%lld\n" : "%lld ");
          builder_.CreateCall(printfFn, {fmt, v});
        }
      }
      // 这一行推出去：`println` 是服务端唯一的反馈通道（`net_local_port` 之后
      // 就要让人连上来），而被管道接住时 stdout 是块缓冲的，不 flush 就要等到
      // 进程退出才看得见（`eprintln` 对 stderr 早就这么做）。`fflush(NULL)`
      // 清所有输出流，不依赖 Windows 的 `stdout` 怎么取。
      builder_.CreateCall(runtimeFn("fflush", llvm::FunctionType::get(i32_, {ptr_}, false)),
                          {llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_))});
      if (console != nullptr) {
        builder_.CreateBr(done);
        builder_.SetInsertPoint(done);
      }
      return nullptr;
    }
    if (!fns_.count(name) && name == "fake_fs") {
      return builder_.CreateCall(
          runtimeFn("thesis_fake_fs_new", llvm::FunctionType::get(ptr_, {}, false)), {}, "fake.fs");
    }
    if (!fns_.count(name) && name == "fake_fs_file") {
      // `fake_fs_file(fs, path, content)`：内容被拷进宿主表，三个实参的所有权
      // 仍归调用方（临时值由作用域清理兜底）。
      llvm::Value *fs = emitArgument(e.argAt(0)).ir;
      llvm::Value *path = emitArgument(e.argAt(1)).ir;
      llvm::Value *content = emitArgument(e.argAt(2)).ir;
      return builder_.CreateCall(
          runtimeFn("thesis_fake_fs_put",
                    llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_}, false)),
          {fs, path, content}, "fake.fs.file");
    }
    if (!fns_.count(name) && name == "fake_fs_bytes") {
      // `fake_fs_bytes(fs, path, content: Bytes)`：和 `fake_fs_file` 同一条通道，
      // 但内容是任意字节（用来构造非法 UTF-8 这类 `Text` 装不下的内容）。
      llvm::Value *fs = emitArgument(e.argAt(0)).ir;
      llvm::Value *path = emitArgument(e.argAt(1)).ir;
      llvm::Value *content = emitArgument(e.argAt(2)).ir;
      return builder_.CreateCall(
          runtimeFn("thesis_fake_fs_put_bytes",
                    llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_}, false)),
          {fs, path, content}, "fake.fs.bytes");
    }
    if (!fns_.count(name) && isBitBuiltin(name)) return emitBitOp(e, name);
    {
      SizedConversion probe{nullptr, false};
      if (!fns_.count(name) && sizedConversion(name, probe)) return emitSizedConversion(e, name);
    }
    if (!fns_.count(name) && (name == "bytes_at" || name == "bytes_slice" || name == "text_from_codepoint"))
      return emitTextOp(e, name);
    if (!fns_.count(name) && callee.ty.kind != Ty::Closure && isServiceBuiltinName(name))
      return emitServiceBuiltin(e, name);
    if (!fns_.count(name) &&
        (name == "regex_match" || name == "regex_find" || name == "regex_replace"))
      return emitRegex(e, name);
    if (!fns_.count(name) && name == "text_lines") {
      // 纯函数：按行拆成 `List<Text>`。堆类型参数是发射器为 `List<Text>` 生成的，
      // 运行期靠它把每个元素的引用计数接上。
      llvm::Value *text = emitArgument(e.argAt(0)).ir;
      const Ty element(Ty::Text);
      return builder_.CreateCall(
          runtimeFn("thesis_text_lines", llvm::FunctionType::get(ptr_, {ptr_, i32_}, false)),
          {text, llvm::ConstantInt::get(i32_, listHeapType(element))}, "text.lines");
    }
    if (!fns_.count(name) &&
        (name == "list_slice" || name == "list_concat" || name == "list_reverse" ||
         name == "list_sort" || name == "list_sort_by" || name == "list_has" ||
         name == "map_keys" || name == "map_values")) {
      return emitListOp(e, name);
    }
    if (!fns_.count(name) &&
        (name == "text_split" || name == "text_join" || name == "text_trim" ||
         name == "text_starts_with" || name == "text_ends_with" || name == "text_find" ||
         name == "text_replace" || name == "text_upper" || name == "text_lower" ||
         name == "text_chars" || name == "text_bytes" || name == "text_from_bytes" ||
          name == "text_from_bytes_range" || name == "bytes_from_list")) {
      return emitTextOp(e, name);
    }
    if (!fns_.count(name) &&
        (name == "fs_read" || name == "fs_read_bytes" || name == "fs_write" ||
         name == "fs_append" || name == "fs_list")) {
      return emitFsResult(e, name);
    }
    if (!fns_.count(name) &&
        (name == "fs_open_read" || name == "fs_open_write" || name == "fs_open_append" ||
         name == "fs_read_chunk" || name == "fs_read_line" || name == "fs_write_bytes" ||
         name == "fs_close" || name == "fs_remove" || name == "fs_rename" ||
         name == "fs_mkdir" || name == "fs_stat")) {
      return emitFsStream(e, name);
    }
    if (!fns_.count(name) && name == "fs_exists") {
      // `fs_exists(fs, path) -> Bool`：唯一一个不返回 `Result` 的文件函数。
      // 运行期直接给 i64（1 = 存在），这里截成 i1。
      llvm::Value *fs = emitArgument(e.argAt(0)).ir;
      llvm::Value *path = emitArgument(e.argAt(1)).ir;
      auto *exists = builder_.CreateCall(
          runtimeFn("thesis_fs_exists_raw", llvm::FunctionType::get(i64_, {ptr_, ptr_}, false)),
          {fs, path}, "fs.exists");
      return builder_.CreateICmpNE(exists, llvm::ConstantInt::get(i64_, 0), "fs.exists?");
    }
    if (!fns_.count(name) && name == "read_line") {
      // `read_line(in: Console) -> Option<Text>`。`Option` 是 `{ i8 标签, ptr }`，
      // 标签 0 = None、1 = Some（和 `emit_types.cpp` 里 `llvmType` 的一致）。
      // 运行期返回「持有一份引用」的 Text 或 null，所以不用再 retain。
      llvm::Value *console = emitArgument(e.argAt(0)).ir;
      llvm::Value *line = builder_.CreateCall(
          runtimeFn("thesis_read_line_raw", llvm::FunctionType::get(ptr_, {ptr_}, false)),
          {console}, "line");
      const Ty &resultTy = e.ty;
      llvm::StructType *st = llvm::cast<llvm::StructType>(llvmType(resultTy));
      llvm::Function *fn = builder_.GetInsertBlock()->getParent();
      auto *someBlock = llvm::BasicBlock::Create(ctx_, "line.some", fn);
      auto *noneBlock = llvm::BasicBlock::Create(ctx_, "line.none", fn);
      auto *done = llvm::BasicBlock::Create(ctx_, "line.done", fn);
      builder_.CreateCondBr(builder_.CreateIsNull(line, "line.eof?"), noneBlock, someBlock);
      builder_.SetInsertPoint(someBlock);
      llvm::Value *some = llvm::Constant::getNullValue(st);
      some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0, "some.tag");
      some = builder_.CreateInsertValue(some, line, 1, "some.text");
      builder_.CreateBr(done);
      llvm::BasicBlock *someEnd = builder_.GetInsertBlock();
      builder_.SetInsertPoint(noneBlock);
      // `None` 的负载用 null 而不是未初始化值：这个槽是 `ptr`，留下垃圾值会让
      // 一个写得不严谨的 `match` 拿到野指针。
      llvm::Value *none = llvm::Constant::getNullValue(st);
      none = builder_.CreateInsertValue(none, llvm::ConstantInt::get(i8_, 0), 0, "none.tag");
      builder_.CreateBr(done);
      llvm::BasicBlock *noneEnd = builder_.GetInsertBlock();
      builder_.SetInsertPoint(done);
      auto *phi = builder_.CreatePHI(st, 2, "line.option");
      phi->addIncoming(some, someEnd);
      phi->addIncoming(none, noneEnd);
      return ownedResult(phi, resultTy);
    }
    if (!fns_.count(name) && name == "eprintln") {
      // `eprintln(out, text)`：和 `println` 一样的双形态，只是目标流是 stderr。
      // 真 console（null）→ `fprintf(stderr, …)`；假 console → 静默（标准⑤）。
      llvm::Value *console = e.argAt(0).ty.isCapability() ? emitArgument(e.argAt(0)).ir : nullptr;
      llvm::Value *text = emitArgument(e.argAt(1)).ir;
      llvm::Function *fn = builder_.GetInsertBlock()->getParent();
      if (console == nullptr) {
        emitFprintfStderr("%s\n", text);
        return nullptr;
      }
      auto *real = llvm::BasicBlock::Create(ctx_, "eprint.real", fn);
      auto *done = llvm::BasicBlock::Create(ctx_, "eprint.done", fn);
      builder_.CreateCondBr(builder_.CreateIsNull(console, "eprint.real?"), real, done);
      builder_.SetInsertPoint(real);
      emitFprintfStderr("%s\n", text);
      builder_.CreateBr(done);
      builder_.SetInsertPoint(done);
      return nullptr;
    }
    if (!fns_.count(name) && isNetBuiltinName(name)) return emitNetBuiltin(e, name);
    if (!fns_.count(name) && isFakeNetBuiltin(name)) return emitFakeNet(e, name);
    // 6.2 的 HTTP 客户端（emit_http.cpp）：两个请求内建 + 假网络的第二个构造器。
    if (!fns_.count(name) && isHttpBuiltinName(name)) return emitHttpBuiltin(e, name);
    if (!fns_.count(name) && name == "run_process") return emitProcessResult(e);
    if (!fns_.count(name) && (name == "fake_process" || name == "fake_process_result"))
      return emitFakeProcess(e, name);
    if (!fns_.count(name) && name == "format_time") return emitClockFormat(e);
    if (!fns_.count(name) &&
        (name == "now_seconds" || name == "now_millis" || name == "sleep_seconds" ||
         name == "fake_clock"))
      return emitClockBuiltin(e, name);
    if (!fns_.count(name) && name == "fake_console") {
      return builder_.CreateCall(
          runtimeFn("thesis_fake_console_new", llvm::FunctionType::get(ptr_, {}, false)), {},
          "fake.console");
    }
    if (!fns_.count(name) && name == "fake_console_input") {
      llvm::Value *console = emitArgument(e.argAt(0)).ir;
      llvm::Value *line = emitArgument(e.argAt(1)).ir;
      return builder_.CreateCall(
          runtimeFn("thesis_fake_console_input",
                    llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false)),
          {console, line}, "fake.console.input");
    }
    // ROADMAP 7.6：假 `Env` 是**有状态**的（`fake_env_var` 要往里放东西），
    // 所以不能走下面那条「哨兵指针 1」的路 —— 那条造出来的句柄没有状态。
    if (!fns_.count(name) && (name == "fake_env" || name == "fake_env_var"))
      return emitFakeEnv(e, name);
    if (!fns_.count(name) && (name == "replay_fs" || name == "replay_console")) {
      // `replay_fs(磁带路径)` / `replay_console(磁带路径)`：运行期读入并校验磁带，
      // 返回一个非 null 的重放句柄（和假能力同一个「非 null = 假」通道）。
      // 路径是借用的，运行期会拷一份。
      llvm::Value *path = emitArgument(e.argAt(0)).ir;
      return builder_.CreateCall(
          runtimeFn(name == "replay_fs" ? "thesis_replay_fs_new" : "thesis_replay_console_new",
                    llvm::FunctionType::get(ptr_, {ptr_}, false)),
          {path}, name == "replay_fs" ? "replay.fs" : "replay.console");
    }
    if (!fns_.count(name) && isFakeCapabilityBuiltin(name)) {
      // 假能力 = 一个**非 null** 的哨兵指针。真的能力是 null，所以非 null 就是假。
      //
      // 为什么不用真分配：规则二已经保证能力不能逃逸，所以这个指针
      // 永远不需要释放、也永远不会被比较——它只需要「不是 null」这一个性质。
      //
      // 这同时就是 specs/capability-design.md §4 那句「真假编码在指针本身」的落点。
      for (size_t i = 0; i < e.argCount(); ++i) emitArgument(e.argAt(i));
      return llvm::ConstantExpr::getIntToPtr(
          llvm::ConstantInt::get(i64_, 1), llvm::cast<llvm::PointerType>(ptr_));
    }
    if (!fns_.count(name) &&
        (name == "len" || name == "list_get" || name == "list_append" || name == "list_set" ||
         name == "text")) {
      return emitBuiltin(e, name);
    }
    if (!fns_.count(name) && collectionBuiltin(name) != nullptr) return emitBuiltin(e, name);

    // 调用作用域里的闭包值:`extractvalue; extractvalue; call` 三条,
    // 不需要知道这个闭包捕获了什么。
    auto closureIt = scope_.find(name);
    const bool closureInSlot = slots_.find(name) != slots_.end();
    if ((closureIt != scope_.end() || closureInSlot) && e.callee().ty.kind == Ty::Closure) {
      llvm::Value *calleeValue = emitArgument(callee).ir;
      llvm::Value *fnPtr = builder_.CreateExtractValue(calleeValue, 0, "closure.call.fn");
      llvm::Value *envPtr = builder_.CreateExtractValue(calleeValue, 1, "closure.call.env");
      std::vector<llvm::Value *> args;
      args.push_back(envPtr);
      for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitArgument(e.argAt(i)).ir);
      const Ty sig = e.callee().ty;
      std::vector<llvm::Type *> params{ptr_};
      for (const Ty &p : sig.params) params.push_back(llvmType(p));
      llvm::Type *ret = (sig.ret != nullptr && !sig.ret->isUnit()) ? llvmType(*sig.ret) : voidTy_;
      return builder_.CreateCall(llvm::FunctionType::get(ret, params, false), fnPtr, args, "call");
    }
    auto fnIt = fns_.find(name);
    if (fnIt != fns_.end()) {
      llvm::Value *v = emitFunctionCall(e, fnIt->second);
      return v;
    }
    // `extern fn`（4.1 调 C 库）：调用外部 C 符号，走专门的发射路径。
    auto extIt = externalFns_.find(name);
    if (extIt != externalFns_.end()) return emitExternalCall(e, extIt->second);
    bug("没有定义的函数 " + name);
  }
  if (callee.kind == ExprKind::Closure || callee.kind == ExprKind::Call) {
    // **值**上的调用:刚写出来的闭包 `(|x: Int| → x + 1)(2)`,或者别的调用
    // 返回的闭包 `adder(1)(2)`。两者的发射完全一样:先把这个值算出来,再从
    // `{ 函数指针, 环境指针 }` 里取两半,环境当第一个实参传进去。
    llvm::Value *closureValue = emitValue(callee).ir;
    llvm::Value *fnPtr = builder_.CreateExtractValue(closureValue, 0, "closure.call.fn");
    llvm::Value *envPtr = builder_.CreateExtractValue(closureValue, 1, "closure.call.env");
    std::vector<llvm::Value *> args{envPtr};
    for (size_t i = 0; i < e.argCount(); ++i) args.push_back(emitArgument(e.argAt(i)).ir);
    const Ty sig = callee.ty;
    std::vector<llvm::Type *> params{ptr_};
    for (const Ty &p : sig.params) params.push_back(llvmType(p));
    llvm::Type *ret = (sig.ret != nullptr && !sig.ret->isUnit()) ? llvmType(*sig.ret) : voidTy_;
    return builder_.CreateCall(llvm::FunctionType::get(ret, params, false), fnPtr, args, "call");
  }
  bug("调用目标不是函数名");
}

llvm::Value *Emitter::emitFunctionCall(const Expr &e, llvm::Function *fn) {
  std::vector<llvm::Value *> args;
  const FnDecl *decl = nullptr;
  for (const Decl &d : program_.decls) {
    if (d.kind == Decl::Fn && d.fn.name == e.callee().text) {
      decl = &d.fn;
      break;
    }
  }
  for (size_t i = 0; i < e.argCount(); ++i) {
    // 被调方的这个形参被「收养」时，它会在帧退出时释放自己那一份，所以这里
    // 必须交出一份真正属于被调方的引用：可转移读直接交出捐赠者那一份，
    // 其余显式 retain（`handOverArgument`）。
    //
    // 没被收养就保持「形参只是借来的」这条原来的语义：被调方既不接管所有权，
    // 也不会在出口释放它。调用方手里那一份在调用期间一定活着（绑定的 root 活到
    // 帧出口，临时值的 root 也在本次调用返回之后才释放），所以这里**不需要**再
    // 为「被调方会释放」而拷一份 —— 早先的保守拷贝让每个 by-value 聚合实参多出
    // 一次深 retain + 一次深 release，递归树每节点各两次。
    const bool adopted = decl != nullptr && adoptedParams_.count({decl->name, i});
    args.push_back(adopted ? handOverArgument(e.argAt(i)) : emitExpr(e.argAt(i)));
  }
  if (decl && args.size() < decl->params.size()) {
    pushScope();
    scope_.clear();
    slots_.clear();
    slotTy_.clear();
    writable_.clear();
    const auto &params = typed_.fnParams.at(functionIndex(decl->name));
    for (size_t i = 0; i < decl->params.size(); ++i) {
      const Param &param = decl->params[i];
      if (i >= args.size()) {
        if (!param.hasDefault) bug("缺少必填参数 " + param.name);
        llvm::Value *fallback = emitExpr(param.defaultExpr);
        // 默认值不是任何捐赠者的最后一次读：被收养的形参需要一份自己的引用。
        const bool adopted = adoptedParams_.count({decl->name, i});
        args.push_back(adopted && needsRc(params[i]) ? copyValue(fallback, params[i]) : fallback);
      }
      scope_[param.name] = args[i];
      slotTy_[param.name] = params[i];
    }
    popScope();
  }
  if (fn->getFunctionType()->getNumParams() != args.size()) {
    bug("调用 " + e.callee().text + " 的实参个数和签名不一致");
  }
  (void)decl;
  // 探栈插在「这次调用可能回到自己」的地方：
  //
  // 旧判据是 `fn == currentLlvmFn_`，只能接住直接递归。互递归
  // （`array_items` ↔ `array_separator`）一个探针也没有，于是 `json.ths`
  // 大输入裸崩 exit 253（ROADMAP 2.11）。新判据用调用图的 SCC：
  // 「被调方与我同属一个环」= 这次调用能回到我。纯函数（不在环上）
  // 仍然一条指令都不加。
  const std::string callee = e.callee().text;
  const auto mine = inCycle_.find(currentFnKey_);
  const bool recurses = mine != inCycle_.end() && inCycle_.count(callee) &&
                        sccOf_.at(currentFnKey_) == sccOf_.at(callee);
  (void)decl;
  if (recurses && mod_.getFunction("thesis_stack_check") != nullptr) {
    builder_.CreateCall(mod_.getFunction("thesis_stack_check"),
        {rawStringConstant(embeddedFile()),
         llvm::ConstantInt::get(i64_, static_cast<long long>(e.line)),
         rawStringConstant(currentFunction_)});
  }
  // 调用链（4.6 / 6.5）：本帧的行号是**这条调用语句**的行号。被调方陷进去时，
  // 链上这一层因此指回「从哪里调过去的」，而不只是函数名。
  builder_.CreateCall(mod_.getFunction("thesis_frame_line"),
                      {llvm::ConstantInt::get(i64_, static_cast<long long>(e.line))});
  if (fn->getReturnType() == voidTy_) {
    builder_.CreateCall(fn, args);
    return nullptr;
  }
  return builder_.CreateCall(fn, args, "calltmp");
}

/// `extern fn`（4.1 调 C 库）的调用发射。
///
/// 跨界的每一步都是一次 ABI 约定（specs/ffi-design.md §3）：
///   - 第一个形参是 `Foreign`，**不传给 C**——它只是授权标记，求值它好让检查层
///     确认类型、确认没有逃逸，但不放进 C 调用的参数表；
///   - `Int` → i64、`Float` → double 直接传；
///   - `Bool` → i1 零扩展到 i32（C 的 `int`）；
///   - `Text` / `Bytes` → `const char*`：`textData()` / `thesis_bytes_data` 解出指针。
///     指针在调用期间有效——实参在调用点求值，值由调用方的作用域持有。
///
/// **外部调用走这条专门路径，是为了留出挂线程池的位置。** 运行时不知道 C 函数
/// 会不会阻塞，按 `concurrency-memory-design.md` §8.3，它本应放到专门的阻塞线程池里
/// 跑（和 Go 处理 cgo 的办法一样）。4.1 **不做线程池**，这里只留注释说明 6.1 会在这里挂。
llvm::Value *Emitter::emitExternalCall(const Expr &e, const ExternalFn &ext) {
  // 第一个实参是 `Foreign`：求值（副作用、类型检查都要走），但不传给 C。
  if (e.argCount() > 0) emitArgument(e.argAt(0));

  const FnDecl *decl = nullptr;
  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::External) continue;
    const std::string symbol = d.ext.symbol.empty() ? d.ext.fn.name : d.ext.symbol;
    if (symbol == ext.symbol) { decl = &d.ext.fn; break; }
  }
  if (decl == nullptr) bug("找不到外部函数 " + ext.symbol + " 的签名");

  std::vector<llvm::Value *> args;
  const std::vector<Ty> &sig = typed_.fnParams.at(functionIndex(decl->name));
  for (size_t i = 1; i < e.argCount(); ++i) {
    const Ty t = sig.at(i);
    llvm::Value *v = emitArgument(e.argAt(i)).ir;
    if (t.kind == Ty::Bool) {
      args.push_back(builder_.CreateZExt(v, i32_, "ffi.bool"));
    } else if (t.kind == Ty::Text) {
      args.push_back(textData(v));
    } else if (t.kind == Ty::Bytes) {
      args.push_back(builder_.CreateCall(
          runtimeFn("thesis_bytes_data", llvm::FunctionType::get(ptr_, {ptr_}, false)), {v},
          "bytes.data"));
    } else {
      args.push_back(v);
    }
  }
  llvm::Type *ret = ext.fn->getReturnType();
  // 验收③：调用前登记「现在正调哪个外部函数」。C 侧崩溃时崩溃处理器读这个槽，
  // 报告里因此能写明是哪个外部函数；正常返回后清空。
  auto *enter = runtimeFn("thesis_ffi_enter",
                          llvm::FunctionType::get(voidTy_, {ptr_, ptr_, i64_, ptr_}, false));
  builder_.CreateCall(enter, {rawStringConstant(ext.symbol), rawStringConstant(embeddedFile()),
                              llvm::ConstantInt::get(i64_, static_cast<long long>(e.line)),
                              rawStringConstant(currentFunction_)});
  auto *leave = runtimeFn("thesis_ffi_exit", llvm::FunctionType::get(voidTy_, {}, false));
  if (ret->isVoidTy()) {
    builder_.CreateCall(ext.fn, args);
    builder_.CreateCall(leave, {});
    return nullptr;
  }
  llvm::Value *result = builder_.CreateCall(ext.fn, args, "ffi.result");
  builder_.CreateCall(leave, {});
  const Ty retTy = typed_.fnRet.at(functionIndex(decl->name));
  if (retTy.kind == Ty::Bool) return builder_.CreateTrunc(result, i1_, "ffi.bool.ret");
  if (retTy.kind == Ty::Text) {
    // C 的 `const char*` 归 C 库，不能直接当成有引用计数的 `Text` 用 —— 必须
    // 复制成运行时对象。非法 UTF-8 会给出 null，那种情况按空串处理：FFI 的返回
    // 位置没有「错误」这一档（白名单里也没有 Result），静默给空串比崩更好，
    // 而调用方本来就需要校验外部数据。
    auto *at = createEntryAlloca(i64_, "ffi.text.at");
    builder_.CreateStore(llvm::ConstantInt::get(i64_, 0), at);
    auto *converted = builder_.CreateCall(
        runtimeFn("thesis_text_from_c_str", llvm::FunctionType::get(ptr_, {ptr_, ptr_}, false)),
        {result, at}, "ffi.text");
    auto *empty = stringConstant("");
    return builder_.CreateSelect(
        builder_.CreateICmpEQ(converted, llvm::ConstantPointerNull::get(ptr_)), empty, converted,
        "ffi.text.ok");
  }
  return result;
}

llvm::Value *Emitter::emitBuiltin(const Expr &e, const std::string &name) {
  if (name == "text") return publish(emitValue(e.argAt(0)));
  if (name == "len") {
    auto value = emitValue(e.argAt(0));
    if (e.argAt(0).ty.kind == Ty::Collection) return collectionCount(value.ir);
    // `Bytes` 的长度就是它的字节数（ROADMAP 2.6）。
    if (e.argAt(0).ty.kind == Ty::Bytes)
      return builder_.CreateCall(
          runtimeFn("thesis_bytes_length", llvm::FunctionType::get(i64_, {ptr_}, false)),
          {value.ir}, "bytes.length");
    // ROADMAP 7.4：`FloatArray` 的长度是元素个数（不是字节数 —— 字节数由
    // `floatarray_bytes_view` 得到的 `Bytes` 自己的 `len` 回答）。
    if (e.argAt(0).ty.kind == Ty::FloatArray)
      return builder_.CreateCall(
          runtimeFn("thesis_floatarray_len", llvm::FunctionType::get(i64_, {ptr_}, false)),
          {value.ir}, "floatarray.length");
    return listCount(value.ir);
  }
  if (name == "list_get") {
    const Ty &element = *e.ty.element;
    auto list = emitValue(e.argAt(0));
    auto index = emitArgument(e.argAt(1));
    // 标量元素的读不需要短路：一次性加载、越界用 `select` 换掉整条记录。
    // 分支版的「命中/未命中」两条路会让优化器把每条访问拆成「比较 + 取数 +
    // 选哨兵」三次条件传送，而这里本来就是“先无条件取一块已知在缓冲内的
    // 内存，再把结果换成 None”。代价是读到 count-1 那一格，越界不外读。
    //
    // 泛用性来自哨兵用 `getNullValue`（任何 LLVM 类型都有零值：整数 0、浮点
    // 0.0、指针 null、聚合零初始化），所以 `select` 两边永远同型；只有**带引用
    // 计数**的元素（`Text` 的负载、List、`Decimal` 等）不能这么换 —— 它们需要
    // 拷贝/拥有，走下面的分支版。
    const bool scalar = !needsRc(element) && !element.isUnit();
    if (scalar) {
      llvm::Value *slot = builder_.CreateSelect(
          builder_.CreateICmpULT(index.ir, listCount(list.ir)), index.ir,
          llvm::ConstantInt::get(i64_, 0), "get.clamp");
      llvm::Value *safe = builder_.CreateLoad(llvmType(element),
                                              listAt(list.ir, llvmType(element), slot), "get.safe");
      // 哨兵一律用 `getNullValue`：整数 / 浮点 / 指针 / 聚合都有零值，两个臂
      // 永远同型，不必为每种元素类型分支。
      safe = builder_.CreateSelect(builder_.CreateICmpULT(index.ir, listCount(list.ir)), safe,
                                   llvm::Constant::getNullValue(llvmType(element)), "get.value");
      llvm::Value *result = llvm::Constant::getNullValue(llvmType(e.ty));
      result = builder_.CreateInsertValue(result, safe, 1);
      result = builder_.CreateInsertValue(
          result,
          builder_.CreateZExt(builder_.CreateICmpULT(index.ir, listCount(list.ir)), i8_), 0);
      return result;
    }
    auto *fn = builder_.GetInsertBlock()->getParent();
    const bool managed = needsRc(element);
    auto *hit = llvm::BasicBlock::Create(ctx_, "get.hit", fn);
    auto *miss = llvm::BasicBlock::Create(ctx_, "get.miss", fn);
    auto *done = llvm::BasicBlock::Create(ctx_, "get.done", fn);
    // 负下标按无符号比较落在界外:越界(含负数)是 None,不是陷阱。
    builder_.CreateCondBr(builder_.CreateICmpULT(index.ir, listCount(list.ir)), hit, miss);
    builder_.SetInsertPoint(hit);
    llvm::Value *loaded = builder_.CreateLoad(llvmType(element), listAt(list.ir, llvmType(element), index.ir));
    // 列表元素是借来的;Some 负载自己占一份引用,列表之后被释放也不影响它。
    if (managed) loaded = copyValue(loaded, element);
    llvm::Value *some = llvm::Constant::getNullValue(llvmType(e.ty));
    some = builder_.CreateInsertValue(some, llvm::ConstantInt::get(i8_, 1), 0);
    some = builder_.CreateInsertValue(some, loaded, 1);
    auto *hitEnd = builder_.GetInsertBlock(); builder_.CreateBr(done);
    builder_.SetInsertPoint(miss);
    auto *none = llvm::Constant::getNullValue(llvmType(e.ty));
    auto *missEnd = builder_.GetInsertBlock(); builder_.CreateBr(done);
    builder_.SetInsertPoint(done);
    auto *phi = builder_.CreatePHI(llvmType(e.ty), 2);
    phi->addIncoming(some, hitEnd); phi->addIncoming(none, missEnd);
    return phi;
  }
  if (name == "list_append" || name == "list_set") {
    const Ty &element = *e.ty.element;
    auto source = emitValue(e.argAt(0));
    llvm::Value *index = nullptr;
    if (name == "list_set") index = emitArgument(e.argAt(1)).ir;
    auto item = emitArgument(e.argAt(name == "list_set" ? 2 : 1));
    auto *owned = takeUpdateSource(e, source);
    auto *heap = llvm::ConstantInt::get(i32_, listHeapType(element));
    auto *storage = element.isUnit() ? i8_ : llvmType(element);
    auto *size = llvm::ConstantExpr::getSizeOf(storage);
    // The owner has already transferred, and all arguments have been evaluated.
    // A shared or permanent list (refs != 1) must always take the runtime path.
    const bool scalar = !needsRc(element);
    if ((!index || name == "list_set") && scalar) {
      // 标量元素的写：唯一持有者 + 下标在界内时可以就地写。这正是
      // `thesis_list_set_take` 在 unique 分支里做的全部工作（标量没有子引用，
      // 不必走 visitItem），把这段挪进调用方，每次写就省掉一次跨模块调用和一次
      // 越界之外的边界检查。共享/永久表、越界、追加时容量不够仍走运行期。
      const bool setting = index != nullptr;
      auto *fn = builder_.GetInsertBlock()->getParent();
      auto *fast = llvm::BasicBlock::Create(ctx_, setting ? "set.inplace" : "append.inplace", fn);
      auto *slow = llvm::BasicBlock::Create(ctx_, setting ? "set.copy" : "append.grow_or_copy", fn);
      auto *done = llvm::BasicBlock::Create(ctx_, setting ? "set.done" : "append.done", fn);
      auto *refAddr = builder_.CreateGEP(i8_, owned,
          llvm::ConstantInt::getSigned(i64_, -static_cast<int64_t>(sizeof(ThesisHeader))));
      auto *refs = builder_.CreateLoad(i32_, refAddr);
      // A different task may update a shared (negative) count atomically.
      refs->setAlignment(llvm::Align(alignof(int32_t)));
      refs->setAtomic(llvm::AtomicOrdering::Monotonic);
      auto *count = listCount(owned);
      // `list_set` 的越界是 no-op（原样返回），所以「下标 < count」是条件；
      // 追加还要问容量。「负下标」在两处都按无符号比较落到界外。
      llvm::Value *fits = llvm::ConstantInt::getTrue(ctx_);
      if (setting) {
        fits = builder_.CreateICmpULT(index, count);
      } else {
        auto *capacity = builder_.CreateLoad(i64_, builder_.CreateGEP(i8_, owned,
            llvm::ConstantInt::get(i64_, offsetof(ThesisListPayload, capacity))));
        fits = builder_.CreateICmpULT(count, capacity);
      }
      builder_.CreateCondBr(builder_.CreateAnd(
          builder_.CreateICmpEQ(refs, llvm::ConstantInt::get(i32_, 1)), fits), fast, slow);
      builder_.SetInsertPoint(fast);
      if (setting) {
        builder_.CreateStore(element.isUnit() ? llvm::ConstantInt::get(i8_, 0) : item.ir,
                             listAt(owned, storage, index));
      } else {
        builder_.CreateStore(element.isUnit() ? llvm::ConstantInt::get(i8_, 0) : item.ir,
                             listAt(owned, storage, count));
        setListCount(owned, builder_.CreateAdd(count, llvm::ConstantInt::get(i64_, 1)));
      }
      builder_.CreateBr(done);
      builder_.SetInsertPoint(slow);
      auto *slowFn = mod_.getFunction(setting ? "thesis_list_set_take" : "thesis_list_append_take");
      auto *itemAt = valueAddress(item, setting ? "list.set.item" : "list.item");
      auto *updated = setting
          ? builder_.CreateCall(slowFn, {owned, index, heap, size, itemAt}, "list.updated")
          : builder_.CreateCall(slowFn, {owned, heap, size, itemAt}, "list.updated");
      builder_.CreateCall(mod_.getFunction("thesis_drain"), {});
      builder_.CreateBr(done);
      builder_.SetInsertPoint(done);
      auto *result = builder_.CreatePHI(ptr_, 2);
      result->addIncoming(owned, fast);
      result->addIncoming(updated, slow);
      return result;
    }
    auto *itemAt = valueAddress(item, "list.item");
    llvm::Value *updated;
    if (name == "list_set") updated = builder_.CreateCall(mod_.getFunction("thesis_list_set_take"),
        {owned, index, heap, size, itemAt}, "list.updated");
    else updated = builder_.CreateCall(mod_.getFunction("thesis_list_append_take"),
        {owned, heap, size, itemAt}, "list.updated");
    noteReleaseEffect();
    return updated;
  }
  return emitBoxedBuiltin(e, name);
}

/// `fs_*` 的 `Result<…, IoError>` 发射。
///
/// 五个函数（`fs_read` / `fs_read_bytes` / `fs_write` / `fs_append` / `fs_list`）
/// 的**失败支完全相同**，成功支只差负载。写五份 PHI 拼装就等于给自己五次
/// 让它们漂移的机会 —— 所以在这里一处归拢，用参数表区分。
///
/// 约定（`capability.h`）：运行期返回「持有一份引用的值或 null」+ 一个原因码；
/// `Result` 与 `IoError` 的**布局归发射器**，运行期不碰编译器内部表示。
llvm::Value *Emitter::emitFsResult(const Expr &e, const std::string &name) {
  llvm::Value *fs = emitArgument(e.argAt(0)).ir;
  const bool writes = name == "fs_write" || name == "fs_append";
  const bool lists = name == "fs_list";
  // 路径总是第二个实参；写类的第三个实参是内容。
  EmitValue pathValue = emitArgument(e.argAt(1));
  // 我们负责这一份引用：错支装进 IoError，对支释放。
  llvm::Value *path = take(pathValue);
  llvm::Value *content = nullptr;
  // 内容的所有权：写失败时随错误走路（它不是负载）；成功时由运行期拷走，
  // 所以两条路径都不留到函数外。—— 但失败支里我们要释放它，见下。
  bool contentTaken = false;
  if (writes) {
    content = take(emitArgument(e.argAt(2)));
    contentTaken = needsRc(Ty(Ty::Text));
  }
  llvm::Function *fn = builder_.GetInsertBlock()->getParent();
  auto *errSlot = createEntryAlloca(i64_, "fs.err");
  // -1 = 成功（和 `errorCodeOf` 的约定一致）。用它而不是 0 起手，是因为
  // 0 是合法的「NotFound」，用 0 起手会让“运行期没写”和“NotFound”分不开。
  builder_.CreateStore(llvm::ConstantInt::get(i64_, -1), errSlot);

  llvm::Value *payload = nullptr;
  if (writes) {
    // `fs_write` / `fs_append` 运行期只回一个原因码，没有负载。
    llvm::Value *code = builder_.CreateCall(
        runtimeFn(writes && name == "fs_append" ? "thesis_fs_append_raw" : "thesis_fs_write_raw",
                  llvm::FunctionType::get(i64_, {ptr_, ptr_, ptr_}, false)),
        {fs, path, content}, "fs.code");
    builder_.CreateStore(code, errSlot);
  } else if (lists) {
    const Ty element(Ty::Text);
    payload = builder_.CreateCall(
        runtimeFn("thesis_fs_list_raw",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_, i32_}, false)),
        {fs, path, errSlot, llvm::ConstantInt::get(i32_, listHeapType(element))}, "fs.list");
  } else {
    // 读类：`fs_read` 给 Text，`fs_read_bytes` 给 Bytes。
    payload = builder_.CreateCall(
        runtimeFn(name == "fs_read_bytes" ? "thesis_fs_read_bytes_raw" : "thesis_fs_read_raw",
                  llvm::FunctionType::get(ptr_, {ptr_, ptr_, ptr_}, false)),
        {fs, path, errSlot}, name == "fs_read_bytes" ? "fs.bytes" : "fs.text");
  }

  const Ty &resultTy = e.ty;
  llvm::StructType *st = resultStruct(resultTy);
  const std::string errName = resultTy.err != nullptr ? resultTy.err->enumName : std::string("IoError");
  const EnumLayout &layout = layoutOf(errName);
  const unsigned pathLane = layout.indices.at("NotFound").front();

  auto *okBlock = llvm::BasicBlock::Create(ctx_, "fs.ok", fn);
  auto *errBlock = llvm::BasicBlock::Create(ctx_, "fs.err", fn);
  auto *done = llvm::BasicBlock::Create(ctx_, "fs.done", fn);
  // 写类没有负载：成败全看原因码是不是 -1。读类看负载是不是 null。
  if (writes) {
    llvm::Value *code = builder_.CreateLoad(i64_, errSlot, "fs.code.read");
    builder_.CreateCondBr(builder_.CreateICmpEQ(code, llvm::ConstantInt::get(i64_, -1)),
                          okBlock, errBlock);
  } else {
    builder_.CreateCondBr(builder_.CreateIsNull(payload, "fs.missing?"), errBlock, okBlock);
  }

  // 对支：`Ok(负载)`。读类的负载已经是一份带引用的值，直接装进去，不再 retain。
  builder_.SetInsertPoint(okBlock);
  llvm::Value *ok = llvm::Constant::getNullValue(st);
  ok = builder_.CreateInsertValue(ok, llvm::ConstantInt::get(i8_, 1), 0, "ok.tag");
  if (!writes) ok = builder_.CreateInsertValue(ok, payload, 1, "ok.value");
  // 对支用不上路径，释放我们那一份引用。写类还要释放内容。
  dropValue(path, Ty(Ty::Text));
  if (contentTaken) dropValue(content, Ty(Ty::Text));
  builder_.CreateBr(done);
  llvm::BasicBlock *okEnd = builder_.GetInsertBlock();

  // 错支：`Err(IoError.变体(path))`。原因码 → 变体名，**永不假设枚举编号**
  // （编号来自推断层，见 `emit_types.cpp` 的 `collectEnums`）。
  builder_.SetInsertPoint(errBlock);
  llvm::Value *code = builder_.CreateLoad(i64_, errSlot, "fs.err.code");
  llvm::Value *tag = llvm::ConstantInt::get(i64_, layout.tags.at("Other"));
  tag = builder_.CreateSelect(builder_.CreateICmpEQ(code, llvm::ConstantInt::get(i64_, 2)),
                              llvm::ConstantInt::get(i64_, layout.tags.at("Invalid")), tag,
                              "err.invalid");
  tag = builder_.CreateSelect(builder_.CreateICmpEQ(code, llvm::ConstantInt::get(i64_, 1)),
                              llvm::ConstantInt::get(i64_, layout.tags.at("Denied")), tag,
                              "err.denied");
  tag = builder_.CreateSelect(builder_.CreateICmpEQ(code, llvm::ConstantInt::get(i64_, 0)),
                              llvm::ConstantInt::get(i64_, layout.tags.at("NotFound")), tag,
                              "err.tag");
  llvm::Value *slot = llvm::Constant::getNullValue(slotType(errName));
  slot = builder_.CreateInsertValue(slot, tag, 0, "err.slot.tag");
  slot = builder_.CreateInsertValue(slot, path, pathLane, "err.slot.path");
  llvm::Value *io = llvm::Constant::getNullValue(layout.type);
  io = builder_.CreateInsertValue(io, tag, 0, "err.io.tag");
  io = builder_.CreateInsertValue(io, slot, 1, "err.io.slot");
  llvm::Value *err = llvm::Constant::getNullValue(st);
  err = builder_.CreateInsertValue(err, llvm::ConstantInt::get(i8_, 0), 0, "err.tag");
  err = builder_.CreateInsertValue(err, io, 2, "err.value");
  // 写类的 `path` 和 `content` 都进了错误值/已用完，没有额外释放要做：
  // `path` 的所有权已经转进 `IoError` 的字段，`content` 是被借用的拷贝。
  if (contentTaken) dropValue(content, Ty(Ty::Text));
  builder_.CreateBr(done);
  llvm::BasicBlock *errEnd = builder_.GetInsertBlock();

  builder_.SetInsertPoint(done);
  auto *phi = builder_.CreatePHI(st, 2, "fs.result");
  phi->addIncoming(ok, okEnd);
  phi->addIncoming(err, errEnd);
  return ownedResult(phi, resultTy);
}

/// `fprintf(stderr, format, argument)`。
///
/// 为什么不直接在 IR 里引用 `@stderr`：那是个跨平台名字不一样的全局符号，
/// 而运行期本来就有一份 `stderr`，用一个小原语拿过来最省事。
void Emitter::emitFprintfStderr(const std::string &format, llvm::Value *argument) {
  auto *stream = builder_.CreateCall(
      runtimeFn("thesis_stderr_stream", llvm::FunctionType::get(ptr_, {}, false)), {},
      "stderr");
  auto *fprintfFn = runtimeFn(
      "fprintf", llvm::FunctionType::get(i32_, {ptr_, ptr_}, true));
  // `Text` 的值是一个托管指针，指针**背后**才是字节（8 字节长度前缀之后）。
  // 所以 `%s` 要的是 `textData()` 解出来的那个地址，不是 `Text` 本身。
  builder_.CreateCall(fprintfFn, {stream, rawStringConstant(format), textData(argument)});
}

}  // namespace thesis::emit_detail
