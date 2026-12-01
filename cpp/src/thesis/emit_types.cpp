// LLVM type layouts and value/slot conversions.
#include "thesis/emit_internal.h"
#include "thesis/sized_types.h"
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
/* 类型                                                                */
/* ==================================================================== */

llvm::Type *Emitter::slotType(const std::string &enumName) {
  auto it = slotCache_.find(enumName);
  if (it != slotCache_.end()) return it->second;
  const auto en = enums_.find(enumName);
  if (en == enums_.end()) bug("没有布局的枚举 " + enumName);
  if (en->second.building) throw ThesisError("枚举 " + enumName + " 按值包含了自己，大小算不出来")
      .withFile(program_.file).at(currentLine_, 1)
      .withHint("递归字段应已由类型检查标记为自动装盒；请保留此程序并报告未切断的布局依赖");
  // 「正在构建」这个标记必须随作用域复位。循环体里的 llvmType() 会递归回到
  // 这里,任何一处抛异常(递归枚举、bug()、未知类型)若把 building 留在 true,
  // 后续每一次布局查询都会误报 "recursive enum layout",掩盖真正的诊断。
  struct BuildingGuard {
    bool &flag;
    ~BuildingGuard() { flag = false; }
  } guard{en->second.building};
  en->second.building = true;
  // 同理,indices 先攒在本地表里,全部成功后再写回缓存 —— 否则抛异常会留下
  // 一份填了一半的字段下标。
  std::map<std::string, std::vector<unsigned>> builtIndices;
  // Share only fields at the same position with the exact LLVM type. No byte punning.
  std::vector<llvm::Type *> parts{i64_};
  std::map<std::pair<size_t, llvm::Type *>, unsigned> lanes;
  for (const auto &kv : en->second.fields) {
    auto &indices = builtIndices[kv.first];
    for (size_t i = 0; i < kv.second.size(); ++i) {
      llvm::Type *type = fieldStorageType(enumName, kv.first, i);
      auto inserted = lanes.emplace(std::make_pair(i, type), static_cast<unsigned>(parts.size()));
      if (inserted.second) parts.push_back(type);
      indices.push_back(inserted.first->second);
    }
  }
  auto *type = llvm::StructType::get(ctx_, parts);
  for (auto &kv : builtIndices) en->second.indices[kv.first] = std::move(kv.second);
  slotCache_[enumName] = type;
  return type;
}

Ty Emitter::resolveTypeRef(const TypeRef &t) {
  std::vector<TypeRef> identities;
  for (const auto &a : t.args) identities.push_back(typeIdentity(program_, a));
  for (const auto &d : program_.decls) {
    if (d.kind == Decl::Enum && d.en.genericOrigin == t.name && !d.en.genericOrigin.empty() &&
        d.en.name == specializationName(d.en.canonicalIdentity.empty() ? t.name : d.en.canonicalIdentity, identities)) return Ty::variant(d.en.name, "");
    if (d.kind == Decl::Enum && d.en.name == t.name && d.en.typeParams.empty()) return Ty::variant(t.name, "");
  }
  if (t.name == "Unit") return Ty(Ty::Unit);
  if (t.name == "Int") return Ty(Ty::Int);
  if (t.name == "Float") return Ty(Ty::Float);
  if (t.name == "Bool") return Ty(Ty::Bool);
  if (t.name == "Text") return Ty(Ty::Text);
  if (t.name == "Bytes") return Ty(Ty::Bytes);
  if (Ty::isCapabilityName(t.name)) return Ty::capability(t.name);
  if (t.name == "Path") return Ty(Ty::Path);
  // ROADMAP 7.4 的三个数值类型（缺这三行的话，签名的形参/返回值会退化成
  // `Ty::Unit`，`verifyModule` 报「参数个数不对」而不是一条能看的诊断）。
  if (t.name == "Decimal") return Ty(Ty::Decimal);
  if (t.name == "BigInt") return Ty(Ty::BigInt);
  if (t.name == "FloatArray") return Ty(Ty::FloatArray);

  if (findSizedType(t.name) != nullptr) return Ty::sized(t.name);
  if (t.name == "Tuple") {
    // 空元组就是 Unit `()`；单元素元组在语法层已经退化成括号，不会到这里。
    if (t.args.empty()) return Ty(Ty::Unit);
    std::vector<Ty> fields;
    for (const TypeRef &arg : t.args) fields.push_back(resolveTypeRef(arg));
    return Ty::tuple(std::move(fields));
  }
  if (t.name == "Option" && t.args.size() == 1) return Ty::option(resolveTypeRef(t.args[0]));
  if (t.name == "Result" && t.args.size() >= 2)
    return Ty::result(resolveTypeRef(t.args[0]), resolveTypeRef(t.args[1]));
  if (t.name == "List" && !t.args.empty()) return Ty::list(resolveTypeRef(t.args[0]));
  const char *collectionNames[] = {"Map", "Set"};
  for (const char *name : collectionNames) {
    if (t.name == name) {
      std::vector<Ty> args;
      for (const TypeRef &arg : t.args) args.push_back(resolveTypeRef(arg));
      return Ty::collection(t.name, std::move(args));
    }
  }
  if (t.name == "Fn") {
    std::vector<Ty> params;
    for (const TypeRef &p : t.args) params.push_back(resolveTypeRef(p));
    Ty ret = t.ret.empty() ? Ty(Ty::Unit) : resolveTypeRef(t.ret[0]);
    return Ty::closure(std::move(params), std::move(ret));
  }
  for (const auto &en : enums_) if (en.first == t.name) return Ty::variant(t.name, "");
  return Ty(Ty::Unit);
}

