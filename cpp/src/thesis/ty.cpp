#include "thesis/ty.h"

#include <utility>

namespace thesis {

/* ---------- 生命周期 ----------
 *
 * Result 的两个分支类型用 unique_ptr 持有:Recursive 的情况(Result<A, Result<B, C>>)
 * 必须能表达,而 Ty 又到处都是按值拷贝的(节点上存一份、签名表里存一份),
 * 所以老老实实写五个特殊成员函数,而不是靠裸指针 + 手动 new。
 *
 * 这里的「简单」是有意的:Ty 只有 Result 会用堆,其余形态全是内联的
 * std::string / std::vector,所以拷贝的结果仍然和原来一样便宜。
 */

void Ty::freeResult() {
  delete ok;
  delete err;
  ok = nullptr;
  err = nullptr;
}

void Ty::copyResultFrom(const Ty &o) {
  freeResult();
  if (o.kind == Result) {
    ok = o.ok ? new Ty(*o.ok) : nullptr;
    err = o.err ? new Ty(*o.err) : nullptr;
  }
}

Ty::~Ty() { freeResult(); }

Ty::Ty(const Ty &o)
    : kind(o.kind),
      enumName(o.enumName),
      variantName(o.variantName),
      fields(o.fields),
      params(o.params),
      ret(o.ret),
      element(o.element),
      elementUnknown(o.elementUnknown),
      pendingArgs(o.pendingArgs),
      resultPartial(o.resultPartial) {
  copyResultFrom(o);
}

Ty &Ty::operator=(const Ty &o) {
  if (this == &o) return *this;
  kind = o.kind;
  enumName = o.enumName;
  variantName = o.variantName;
  fields = o.fields;
  params = o.params;
  ret = o.ret;
  element = o.element;
  elementUnknown = o.elementUnknown;
  pendingArgs = o.pendingArgs;
  resultPartial = o.resultPartial;
  copyResultFrom(o);
  return *this;
}

Ty::Ty(Ty &&o) noexcept
    : kind(o.kind),
      enumName(std::move(o.enumName)),
      variantName(std::move(o.variantName)),
      fields(std::move(o.fields)),
      ok(o.ok),
      err(o.err),
      params(std::move(o.params)),
      ret(std::move(o.ret)),
      element(std::move(o.element)),
      elementUnknown(o.elementUnknown),
      pendingArgs(o.pendingArgs),
      resultPartial(o.resultPartial) {
  o.ok = nullptr;
  o.err = nullptr;
}

Ty &Ty::operator=(Ty &&o) noexcept {
  if (this == &o) return *this;
  freeResult();
  kind = o.kind;
  enumName = std::move(o.enumName);
  variantName = std::move(o.variantName);
  fields = std::move(o.fields);
  ok = o.ok;
  err = o.err;
  params = std::move(o.params);
  ret = std::move(o.ret);
  element = std::move(o.element);
  elementUnknown = o.elementUnknown;
  pendingArgs = o.pendingArgs;
  resultPartial = o.resultPartial;
  o.ok = nullptr;
  o.err = nullptr;
  return *this;
}

/* ---------- 构造 ---------- */

Ty Ty::variant(std::string enumName, std::string variantName) {
  Ty t(Variant);
  t.enumName = std::move(enumName);
  t.variantName = std::move(variantName);
  return t;
}

Ty Ty::variant(std::string enumName, std::string variantName, std::vector<Ty> fields) {
  // 没有字段的变体就是一个编号:和 `-> Request` 里的那个 Variant 必须是同一个类型,
  // 否则同一个枚举的两支会在签名上变成两种形状。
  if (fields.empty()) return variant(std::move(enumName), std::move(variantName));
  return payload(std::move(enumName), std::move(variantName), std::move(fields));
}

Ty Ty::sized(std::string name) {
  Ty t(Sized);
  t.enumName = std::move(name);
  return t;
}

Ty Ty::tuple(std::vector<Ty> fields) {
  Ty t(Tuple);
  t.fields = std::move(fields);
  return t;
}

Ty Ty::payload(std::string enumName, std::string variantName, std::vector<Ty> fields) {
  Ty t(Payload);
  t.enumName = std::move(enumName);
  t.variantName = std::move(variantName);
  t.fields = std::move(fields);
  return t;
}

Ty Ty::result(Ty okTy, Ty errTy) {
  Ty t(Result);
  t.ok = new Ty(std::move(okTy));
  t.err = new Ty(std::move(errTy));
  return t;
}

Ty Ty::partialResult(Ty known) {
  Ty t(Result);
  t.ok = new Ty(known);
  t.err = new Ty(std::move(known));
  t.resultPartial = true;
  return t;
}

Ty Ty::option(Ty value) {
  Ty t(Option);
  t.element = std::make_shared<Ty>(std::move(value));
  return t;
}

Ty Ty::none() {
  Ty t(Option);
  t.elementUnknown = true;
  return t;
}

Ty Ty::closure(std::vector<Ty> params, Ty retTy) {
  Ty t(Closure);
  t.params = std::move(params);
  t.ret = std::make_shared<Ty>(std::move(retTy));
  return t;
}

Ty Ty::list(Ty elem) {
  Ty t(List);
  t.element = std::make_shared<Ty>(std::move(elem));
  t.elementUnknown = false;
  return t;
}

Ty Ty::emptyList() {
  Ty t(List);
  t.elementUnknown = true;
  return t;
}

Ty Ty::task(Ty result) {
  Ty t(Task);
  t.element = std::make_shared<Ty>(std::move(result));
  return t;
}

Ty Ty::channel(Ty element) {
  Ty t(Resource);
  t.enumName = "Channel";
  t.element = std::make_shared<Ty>(std::move(element));
  return t;
}

bool Ty::isCollectionName(const std::string &name) {
  return name == "Map" || name == "Set";
}

const std::vector<std::string> &Ty::capabilityNames() {
  static const std::vector<std::string> names = {"Console", "Fs",     "Env", "Clock",
                                                 "Net",     "Process", "Foreign"};
  return names;
}

bool Ty::isCapabilityName(const std::string &name) {
  for (const std::string &capability : capabilityNames()) {
    if (name == capability) return true;
  }
  return false;
}

Ty Ty::capability(std::string name) {
  Ty t(Capability);
  t.enumName = std::move(name);
  return t;
}

const std::vector<std::string> &Ty::resourceNames() {
  // 前两个是 6.2 的网络句柄；`FileReader` / `FileWriter` 是流式文件 I/O 的
  // 两个文件句柄（`fs_open_read` / `fs_open_write|append` 的结果）。
  static const std::vector<std::string> names = {"Listener", "Connection", "FileReader",
                                                 "FileWriter"};
  return names;
}

bool Ty::isResourceName(const std::string &name) {
  for (const std::string &resource : resourceNames()) {
    if (name == resource) return true;
  }
  return false;
}

Ty Ty::resource(std::string name) {
  Ty t(Resource);
  t.enumName = std::move(name);
  return t;
}

Ty Ty::collection(std::string name, std::vector<Ty> args) {
  Ty t(Collection);
  t.enumName = std::move(name);
  t.fields = std::move(args);
  t.pendingArgs = t.fields.empty() && (t.enumName == "Map" || t.enumName == "Set");
  return t;
}

/* ---------- 渲染 ---------- */

const char *Ty::llvmName() const {
  switch (kind) {
    case Unit: return "void";
    case Int: return "i64";
    case Float: return "double";
    case Bool: return "i1";
    case Text: return "ptr";
    case Path: return "ptr";
    case Collection: return "ptr";

    case Variant: return "i64";
    // Result 的表示由两个分支决定,不印成固定字符串 —— 见 emit.cpp。
    case Result: return "{ i8, ok, err }";
    case Payload: return "{ i64, … }";
    case Sized: return "iN";
    case Tuple: return "{ … }";
    case Closure: return "{ ptr, ptr }";
    case List: return "ptr";
    case Capability: return "ptr";
    case Resource: return "ptr";
    case Option: return "{ i8, typed payload }";
    case Decimal: return "{ i64, i64 }";
    case BigInt: return "ptr";
    case FloatArray: return "ptr";
    case Task: return "ptr";
    case ForeignHandle: return "ptr";
  }
  return "void";
}

std::string Ty::displayName() const {
  switch (kind) {
    case Unit: return "Unit";
    case Int: return "Int";
    case Float: return "Float";
    case Bool: return "Bool";
    case Text: return "Text";
    case Bytes: return "Bytes";
    case Path: return "Path";
    case Variant: return enumName + "." + variantName;

    case Option:
      return "Option<" + (elementUnknown ? std::string("?") : element->displayName()) + ">";
    case Result:
      return "Result<" + (ok ? ok->displayName() : std::string("Unit")) + ", " +
             (err ? err->displayName() : std::string("Unit")) + ">";
    case Tuple: {
      std::string s = "(";
      for (size_t i = 0; i < fields.size(); ++i) {
        if (i != 0) s += ", ";
        s += fields[i].displayName();
      }
      return s + ")";
    }
    case Sized: return enumName;
    case Payload: {
      std::string s = enumName + "." + variantName + "(";
      for (size_t i = 0; i < fields.size(); ++i) {
        if (i != 0) s += ", ";
        s += fields[i].displayName();
      }
      return s + ")";
    }
    case Closure: {
      std::string s = "Fn<";
      for (size_t i = 0; i < params.size(); ++i) {
        if (i != 0) s += ", ";
        s += params[i].displayName();
      }
      return s + "> -> " + (ret ? ret->displayName() : std::string("Unit"));
    }
    case Collection: {
      if (pendingArgs) return enumName == "Map" ? "Map<?, ?>" : "Set<?>";
      std::string s = enumName + "<";
      for (size_t i = 0; i < fields.size(); ++i) {
        if (i) s += ", ";
        s += fields[i].displayName();
      }
      return s + ">";
    }
    case List:
      return "List<" + (elementUnknown || !element ? std::string("?")
                                                   : element->displayName()) +
             ">";
    case Capability: return enumName;
    case Resource:
      if (isChannel())
        return "Channel<" + (element ? element->displayName() : std::string("?")) + ">";
      return enumName;
    case Decimal: return "Decimal";
    case BigInt: return "BigInt";
    case FloatArray: return "FloatArray";
    case Task:
      return "Task<" + (element ? element->displayName() : std::string("?")) + ">";
    case ForeignHandle: return "ForeignHandle";
  }
  return "Unit";
}

bool Ty::operator==(const Ty &o) const {
  if (kind != o.kind) return false;
  if (kind == Option) {
    return elementUnknown == o.elementUnknown &&
        (elementUnknown || (element && o.element && *element == *o.element));
  }
  if (kind == Task) {
    if (!element || !o.element) return element == o.element;
    return *element == *o.element;
  }
  if (kind == Result) {
    if (ok == nullptr || err == nullptr || o.ok == nullptr || o.err == nullptr) {
      return ok == o.ok && err == o.err;
    }
    return resultPartial == o.resultPartial && *ok == *o.ok && *err == *o.err;
  }
  if (kind == Payload || kind == Collection) {
    return enumName == o.enumName && variantName == o.variantName &&
        pendingArgs == o.pendingArgs && fields == o.fields;
  }
  if (kind == Closure) {
    // 参数逐个比、返回类型只比一层:函数类型不做子类型判断,相等就是相等。
    if (params != o.params) return false;
    if (!ret || !o.ret) return ret == o.ret;
    return *ret == *o.ret;
  }
  if (kind == List) {
    // 有一边是 `[]` 就先认下:空列表等着上下文补类型(见 `elementUnknown`)。
    if (elementUnknown || o.elementUnknown) return true;
    if (!element || !o.element) return element == o.element;
    return *element == *o.element;
  }
  if (kind == Capability) return enumName == o.enumName;
  if (kind == Resource) {
    if (enumName != o.enumName) return false;
    if (enumName != "Channel") return true;
    if (!element || !o.element) return element == o.element;
    return *element == *o.element;
  }
  return enumName == o.enumName && variantName == o.variantName;
}

}  // namespace thesis
