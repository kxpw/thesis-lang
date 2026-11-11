#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "value_type.h"
#include "test_report.h"

// memory-design.md §3.2: every Text is `refs | size | UTF-8 payload | NUL`, and the
// pointer is the payload, so C-string helpers stay unchanged. Literals carry refs == -1
// in .rodata (emitter's stringConstant) and are never counted or written.
namespace {
struct TextHeader { int64_t refs, size; };
constexpr int64_t kPermanentText = -1;
TextHeader *textHeader(const char *p) { return reinterpret_cast<TextHeader *>(const_cast<char *>(p)) - 1; }
const char *textNew(const std::string &s) noexcept {
  auto *h = static_cast<TextHeader *>(std::malloc(sizeof(TextHeader) + s.size() + 1));
  if (!h) std::abort();
  h->refs = 1;
  h->size = static_cast<int64_t>(s.size());
  std::memcpy(h + 1, s.c_str(), s.size() + 1);
  return reinterpret_cast<const char *>(h + 1);
}
}

extern "C" const char *thesis_retain(const char *p) noexcept {
  if (p && textHeader(p)->refs != kPermanentText) ++textHeader(p)->refs;
  return p;
}
extern "C" void thesis_release(const char *p) noexcept {
  if (!p) return;
  TextHeader *h = textHeader(p);
  if (h->refs == kPermanentText) return;
  if (h->refs <= 0) std::abort();
  if (--h->refs == 0) std::free(h);
}
extern "C" const char *thesis_concat(const char *a, const char *b) noexcept {
  if (!a || !b) std::abort();
  return textNew(std::string(a) + b);
}
extern "C" const char *thesis_env_get(const char *name, const char *fallback) noexcept {
  if (!name || !fallback) std::abort();
  const char *value = std::getenv(name);
  return textNew(value ? value : fallback);
}
extern "C" const char *thesis_path_join(const char *base, const char *child) noexcept {
  if (!base || !child) std::abort();
  return textNew((std::filesystem::path(base) / std::filesystem::path(child)).generic_string());
}
extern "C" const char *thesis_path_name(const char *path) noexcept {
  if (!path) std::abort();
  return textNew(std::filesystem::path(path).filename().generic_string());
}

// ---- Text 操作 ----
//
// 索引一律按**码点**算,和前端 `utf8.cpp` 的 `decode` 逐字节对齐:同一段字节,
// 前端算出的列数和这里算出的下标必须相等,否则 `text_slice` 会在多字节字符
// 中间切一刀,把「半个汉字」交出去。非法字节按一个 U+FFFD(宽度 1)计,
// 这也是 `decode` 的行为 —— 两份实现刻意写成同一个算法,不是巧合。
namespace {
// 位置 i 处一个码点的字节宽度。和 utf8.cpp 的 decode 分支一一对应。
int64_t cpWidth(const char *s, int64_t i, int64_t n) noexcept {
  const unsigned char b = static_cast<unsigned char>(s[i]);
  auto cont = [&](int64_t k) { return k < n && (static_cast<unsigned char>(s[k]) & 0xC0) == 0x80; };
  if (b < 0x80) return 1;
  if ((b & 0xE0) == 0xC0 && cont(i + 1)) return 2;
  if ((b & 0xF0) == 0xE0 && cont(i + 1) && cont(i + 2)) return 3;
  if ((b & 0xF8) == 0xF0 && cont(i + 1) && cont(i + 2) && cont(i + 3)) return 4;
  return 1;  // 非法字节:U+FFFD,宽 1
}
}  // namespace

// 码点个数。和 `len(List)` 分开:列表的长度是元素数,文本的长度是字符数 ——
// 一个汉字是一个字符、三个字节,用户要看的是前者。
extern "C" int64_t thesis_text_len(const char *text) noexcept {
  if (!text) std::abort();
  const int64_t n = static_cast<int64_t>(std::strlen(text));
  int64_t count = 0;
  for (int64_t i = 0; i < n; i += cpWidth(text, i, n)) ++count;
  return count;
}