Expr Emitter::makeIdent(const std::string &name, size_t line) {
  Expr e; e.kind = ExprKind::Ident; e.text = name; e.line = line; return e;
}

llvm::Type *Emitter::llvmType(const Ty &t) {
  switch (t.kind) {
    case Ty::Unit:
      return voidTy_;
    case Ty::Int:
      return i64_;
    case Ty::Float:
      return doubleTy_;
    case Ty::Bool:
      return i1_;
    case Ty::Text:
    case Ty::Path:
    case Ty::Bytes:
      // `Bytes` 和 `Text` 一样是堆上的托管指针（8 字节长度 + 字节）。
      return ptr_;

    case Ty::Variant:
    case Ty::Payload:
      return layoutOf(t.enumName).type;
    case Ty::Sized: {
      const SizedTypeInfo *info = findSizedType(t.enumName);
      if (info == nullptr) throw ThesisError("不认识的定宽类型: " + t.enumName);
      if (info->floating) return info->bits == 32 ? llvm::Type::getFloatTy(ctx_) : doubleTy_;
      if (info->bits == 8) return i8_;
      if (info->bits == 32) return i32_;
      return i64_;
    }
    case Ty::Tuple: {
      // 不带标签的结构体：字段顺序就是书写顺序。`StructType::get` 会按布局
      // 唯一化，所以同形状的元组共享同一个类型对象，相等/访问代码可以缓存。
      std::vector<llvm::Type *> parts;
      parts.reserve(t.fields.size());
      for (const Ty &field : t.fields) parts.push_back(field.isUnit() ? i8_ : llvmType(field));
      return llvm::StructType::get(ctx_, parts);
    }
    case Ty::Result:
      return resultStruct(t);
    case Ty::Option:
      if (t.elementUnknown || !t.element) throw ThesisError("无法推导 None 的 Option 元素类型")
          .withCode(DiagCode::UnknownType).withFile(program_.file).at(currentLine_, 1)
          .withHint("给 Option 一个类型标注，或者在匹配/返回的位置写清楚它装的是什么");
      return llvm::StructType::get(ctx_, {i8_, t.element->isUnit() ? i8_ : llvmType(*t.element)});
    case Ty::Closure:
      return closureTy_;
    case Ty::List:
      return listTy_;
    case Ty::Collection:
      return ptr_;
    case Ty::Capability:
      // 能力就是一个机器字：null = 真的 OS 能力，非 null = 假能力句柄。
      // 不能像 Unit 一样丢掉 —— 真假是动态的，丢了就无从区分。
      return ptr_;
    case Ty::Resource:
      // 资源句柄也是一个不透明机器字：指向运行期句柄表里的一项。
      // 和能力的区别只在「谁释放」——资源由 `net_close` 释放，能力不归程序。
      return ptr_;
    case Ty::Decimal:
      // `Decimal` 是两个机器字（`{ i64 lo, i64 hi }`），**不是**指针。
      // 和运行期的 `ThesisDecimal` 布局一字不差，所以原语之间直接传值。
      return decimalTy_;
    case Ty::BigInt:
    case Ty::FloatArray:
      // 这两个上堆（载荷大小可变），所以是托管指针，走 1.4 的对象头。
      return ptr_;
    case Ty::Task:
      // 任务句柄是一个不透明指针：它不是受管对象，不参与引用计数。
      return ptr_;
    case Ty::ForeignHandle:
      // C 侧不透明指针（specs/foreign-handle-design.md §2）：原样传 `void*`。
      // thesis 侧不能解引用、比较或打印，所以发射器只需要这一个机器字。
      return ptr_;
  }
  return voidTy_;
}

const EnumLayout &Emitter::layoutOf(const std::string &enumName) {
  auto it = enums_.find(enumName);
  if (it == enums_.end()) bug("没有布局的枚举 " + enumName);
  if (!it->second.type)
    it->second.type = llvm::StructType::get(ctx_, {i64_, slotType(enumName)});
  return it->second;
}

unsigned Emitter::fieldIndex(const Expr &e, const EnumLayout &layout) const {
  if (e.intValue < 0) bug("字段下标为负:" + std::to_string(e.intValue));
  const auto &names = layout.indices;
  // Record parameters and annotated constants carry a general Variant type,
  // not a specific Payload variant. The sole variant defines the field lanes.
  if (names.size() != 1) bug("字段投影需要单变体枚举");
  auto it = names.begin();
  const size_t index = static_cast<size_t>(e.intValue);
  if (index >= it->second.size())
    bug("字段下标越界:" + std::to_string(e.intValue) + " / " +
        std::to_string(it->second.size()));
  return it->second[index];
}

