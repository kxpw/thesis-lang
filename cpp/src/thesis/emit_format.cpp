// Type-directed display into the test runtime's opaque string builder.
// These thunks only borrow values and never affect source-program stdout.
#include "thesis/emit_internal.h"
#include "thesis/sized_types.h"
#include <cstdio>

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"

namespace thesis::emit_detail {

std::string Emitter::enumDisplayName(const Ty &type) const {
  const EnumDecl *declaration = nullptr;
  for (const Decl &d : program_.decls)
    if (d.kind == Decl::Enum && d.en.name == type.enumName) declaration = &d.en;
  if (!declaration) return type.enumName;
  if (!declaration->genericOrigin.empty()) {
    for (const Decl &d : program_.decls)
      if (d.kind == Decl::Enum && d.en.name == declaration->genericOrigin) {
        declaration = &d.en;
        break;
      }
  }
  // Import resolution records "canonical-file#source-name" before mangling.
  const size_t separator = declaration->canonicalIdentity.rfind('#');
  if (separator != std::string::npos)
    return declaration->canonicalIdentity.substr(separator + 1);
  return declaration->name;
}

llvm::Function *Emitter::valuePrinterFor(const Ty &type) {
  const std::string key = valueTypeKey(type);
  auto found = valuePrinters_.find(key);
  if (found != valuePrinters_.end()) return found->second;
  if (!valueComparable(type)) bug("不可比较类型进入example结构打印: " + type.displayName());
  auto *function = llvm::Function::Create(
      llvm::FunctionType::get(voidTy_, {ptr_, ptr_}, false),
      llvm::GlobalValue::InternalLinkage,
      "__thesis_value_print_" + std::to_string(valuePrinters_.size()), mod_);
  valuePrinters_[key] = function;
  llvm::IRBuilder<> out(llvm::BasicBlock::Create(ctx_, "entry", function));
  auto argument = function->arg_begin();
  llvm::Value *address = &*argument++;
  llvm::Value *sink = &*argument;
  auto raw = [&](const std::string &text) {
    out.CreateCall(mod_.getFunction("thesis_format_raw"), {sink, rawStringConstant(text)});
  };
  auto child = [&](const Ty &childTy, llvm::Value *at) {
    out.CreateCall(valuePrinterFor(childTy), {at, sink});
  };
  auto *done = llvm::BasicBlock::Create(ctx_, "done", function);
  switch (type.kind) {
    case Ty::Unit:
      raw("()");
      out.CreateBr(done);
      break;
    case Ty::Int:
      out.CreateCall(mod_.getFunction("thesis_format_int"), {sink, out.CreateLoad(i64_, address)});
      out.CreateBr(done);
      break;
    case Ty::Float:
      out.CreateCall(mod_.getFunction("thesis_format_float"), {sink, out.CreateLoad(doubleTy_, address)});
      out.CreateBr(done);
      break;
    case Ty::Bool: {
      auto *text = out.CreateSelect(out.CreateLoad(i1_, address),
          rawStringConstant("true"), rawStringConstant("false"));
      out.CreateCall(mod_.getFunction("thesis_format_raw"), {sink, text});
      out.CreateBr(done);
      break;
    }
    case Ty::Text: case Ty::Path:
      out.CreateCall(mod_.getFunction("thesis_format_text"), {sink, out.CreateLoad(ptr_, address)});
      out.CreateBr(done);
      break;
    case Ty::Bytes:
      // `Bytes` 的打印必须是**逐字节稳定**的(标准②):用它自己的原语,
      // 十六进制 + 长度,而不是当文本读。任意字节可能不是合法 UTF-8。
      out.CreateCall(mod_.getFunction("thesis_format_bytes"), {sink, out.CreateLoad(ptr_, address)});
      out.CreateBr(done);
      break;
    case Ty::Decimal:
      // 固定的 4 位小数（specs/numeric-design.md §2.6）。走运行期的原语，
      // 因为编译期常量求值用的是同一个 `decimalFormat`。**走指针**（16 字节
      // 结构体的 MSVC ABI，见 emit_expr.cpp）。
      out.CreateCall(mod_.getFunction("thesis_format_decimal"), {sink, address});
      out.CreateBr(done);
      break;
    case Ty::BigInt:
      out.CreateCall(mod_.getFunction("thesis_format_bigint"), {sink, out.CreateLoad(ptr_, address)});
      out.CreateBr(done);
      break;
    case Ty::FloatArray:
      out.CreateCall(mod_.getFunction("thesis_format_floatarray"), {sink, out.CreateLoad(ptr_, address)});
      out.CreateBr(done);
      break;
    case Ty::Collection:
      out.CreateCall(mod_.getFunction("thesis_format_collection"), {sink, out.CreateLoad(ptr_, address)});
      out.CreateBr(done);
      break;
    case Ty::Capability:
      // 打印能力不是这门语言的功能：它是授权，不是数据。能走到这里说明
      // 源码里把一个能力当值用了（例如放进 example 的期望值），那条路已经
      // 被 T0461 拦掉；这里只是让 switch 完整。
      raw("<capability>");
      out.CreateBr(done);
      break;
    case Ty::Resource:
      // 资源句柄也不能打印：句柄只是个编号，打出来对读者没有意义。
      // 源码里能走到这里说明类型检查漏了（T0475）。
      bug("资源句柄进入打印器（type checker 必须先报 T0475）");
    case Ty::ForeignHandle:
      // C 句柄更不能打印：指针值暴露的是对象身份（T0481）。
      bug("C 句柄进入打印器（type checker 必须先报 T0481）");
    case Ty::Sized: {
      // 整数先扩展成 i64 再交给同一个格式化器（打印只有一套，避免两种宽度
      // 出现两份小数/负零规则）；`F32` 升成 double 同理。
      const SizedTypeInfo *info = findSizedType(type.enumName);
      if (info == nullptr) bug("unregistered sized type " + type.enumName);
      if (info->floating) {
        out.CreateCall(mod_.getFunction("thesis_format_float"),
                       {sink, out.CreateFPExt(out.CreateLoad(llvm::Type::getFloatTy(ctx_), address), doubleTy_)});
      } else {
        llvm::Value *raw = out.CreateLoad(llvmType(type), address);
        llvm::Value *wide = info->isSigned ? out.CreateSExt(raw, i64_) : out.CreateZExt(raw, i64_);
        out.CreateCall(mod_.getFunction("thesis_format_int"), {sink, wide});
      }
      out.CreateBr(done);
      break;
    }
    case Ty::Tuple: {
      // 打印成 `(A, B)`，和源码写法一致 —— example 的失败报告里读的就是这个。
      auto *structure = llvm::cast<llvm::StructType>(llvmType(type));
      raw("(");
      for (size_t i = 0; i < type.fields.size(); ++i) {
        if (i != 0) raw(", ");
        child(type.fields[i], out.CreateStructGEP(structure, address, static_cast<unsigned>(i)));
      }
      raw(")");
      out.CreateBr(done);
      break;
    }
    case Ty::Option: case Ty::Result: {
      auto *valueTy = llvm::cast<llvm::StructType>(llvmType(type));
      auto *tag = out.CreateLoad(i8_, out.CreateStructGEP(valueTy, address, 0));
      auto *success = llvm::BasicBlock::Create(ctx_, "payload", function);
      auto *failure = llvm::BasicBlock::Create(ctx_, "other", function);
      out.CreateCondBr(out.CreateICmpNE(tag, llvm::ConstantInt::get(i8_, 0)), success, failure);
      out.SetInsertPoint(success);
      raw(type.kind == Ty::Option ? "Some(" : "Ok(");
      child(type.kind == Ty::Option ? *type.element : *type.ok,
          out.CreateStructGEP(valueTy, address, 1));
      raw(")");
      out.CreateBr(done);
      out.SetInsertPoint(failure);
      if (type.kind == Ty::Option) raw("None");
      else {
        raw("Err(");
        child(*type.err, out.CreateStructGEP(valueTy, address, 2));
        raw(")");
      }
      out.CreateBr(done);
      break;
    }
    case Ty::Variant: case Ty::Payload: {
      const EnumLayout &layout = layoutOf(type.enumName);
      auto *tag = out.CreateLoad(i64_, out.CreateStructGEP(layout.type, address, 0));
      auto *invalid = llvm::BasicBlock::Create(ctx_, "invalid", function);
      auto *select = out.CreateSwitch(tag, invalid, layout.fields.size());
      const std::string display = enumDisplayName(type);
      for (const auto &variant : layout.fields) {
        auto *arm = llvm::BasicBlock::Create(ctx_, "variant." + variant.first, function);
        select->addCase(llvm::cast<llvm::ConstantInt>(
            llvm::ConstantInt::get(i64_, layout.tags.at(variant.first))), arm);
        out.SetInsertPoint(arm);
        raw(display + "." + variant.first);
        if (!variant.second.empty()) {
          raw("(");
          for (size_t i = 0; i < variant.second.size(); ++i) {
            if (i) raw(", ");
            auto *at = fieldAddress(out, address, type.enumName, variant.first, i);
            child(variant.second[i], at);
          }
          raw(")");
        }
        out.CreateBr(done);
      }
      out.SetInsertPoint(invalid);
      raw("<invalid " + display + ">");
      out.CreateBr(done);
      break;
    }
    case Ty::List: {
      const Ty &element = *type.element;
      llvm::Type *elementTy = element.isUnit() ? i8_ : llvmType(element);
      auto *entry = out.GetInsertBlock();
      auto *list = out.CreateLoad(ptr_, address);
      auto *count = out.CreateLoad(i64_, list);
      auto *data = out.CreateGEP(i8_, list, llvm::ConstantInt::get(i64_, 16));
      raw("[");
      auto *loop = llvm::BasicBlock::Create(ctx_, "list.loop", function);
      auto *item = llvm::BasicBlock::Create(ctx_, "list.item", function);
      auto *comma = llvm::BasicBlock::Create(ctx_, "list.comma", function);
      auto *print = llvm::BasicBlock::Create(ctx_, "list.print", function);
      auto *end = llvm::BasicBlock::Create(ctx_, "list.end", function);
      out.CreateBr(loop);
      out.SetInsertPoint(loop);
      auto *index = out.CreatePHI(i64_, 2, "index");
      index->addIncoming(llvm::ConstantInt::get(i64_, 0), entry);
      out.CreateCondBr(out.CreateICmpULT(index, count), item, end);
      out.SetInsertPoint(item);
      out.CreateCondBr(out.CreateICmpEQ(index, llvm::ConstantInt::get(i64_, 0)), print, comma);
      out.SetInsertPoint(comma);
      raw(", ");
      out.CreateBr(print);
      out.SetInsertPoint(print);
      child(element, out.CreateGEP(elementTy, data, index));
      auto *next = out.CreateAdd(index, llvm::ConstantInt::get(i64_, 1));
      out.CreateBr(loop);
      index->addIncoming(next, print);
      out.SetInsertPoint(end);
      raw("]");
      out.CreateBr(done);
      break;
    }
    case Ty::Closure:
      bug("闭包进入example打印thunk");
  }
  out.SetInsertPoint(done);
  out.CreateRetVoid();
  return function;
}

}  // namespace thesis::emit_detail