// 码点区间 [begin, end) -> 新的 Text。
// 越界**夹紧**而不是报错:和 `list_get` 用 fallback 兜底是同一条立场——
// 错误是值,不是异常。begin > end 时得到空串,不中止进程。
extern "C" const char *thesis_text_slice(const char *text, int64_t begin, int64_t end) noexcept {
  if (!text) std::abort();
  if (begin < 0) begin = 0;
  if (end < 0) end = 0;
  const int64_t n = static_cast<int64_t>(std::strlen(text));
  int64_t i = 0, cp = 0;
  int64_t from = n, to = n;
  // 走到 begin 记下起点、走到 end 记下终点;两者都按码点计。
  // 只在还没记下时赋值,所以 end < begin 时 to < from,下面返回空串。
  while (i < n) {
    if (cp == begin) from = i;
    if (cp == end) { to = i; break; }
    i += cpWidth(text, i, n);
    ++cp;
  }
  if (cp == begin) from = i;
  if (cp == end) to = i;
  if (from > to) return textNew("");
  return textNew(std::string(text).substr(static_cast<size_t>(from),
                                          static_cast<size_t>(to - from)));
}

// 子串是否存在。按字节找就够了:UTF-8 的自同步性保证一个合法的 UTF-8 片段
// 不会出现在另一个多字节字符的内部。
//
// 返回 `bool` 而不是 `int64_t`:`Bool` 在 IR 里是 `i1`。照 `thesis_text_equal`
// 的 `i64` 写会在 `bitcast i64 -> i1` 上被 LLVM 的校验器拦下——那条路能走通
// 只是因为 `emitBinary` 自己多补了一道 `ICmpNE`。
extern "C" bool thesis_text_contains(const char *text, const char *needle) noexcept {
  if (!text || !needle) std::abort();
  return std::strstr(text, needle) != nullptr;
}

// Int -> Text。这是插值 `{n}` 缺的那一块:插值里只放 Text(T0437),
// 而此前没有任何办法把数字变成文本,于是「打印」和「值」之间断了路。
extern "C" const char *thesis_text_from_int(int64_t value) noexcept {
  return textNew(std::to_string(value));
}

// Text -> Int,**严格解析**:整串必须正好是一个十进制整数。
// 解析不了就给调用者给的 fallback —— 不用 0 当「解析失败」,因为 0 是合法值,
// 那样会让 `text_to_int("abc", 0)` 和 `text_to_int("0", 0)` 分不开。
// 和 `map_get` / `list_get` 的 fallback 约定一致。
extern "C" int64_t thesis_text_int(const char *text, int64_t fallback) noexcept {
  if (!text) std::abort();
  const char *p = text;
  if (*p == '+' || *p == '-') ++p;
  if (*p == '\0') return fallback;              // "" / "+" / "-"
  for (const char *q = p; *q; ++q)
    if (*q < '0' || *q > '9') return fallback;  // 尾随垃圾、空白、"0x10" 一律拒绝
  errno = 0;
  const long long value = std::strtoll(text, nullptr, 10);
  if (errno == ERANGE) return fallback;         // 超出 Int 的 64 位范围
  return static_cast<int64_t>(value);
}

// 闭包环境。闭包是一个可以返回、可以存进别处的值,所以它捕获的那块环境不能
// 放在造它的函数的栈上 —— 函数一返回,那块栈就没了(ROADMAP.md §6)。
// ponytail: 环境现在只分配不释放(memory-design.md §3.6 第 4 步);它持有的 Text /
// 列表 / 集合句柄各占一份计数,所以这是有界的泄漏,不是悬垂。
extern "C" void *thesis_env_new(int64_t size) noexcept {
  if (size < 0) std::abort();
  void *p = std::malloc(size == 0 ? 1 : static_cast<size_t>(size));
  if (!p) std::abort();
  return p;
}