llvm::Type *Emitter::resultSlotType(const Ty &branch) {
  // 一支的位置就是它自己的类型;`Unit` 没有运行期表示,占一个字节的位。
  return branch.isUnit() ? i8_ : llvmType(branch);
}

llvm::StructType *Emitter::resultStruct(const Ty &t) {
  // `{ i8 标签, 成功值, 失败值 }`,标签 1 = Ok、0 = Err。两支各有自己带类型的位置:
  // 不共用、不按位重解释,所以负载可以是 Text、列表、带字段的枚举……任何类型。
  // 代价是结构体比「两支挤一个槽」宽一点;换来的是 `Result<List<Session>, DbError>`
  // 这种签名第一次写得出来(ROADMAP.md 阶段 1 第 1 项)。
  if (t.resultPartial || t.ok == nullptr || t.err == nullptr)
    throw ThesisError("只写了 Result 的一支，另一支的类型推不出来")
        .withCode(DiagCode::UnknownType).withFile(program_.file).at(currentLine_, 1)
        .withHint("两支都要有类型：给函数写清返回类型，或者让 Ok(…) / Err(…) 的类型都出现在上下文里");
  return llvm::StructType::get(ctx_, {i8_, resultSlotType(*t.ok), resultSlotType(*t.err)});
}

llvm::Value *Emitter::coerceSlot(llvm::Value *v, const Ty &from, const Ty &to) {
  // 「声明类型 → 槽」和 `slotValue` 必须严格互逆,否则同一个值在存进去和取出来
  // 之后不是同一个东西。
  llvm::Type *want = llvmType(to);
  if (v->getType() == want) return v;
  if (from.kind == Ty::Variant || from.kind == Ty::Payload) {
    // 枚举 → 槽:带字段的取整个结构体;不带字段的只取编号。
    if (want->isStructTy()) return v;
    return builder_.CreateExtractValue(v, 0, "variant.tag");
  }
  if (from.kind == Ty::Result && to.kind != Ty::Result) {
    if (v->getType()->isStructTy()) return builder_.CreateExtractValue(v, 1, "result.payload");
    return v;
  }
  if (from.kind == Ty::Bool && want == i64_) return builder_.CreateZExt(v, i64_, "bool.wide");
  if (from.kind == Ty::Int && want == i1_) return builder_.CreateICmpNE(
      v, llvm::ConstantInt::get(i64_, 0), "int.bool");
  if (want == ptr_ && v->getType()->isPointerTy()) return v;
  if (want->isStructTy() && v->getType() == want) return v;
  return builder_.CreateBitCast(v, want, "slot.cast");
}

llvm::Value *Emitter::slotValue(llvm::Value *slot, const Ty &from, const Ty &to) {
  llvm::Type *want = llvmType(from);
  if (slot->getType() == want) return slot;
  if (from.kind == Ty::Variant || from.kind == Ty::Payload) {
    // 槽 → 枚举:带字段的整个结构体已经在槽里;不带字段的要补一个零负载。
    const EnumLayout &layout = layoutOf(from.enumName);
    if (slot->getType() == layout.type) return slot;
    llvm::Value *v = llvm::UndefValue::get(layout.type);
    v = builder_.CreateInsertValue(v, slot, 0, "variant.tag");
    v = builder_.CreateInsertValue(v, llvm::Constant::getNullValue(slotType(from.enumName)), 1,
                                   "variant.payload");
    return v;
  }
  if (from.kind == Ty::Bool && slot->getType() == i64_) {
    return builder_.CreateICmpNE(slot, llvm::ConstantInt::get(i64_, 0), "slot.bool");
  }
  if (slot->getType() == ptr_ && want->isPointerTy()) {
    return builder_.CreateBitCast(slot, want, "slot.ptr");
  }
  return builder_.CreateBitCast(slot, want, "slot.cast");
}


void Emitter::collectEnums() {
  for (const Decl &d : program_.decls)
    if (d.kind == Decl::Enum && d.en.typeParams.empty()) enums_[d.en.name] = EnumLayout{};
  for (const Decl &d : program_.decls) {
    if (d.kind != Decl::Enum || !d.en.typeParams.empty()) continue;
    EnumLayout layout;
    for (const VariantDecl &v : d.en.variants) {
      std::vector<Ty> fields;
      for (const Param &p : v.params) fields.push_back(resolveTypeRef(p.ty));
      layout.fields[v.name] = fields;
    }
    // 编号来自推断层,保证「check 之外的命令(比如 test 拼期望值)」用同一套。
    for (const VariantDecl &v : d.en.variants) {
      std::optional<long long> tag = typed_.variants.indexOf(d.en.name, v.name);
      if (!tag.has_value()) bug("变体没有编号:" + d.en.name + "." + v.name);
      layout.tags[v.name] = *tag;
    }
    enums_[d.en.name] = layout;
  }
  // 布局要在所有枚举都登记之后才算 —— 负载槽可能引用另一个枚举。
  for (auto &kv : enums_) layoutOf(kv.first);
}

}  // namespace thesis::emit_detail
