#include <algorithm>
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
struct Collection {
  int64_t kind, keyType, valueType;
  Storage data;
};
std::map<void *, std::unique_ptr<Collection>> registry;
struct Free { void operator()(void *p) const { std::free(p); } };
std::vector<std::unique_ptr<void, Free>> listAllocations;
// ponytail: retain handles and list buffers until process exit;
// reclaim them with reference counting, not a GC — see docs/../../memory-design.md §3.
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
// memory-design.md §3.6 step 1: unregister before destroying, so double release and
// use-after-release hit get()'s "invalid collection handle" instead of freed memory.
// ponytail: a later allocation may reuse the address and revive a stale handle; add a
// generation counter to the handle if the emitter ever releases while copies remain.
extern "C" void thesis_collection_release(void *handle) noexcept {
  boundary([&] {
    auto it = registry.find(handle);
    if (it == registry.end()) fail("invalid collection handle");
    auto owned = std::move(it->second);
    registry.erase(it);
  });
}
extern "C" void *thesis_list_allocate(int64_t count, int64_t elementSize) noexcept {
  return boundary([&]() -> void * {
    if (count < 0 || elementSize <= 0 || static_cast<uint64_t>(count) >
        std::numeric_limits<size_t>::max() / static_cast<uint64_t>(elementSize)) fail("invalid list allocation size");
    if (count == 0) return nullptr;
    std::unique_ptr<void, Free> buffer(std::malloc(static_cast<size_t>(count) * elementSize));
    if (!buffer) fail("out of memory");
    void *result = buffer.get();
    listAllocations.push_back(std::move(buffer));
    return result;
  });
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