extern "C" int64_t thesis_text_equal(const char *a, const char *b) noexcept {
  if (!a || !b) std::abort();
  return std::strcmp(a, b) == 0;
}
extern "C" int64_t thesis_text_compare(const char *a, const char *b) noexcept {
  if (!a || !b) std::abort();
  return std::strcmp(a, b);
}

namespace {
using Value = std::variant<int64_t, std::string>;
using Map = std::map<Value, Value>;
using Set = std::set<Value>;
using Graph = std::map<Value, Set>;
using Storage = std::variant<Map, Set, std::vector<Value>, std::deque<Value>, std::list<Value>, Graph>;

// Each box owns a copy, never an address into the caller's stack. The descriptor
// visits only the active fields, so padding and inactive enum lanes are opaque.
struct OwnedValue {
  const ThesisValueType *type = nullptr;
  void *bytes = nullptr;
  OwnedValue() = default;
  OwnedValue(const ThesisValueType *t, const void *source) : type(t) {
    if (!t || t->size < 0 || !source) std::abort();
    bytes = std::malloc(t->size == 0 ? 1 : static_cast<size_t>(t->size));
    if (!bytes) std::abort();
    std::memcpy(bytes, source, static_cast<size_t>(t->size));
    if (type->retain) type->retain(bytes);
  }
  OwnedValue(const OwnedValue &) = delete;
  OwnedValue &operator=(const OwnedValue &) = delete;
  OwnedValue(OwnedValue &&other) noexcept : type(other.type), bytes(other.bytes) {
    other.bytes = nullptr;
  }
  OwnedValue &operator=(OwnedValue &&other) noexcept {
    if (this != &other) {
      reset();
      type = other.type;
      bytes = other.bytes;
      other.bytes = nullptr;
    }
    return *this;
  }
  ~OwnedValue() { reset(); }
  void reset() noexcept {
    if (!bytes) return;
    if (type->release) type->release(bytes);
    std::free(bytes);
    bytes = nullptr;
  }
};
struct ValueEntry {
  OwnedValue key;
  OwnedValue value;
};
struct ValueCollection {
  const ThesisValueType *keyType;
  const ThesisValueType *valueType;  // null for Set
  std::vector<ValueEntry> entries;
  size_t find(const void *key) const {
    for (size_t i = 0; i < entries.size(); ++i)
      if (keyType->equal(entries[i].key.bytes, key)) return i;
    return entries.size();
  }
};

struct Collection {
  int64_t kind, keyType, valueType;
  // 句柄就是对象地址,所以引用计数只能存在对象里(memory-design.md §3.6 第 4 步)。
  // 计数归零 → 从 `registry` 摘掉并销毁,和 `Text` / 列表头同一套 R1/R2/R3。
  int64_t refs = 1;
  Storage data;
  std::unique_ptr<ValueCollection> values;
};
std::map<void *, std::unique_ptr<Collection>> registry;
// `listAllocations` 已经不存在了:列表缓冲区现在自带 `refs | count | elemKind` 头,
// 用和 `Text` 同一套引用计数释放(memory-design.md §3.2 / §3.6 第 3 步)。
//
// `registry` 现在是个**临时表**,不是永久登记册:句柄计数归零就从这里摘掉
// (`thesis_collection_release`)。发射器在作用域退出和函数返回时统一扫一遍,
// 所以正常情况下进程退出时这里应该是空的 —— `thesis_collection_live` 就是
// 给测试验证这一点的入口。
[[noreturn]] void fail(const char *message) {
  std::fprintf(stderr, "thesis collection error: %s\n", message);
  std::abort();
}
template<class F> auto boundary(F f) noexcept -> decltype(f()) {
  try { return f(); }
  catch (const std::exception &e) { fail(e.what()); }
  catch (...) { fail("unknown runtime failure"); }
}
void checkTag(int64_t tag) { if (tag < 0 || tag > 2) fail("invalid type tag"); }
Collection &get(void *handle) {
  auto it = registry.find(handle);
  if (it == registry.end()) fail("invalid collection handle");
  return *it->second;
}
Value value(int64_t tag, int64_t number, const char *text) {
  if (tag == 2) {
    if (!text) fail("null text value");
    return std::string(text);
  }
  if (tag == 1 && number != 0 && number != 1) fail("invalid Bool value");
  return number;
}
size_t size(const Collection &c) {
  if (c.values) return c.values->entries.size();
  return std::visit([](const auto &data) { return data.size(); }, c.data);
}
template<class Sequence> bool readSequence(Sequence &xs, int64_t op, int64_t index, Value &out) {
  if (xs.empty()) return false;
  if (op == 0) {
    if (index < 0 || static_cast<uint64_t>(index) >= xs.size()) return false;
    out = *std::next(xs.begin(), index);
  } else if (op == 1) { out = xs.back(); xs.pop_back(); }
  else { out = xs.front(); xs.erase(xs.begin()); }
  return true;
}
bool read(Collection &c, int64_t op, int64_t a, const char *at, Value &out) {
  if (op < 0 || op > 2) fail("invalid read operation");
  if (c.kind == 0 && op == 0) {
    auto &xs = std::get<Map>(c.data);
    auto it = xs.find(value(c.keyType, a, at));
    if (it == xs.end()) return false;
    out = it->second;
    return true;
  }
  if ((c.kind == 1 || c.kind == 6) && op == 0) {
    auto &xs = std::get<Set>(c.data);
    if (a < 0 || static_cast<uint64_t>(a) >= xs.size()) return false;
    out = *std::next(xs.begin(), a);
    return true;
  }
  if (c.kind == 2 && op != 2) return readSequence(std::get<std::vector<Value>>(c.data), op, a, out);
  if (c.kind == 3 && op != 1) return readSequence(std::get<std::deque<Value>>(c.data), op, a, out);
  if (c.kind == 4) return readSequence(std::get<std::deque<Value>>(c.data), op, a, out);
  if (c.kind == 5) return readSequence(std::get<std::list<Value>>(c.data), op, a, out);
  fail("unsupported read operation");
}
}

extern "C" void *thesis_collection_new(int64_t kind, int64_t keyType, int64_t valueType) noexcept {
  return boundary([&]() -> void * {
    if (kind < 0 || kind > 7) fail("invalid collection kind");
    checkTag(keyType); checkTag(valueType);
    auto c = std::make_unique<Collection>();
    c->kind = kind; c->keyType = keyType; c->valueType = valueType;
    if (kind == 0) c->data = Map{};
    else if (kind == 1 || kind == 6) c->data = Set{};
    else if (kind == 2) c->data = std::vector<Value>{};
    else if (kind == 3 || kind == 4) c->data = std::deque<Value>{};
    else if (kind == 5) c->data = std::list<Value>{};
    else c->data = Graph{};
    auto *handle = c.get();
    registry.emplace(handle, std::move(c));
    return handle;
  });
}
// Composite Map/Set values use type-directed ownership instead of scalar tags.
// These handles share the existing retain/release/size/live contract. Linear
// lookup deliberately needs only equality, never invented ordering for records.
extern "C" void *thesis_value_collection_new(int64_t kind, const ThesisValueType *key,
                                             const ThesisValueType *val) noexcept {
  return boundary([&]() -> void * {
    if ((kind != 0 && kind != 1) || !key || key->size < 0 || !key->equal ||
        (kind == 0 && (!val || val->size < 0))) fail("invalid value collection type");
    auto c = std::make_unique<Collection>();
    c->kind = kind;
    c->keyType = c->valueType = -1;
    c->values = std::make_unique<ValueCollection>();
    c->values->keyType = key;
    c->values->valueType = kind == 0 ? val : nullptr;
    auto *handle = c.get();
    registry.emplace(handle, std::move(c));
    return handle;
  });
}
extern "C" void thesis_value_collection_write(void *handle, int64_t op,
                                               const void *key, const void *val) noexcept {
  boundary([&] {
    auto &c = get(handle);
    if (!c.values || !key || (op != 0 && op != 2)) fail("invalid value collection write");
    auto &xs = *c.values;
    const size_t found = xs.find(key);
    if (op == 2) {
      if (found != xs.entries.size()) xs.entries.erase(xs.entries.begin() + found);
      return;
    }
    // Acquire all new references before releasing an existing entry: a source
    // value can alias a borrowed result from this very collection.
    ValueEntry entry;
    entry.key = OwnedValue(xs.keyType, key);
    if (c.kind == 0) {
      if (!val) fail("null map value");
      entry.value = OwnedValue(xs.valueType, val);
    }
    if (found == xs.entries.size()) xs.entries.push_back(std::move(entry));
    else if (c.kind == 0) xs.entries[found] = std::move(entry);
  });
}
extern "C" int64_t thesis_value_collection_read(void *handle, const void *key,
                                                void *out) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = get(handle);
    if (!c.values || c.kind != 0 || !key || !out) fail("invalid value collection read");
    auto &xs = *c.values;
    const size_t found = xs.find(key);
    if (found == xs.entries.size()) return 0;
    std::memcpy(out, xs.entries[found].value.bytes, static_cast<size_t>(xs.valueType->size));
    return 1;
  });
}
extern "C" int64_t thesis_value_collection_contains(void *handle, const void *key) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = get(handle);
    if (!c.values || !key) fail("invalid value collection query");
    return c.values->find(key) != c.values->entries.size();
  });
}
extern "C" void thesis_value_collection_at(void *handle, int64_t index,
                                            void *outKey, void *outValue) noexcept {
  boundary([&] {
    auto &c = get(handle);
    if (!c.values || index < 0 || static_cast<uint64_t>(index) >= c.values->entries.size())
      fail("value collection index out of bounds");
    const auto &entry = c.values->entries[static_cast<size_t>(index)];
    if (outKey) std::memcpy(outKey, entry.key.bytes, static_cast<size_t>(c.values->keyType->size));
    if (outValue) {
      if (c.kind != 0) fail("Set has no mapped value");
      std::memcpy(outValue, entry.value.bytes, static_cast<size_t>(c.values->valueType->size));
    }
  });
}
extern "C" int64_t thesis_collection_equal(void *left, void *right) noexcept {
  return boundary([&]() -> int64_t {
    const auto &a = get(left);
    const auto &b = get(right);
    if ((a.kind != 0 && a.kind != 1) || (b.kind != 0 && b.kind != 1))
      fail("collection type does not support equality");
    if (a.kind != b.kind || a.keyType != b.keyType || a.valueType != b.valueType) return 0;
    if (static_cast<bool>(a.values) != static_cast<bool>(b.values)) return 0;
    if (!a.values) return a.data == b.data;
    const auto &av = *a.values;
    const auto &bv = *b.values;
    if (av.keyType != bv.keyType || av.valueType != bv.valueType ||
        av.entries.size() != bv.entries.size()) return 0;
    if (a.kind == 0 && !av.valueType->equal) fail("map value does not support equality");
    for (const auto &entry : av.entries) {
      const size_t index = bv.find(entry.key.bytes);
      if (index == bv.entries.size()) return 0;
      if (a.kind == 0 && !av.valueType->equal(entry.value.bytes, bv.entries[index].value.bytes))
        return 0;
    }
    return 1;
  });
}

// memory-design.md §3.6 step 1: unregister before destroying, so double release and
// use-after-release hit get()'s "invalid collection handle" instead of freed memory.
// ponytail: a later allocation may reuse the address and revive a stale handle; add a
// generation counter to the handle if the emitter ever releases while copies remain.
extern "C" void *thesis_collection_retain(void *handle) noexcept {
  if (handle) ++get(handle).refs;
  return handle;
}
extern "C" void thesis_collection_release(void *handle) noexcept {
  // null 当做法是无操作,理由和 `free(nullptr)` 相同:这是公开的 C ABI。
  // 发射器在所有退出路径上扫一遍句柄槽,那槽可能是 null(还没走到创建就退出了)。
  // 真正的重复释放(非 null 句柄第二次进这里)仍然是错误。
  if (handle == nullptr) return;
  boundary([&] {
    Collection &c = get(handle);
    if (c.refs <= 0) fail("invalid collection handle");
    if (--c.refs != 0) return;
    // 先从表里摘掉,再销毁:否则释放后残留的句柄会摸到野内存,而不是 `fail`。
    auto it = registry.find(handle);
    auto owned = std::move(it->second);
    registry.erase(it);
  });
}
// memory-design.md §3.2/§3.6 step 3: list buffers carry a header too. The payload pointer
// is still what `list.data` holds in IR, so every GEP/load the emitter emits stays as is.
//
// 头里直接存 `count` 和 `elemKind`,而不是照文档写的「refs | size」两个字:
// 释放要递归,而递归时需要知道「这层有几个元素、元素是不是指针」。发射器知道
// 类型,但只对**最外层**知道 —— 嵌套列表的内层类型不在任何运行期值里。
// 把头写全,每一层就自描述,递归不需要任何反射(正是 §3.6 第 3 步要求的效果)。
// 和 `registry` 分开一个匿名命名空间:下面那些 `extern "C"` 必须在全局作用域,
// 而这个头和它的访问函数不该有外部链接。
namespace {
struct ListHeader {
  int64_t refs;
  int64_t count;
  int64_t elemKind;  // 0 = 纯数据,1 = Text,2 = List(递归)
};
ListHeader *listHeader(void *p) {
  return reinterpret_cast<ListHeader *>(static_cast<char *>(p)) - 1;
}
}

// 返回 buffer 本身,理由和 `thesis_retain` 完全一样:发射器要在
// `insertvalue` 里把「加过计数的那份」装回结构体,而 IR 里它是 `ptr @(ptr)`。
// 声明成 `void` 会让发射器拿回一个垃圾指针 —— 那个值随后的每次 GEP 都会崩。
extern "C" void *thesis_list_retain(void *buffer) noexcept {
  if (buffer) ++listHeader(buffer)->refs;
  return buffer;
}
// `elemKind` 决定要不要先递归释放元素,再释放自己。
// 元素只在**最后一次** drop 时才放:共享缓冲区不会被另一个持有者读到已释放的元素。
extern "C" void thesis_list_release(void *buffer) noexcept {
  if (!buffer) return;  // 空列表的 data 就是 null,和 free(nullptr) 同理
  ListHeader *h = listHeader(buffer);
  if (h->refs <= 0) std::abort();
  if (--h->refs != 0) return;
  if (h->elemKind == 1) {
    auto **items = static_cast<const char **>(buffer);
    for (int64_t i = 0; i < h->count; ++i) thesis_release(items[i]);
  } else if (h->elemKind == 2) {
    // 嵌套列表的元素不是一个裸指针,而是 `List` 的运行期表示
    // `{ i64 len, ptr data }`。游标属于 Iterator 状态,不属于 List 值。
    // 用与 LLVM 发射器一致的两字布局逐个访问,否则第二个元素会越界。
    struct ListValue { int64_t length; void *data; };
    auto *items = static_cast<ListValue *>(buffer);
    for (int64_t i = 0; i < h->count; ++i) thesis_list_release(items[i].data);
  }
  std::free(h);
}
extern "C" void *thesis_list_new(int64_t count, int64_t elementSize, int64_t elemKind) noexcept {
  return boundary([&]() -> void * {
    if (count < 0 || elementSize <= 0 || elemKind < 0 || elemKind > 2) fail("invalid list allocation size");
    const uint64_t elements = static_cast<uint64_t>(count);
    const uint64_t size = static_cast<uint64_t>(elementSize);
    if (elements > std::numeric_limits<size_t>::max() / size ||
        elements * size > std::numeric_limits<size_t>::max() - sizeof(ListHeader))
      fail("invalid list allocation size");
    if (count == 0) return nullptr;
    auto *h = static_cast<ListHeader *>(std::malloc(sizeof(ListHeader) + elements * size));
    if (!h) fail("out of memory");
    h->refs = 1;
    h->count = count;
    h->elemKind = elemKind;
    return static_cast<void *>(h + 1);
  });
}
// 活着的句柄数。存在的唯一理由是**测试**:引用计数漏掉一对 retain/release
// 在功能上完全看不出来,只表现为内存只涨不停。有这个计数就能力断言
// 「跑完这段循环,registry 回到 0」。生产路径不读它。
extern "C" int64_t thesis_collection_live() noexcept {
  return static_cast<int64_t>(registry.size());
}
extern "C" int64_t thesis_collection_size(void *handle) noexcept {
  return boundary([&]() { return static_cast<int64_t>(size(get(handle))); });
}
extern "C" void thesis_collection_write(void *handle, int64_t op, int64_t a, const char *at, int64_t b, const char *bt) noexcept {
  boundary([&]() {
    auto &c = get(handle);
    if (op < 0 || op > 4) fail("invalid write operation");
    // Sequence values use a/at, exactly like Set and Tree elements.
    Value key = value(c.kind == 0 || c.kind == 7 ? c.keyType : c.valueType, a, at);
    if (c.kind == 0) {
      auto &xs = std::get<Map>(c.data);
      if (op == 0) xs.insert_or_assign(key, value(c.valueType, b, bt));
      else if (op == 2) xs.erase(key);
      else fail("unsupported map operation");
    } else if (c.kind == 1 || c.kind == 6) {
      auto &xs = std::get<Set>(c.data);
      if (op == 0) xs.insert(key);
      else if (op == 2) xs.erase(key);
      else fail("unsupported set/tree operation");
    } else if (c.kind == 7) {
      auto &xs = std::get<Graph>(c.data);
      if (op == 0) xs.emplace(key, Set{});
      else if (op == 2) { xs.erase(key); for (auto &vertex : xs) vertex.second.erase(key); }
      else if (op == 3 || op == 4) {
        Value to = value(c.keyType, b, bt);
        auto from = xs.find(key);
        if (from != xs.end()) {
          if (op == 3 && xs.count(to)) from->second.insert(to);
          if (op == 4) from->second.erase(to);
        }
      } else fail("unsupported graph operation");
    } else if (c.kind == 2 && op == 0) std::get<std::vector<Value>>(c.data).push_back(key);
    else if ((c.kind == 3 || c.kind == 4) && op == 0) std::get<std::deque<Value>>(c.data).push_back(key);
    else if (c.kind == 4 && op == 1) std::get<std::deque<Value>>(c.data).push_front(key);
    else if (c.kind == 5 && op == 0) std::get<std::list<Value>>(c.data).push_back(key);
    else if (c.kind == 5 && op == 1) std::get<std::list<Value>>(c.data).push_front(key);
    else fail("unsupported sequence operation");
  });
}
extern "C" int64_t thesis_collection_read_int(void *handle, int64_t op, int64_t a, const char *at, int64_t fallback) noexcept {
  return boundary([&]() {
    auto &c = get(handle);
    if (c.valueType == 2) fail("expected numeric collection");
    Value out;
    return read(c, op, a, at, out) ? std::get<int64_t>(out) : fallback;
  });
}
extern "C" const char *thesis_collection_read_text(void *handle, int64_t op, int64_t a, const char *at, const char *fallback) noexcept {
  return boundary([&]() -> const char * {
    auto &c = get(handle);
    if (c.valueType != 2 || !fallback) fail("expected text collection and fallback");
    Value out;
    // Always a fresh reference, even on a miss: callers may own and release it.
    return textNew(read(c, op, a, at, out) ? std::get<std::string>(out) : std::string(fallback));
  });
}
extern "C" int64_t thesis_collection_query(void *handle, int64_t op, int64_t a, const char *at, int64_t b, const char *bt) noexcept {
  return boundary([&]() -> int64_t {
    auto &c = get(handle);
    Value key = value(c.kind == 0 || c.kind == 7 ? c.keyType : c.valueType, a, at);
    if (op == 0) {
      if (c.kind == 0) return std::get<Map>(c.data).count(key);
      if (c.kind == 1 || c.kind == 6) return std::get<Set>(c.data).count(key);
      if (c.kind == 7) return std::get<Graph>(c.data).count(key);
      if (c.kind == 2) { auto &xs = std::get<std::vector<Value>>(c.data); return std::find(xs.begin(), xs.end(), key) != xs.end(); }
      if (c.kind == 3 || c.kind == 4) { auto &xs = std::get<std::deque<Value>>(c.data); return std::find(xs.begin(), xs.end(), key) != xs.end(); }
      auto &xs = std::get<std::list<Value>>(c.data); return std::find(xs.begin(), xs.end(), key) != xs.end();
    }
    if (c.kind != 7 || (op != 1 && op != 2)) fail("unsupported query operation");
    auto &xs = std::get<Graph>(c.data);
    auto from = xs.find(key);
    if (from == xs.end()) return 0;
    if (op == 2) return static_cast<int64_t>(from->second.size());
    return from->second.count(value(c.keyType, b, bt));
  });
}

extern "C" void thesis_format_text(void *sink, const char *text) noexcept {
  if (!text) fail("null text formatting value");
  thesis_format_quoted_bytes(sink, text, textHeader(text)->size);
}
extern "C" void thesis_format_collection(void *sink, void *handle) noexcept {
  boundary([&] {
    const auto &c = get(handle);
    if (c.kind != 0 && c.kind != 1) fail("collection has no structural display");
    thesis_format_raw(sink, c.kind == 0 ? "Map{" : "Set{");
    bool first = true;
    auto separator = [&] {
      if (!first) thesis_format_raw(sink, ", ");
      first = false;
    };
    auto scalar = [&](const Value &item, int64_t tag) {
      if (tag == 2) {
        const auto &text = std::get<std::string>(item);
        thesis_format_quoted_bytes(sink, text.data(), static_cast<int64_t>(text.size()));
      } else if (tag == 1) thesis_format_raw(sink, std::get<int64_t>(item) ? "true" : "false");
      else thesis_format_int(sink, std::get<int64_t>(item));
    };
    if (c.values) {
      const auto &values = *c.values;
      if (!values.keyType->print || (c.kind == 0 && !values.valueType->print))
        fail("collection field has no structural display");
      for (const auto &entry : values.entries) {
        separator();
        values.keyType->print(entry.key.bytes, sink);
        if (c.kind == 0) {
          thesis_format_raw(sink, ": ");
          values.valueType->print(entry.value.bytes, sink);
        }
      }
    } else if (c.kind == 0) {
      for (const auto &entry : std::get<Map>(c.data)) {
        separator();
        scalar(entry.first, c.keyType);
        thesis_format_raw(sink, ": ");
        scalar(entry.second, c.valueType);
      }
    } else {
      for (const auto &entry : std::get<Set>(c.data)) {
        separator();
        scalar(entry, c.valueType);
      }
    }
    thesis_format_raw(sink, "}");
  });
}
