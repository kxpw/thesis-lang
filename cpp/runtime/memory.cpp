#include "memory.h"
#include "trap.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

extern const ThesisHeapTypeInfo thesis_text_heap_type;
extern const ThesisHeapTypeInfo thesis_textbuf_heap_type;
extern const ThesisHeapTypeInfo thesis_bytes_heap_type;
extern const ThesisHeapTypeInfo thesis_collection_heap_type;
extern const ThesisHeapTypeInfo thesis_bigint_heap_type;
extern const ThesisHeapTypeInfo thesis_floatarray_heap_type;

namespace {
[[noreturn]] void fail(const char *message) noexcept {
  const bool exhausted = message != nullptr && std::strcmp(message, "out of memory") == 0;
  thesis_trap(exhausted ? "内存耗尽" : "运行时内部错误", nullptr, 0, nullptr);
}

struct MemoryState {
  int64_t live_objects = 0;
  uint64_t live_bytes = 0;
  uint64_t total_allocations = 0;
  bool draining = false;
  std::vector<void *> queue;
  bool profile_checked = false;
  bool profiling = false;
  std::ofstream profile;
};
thread_local MemoryState state;

ThesisHeader *header(void *payload) noexcept {
  return reinterpret_cast<ThesisHeader *>(static_cast<char *>(payload) - sizeof(ThesisHeader));
}
const ThesisHeader *header(const void *payload) noexcept {
  return reinterpret_cast<const ThesisHeader *>(static_cast<const char *>(payload) - sizeof(ThesisHeader));
}

const ThesisHeapTypeInfo &type(uint32_t id) noexcept {
  const auto *info = thesis_type_info(id);
  if (!info || (!info->fixed_size && !info->size) || (info->fixed_size && info->size))
    fail("invalid heap type descriptor");
  return *info;
}

int64_t rssBytes() noexcept {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS counters{};
  if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) return -1;
  const auto bytes = static_cast<uint64_t>(counters.WorkingSetSize);
  return bytes <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ?
      static_cast<int64_t>(bytes) : -1;
#elif defined(__linux__)
  try {
    std::ifstream input("/proc/self/statm");
    uint64_t virtualPages = 0, residentPages = 0;
    const long page = sysconf(_SC_PAGESIZE);
    if (!(input >> virtualPages >> residentPages) || page <= 0 ||
        residentPages > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) / static_cast<uint64_t>(page))
      return -1;
    return static_cast<int64_t>(residentPages * static_cast<uint64_t>(page));
  } catch (...) { return -1; }
#else
  // A negative CSV value explicitly means current RSS is unsupported, not zero RSS.
  return -1;
#endif
}

void initializeProfile() noexcept {
  if (state.profile_checked) return;
  state.profile_checked = true;
#ifdef _WIN32
  const wchar_t *path = _wgetenv(L"THESIS_MEMORY_PROFILE");
#else
  const char *path = std::getenv("THESIS_MEMORY_PROFILE");
#endif
  if (!path || !*path) return;
  try {
#ifdef _WIN32
    state.profile.open(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
#else
    state.profile.open(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
#endif
    if (!state.profile) fail("cannot open THESIS_MEMORY_PROFILE UTF-8 path");
    state.profile << "total_allocations,live_objects,live_bytes,rss_bytes\n";
    state.profile.flush();
    if (!state.profile) fail("cannot write memory profile header");
    state.profiling = true;
  } catch (...) { fail("cannot initialize memory profile"); }
}

void sampleProfile() noexcept {
  if (!state.profiling || state.total_allocations % 10000 != 0) return;
  try {
    state.profile << state.total_allocations << ',' << state.live_objects << ','
                  << state.live_bytes << ',' << rssBytes() << '\n';
    state.profile.flush();
    if (!state.profile) fail("cannot write memory profile sample");
  } catch (...) { fail("cannot sample memory profile"); }
}

void releaseChild(void *child, void *) { thesis_release(child); }
const ThesisHeapTypeInfo emptyListType{sizeof(ThesisListPayload), nullptr, nullptr, nullptr};
struct EmptyList {
  ThesisHeader header;
  ThesisListPayload payload;
};
static_assert(offsetof(EmptyList, payload) == sizeof(ThesisHeader), "empty List header offset");
const EmptyList emptyList{{0, THESIS_HEAP_EMPTY_LIST}, {0, 0}};
}

extern "C" const ThesisHeapTypeInfo *thesis_builtin_type_info(uint32_t id) noexcept {
  switch (id) {
    case THESIS_HEAP_TEXT: return &thesis_text_heap_type;
    case THESIS_HEAP_TEXTBUF: return &thesis_textbuf_heap_type;
    case THESIS_HEAP_BYTES: return &thesis_bytes_heap_type;
    case THESIS_HEAP_COLLECTION: return &thesis_collection_heap_type;
    case THESIS_HEAP_EMPTY_LIST: return &emptyListType;
    // ROADMAP 7.4（specs/numeric-design.md §3.3 / §4.2）。不在这里登记的话，
    // `thesis_alloc` 一进来 `type(heap_type)` 就 fail —— 1.4 的内建堆类型表
    // 是每一种新类型的必经登记点。
    case THESIS_HEAP_BIGINT: return &thesis_bigint_heap_type;
    case THESIS_HEAP_FLOATARRAY: return &thesis_floatarray_heap_type;
    default: return nullptr;
  }
}

// 内存上限（THESIS_MEMORY_LIMIT，字节）：未设置＝不限制。
// 测试用它确定性地触发 OOM，生产也可以拿它给进程设预算。
uint64_t memoryLimit() noexcept {
  static const uint64_t limit = [] {
    const char *text = std::getenv("THESIS_MEMORY_LIMIT");
    if (text == nullptr) return uint64_t{0};
    return static_cast<uint64_t>(std::strtoull(text, nullptr, 10));
  }();
  return limit;
}

extern "C" void *thesis_alloc(uint32_t heap_type, uint64_t payload_bytes) noexcept {
  initializeProfile();
  if (heap_type == THESIS_HEAP_EMPTY_LIST) fail("permanent empty List cannot be allocated");
  const auto &info = type(heap_type);
  if (!payload_bytes || payload_bytes > std::numeric_limits<size_t>::max() - sizeof(ThesisHeader) ||
      (info.fixed_size && payload_bytes != info.fixed_size)) fail("invalid managed allocation size");
  const uint64_t bytes = payload_bytes + sizeof(ThesisHeader);
  if (state.live_objects == std::numeric_limits<int64_t>::max() ||
      state.live_bytes > std::numeric_limits<uint64_t>::max() - bytes ||
      state.total_allocations == std::numeric_limits<uint64_t>::max()) fail("memory statistics overflow");
  if (const uint64_t limit = memoryLimit(); limit != 0 && state.live_bytes + bytes > limit)
    thesis_trap("内存耗尽", nullptr, 0, nullptr);
  auto *storage = static_cast<ThesisHeader *>(std::malloc(static_cast<size_t>(bytes)));
  if (!storage) fail("out of memory");
  storage->refs = 1;
  storage->type_index = heap_type;
  ++state.live_objects;
  state.live_bytes += bytes;
  ++state.total_allocations;
  sampleProfile();
  return storage + 1;
}

extern "C" void *thesis_retain(void *payload) noexcept {
  if (!payload) return nullptr;
  auto *h = header(payload);
  if (h->refs < 0) fail("shared reference counts are not supported");
  if (h->refs == 0) return payload;
  if (h->refs == std::numeric_limits<int32_t>::max()) h->refs = 0;
  else ++h->refs;
  return payload;
}

extern "C" int64_t thesis_is_unique(const void *payload) noexcept {
  if (!payload) return 0;
  const auto *h = header(payload);
  if (h->refs < 0) fail("shared reference counts are not supported");
  return h->refs == 1;
}

extern "C" void thesis_release(void *payload) noexcept {
  if (!payload) return;
  auto *h = header(payload);
  if (h->refs < 0) fail("shared reference counts are not supported");
  if (h->refs == 0) return;
  if (--h->refs != 0) return;
  try { state.queue.push_back(payload); }
  catch (...) { fail("cannot grow release work queue"); }
  if (!state.draining) thesis_drain();
}

extern "C" void thesis_drain() noexcept {
  if (state.draining) return;
  state.draining = true;
  while (!state.queue.empty()) {
    void *payload = state.queue.back();
    state.queue.pop_back();
    auto *h = header(payload);
    const auto &info = type(h->type_index);
    const uint64_t payload_bytes = info.fixed_size ? info.fixed_size : info.size(payload);
    if (!payload_bytes || payload_bytes > std::numeric_limits<uint64_t>::max() - sizeof(ThesisHeader))
      fail("invalid payload size during release");
    const uint64_t bytes = payload_bytes + sizeof(ThesisHeader);
    if (info.visit) info.visit(payload, releaseChild, nullptr);
    if (info.drop) info.drop(payload);
    std::free(h);
    if (state.live_objects <= 0 || state.live_bytes < bytes) fail("unbalanced memory statistics");
    --state.live_objects;
    state.live_bytes -= bytes;
  }
  state.draining = false;
}

extern "C" int64_t thesis_live_objects() noexcept { return state.live_objects; }
extern "C" uint64_t thesis_live_bytes() noexcept { return state.live_bytes; }
// 从进程启动到现在已经分配过多少次（含释放）。测试用它把「每次拼接都要新分配
// 一份」这种 O(n²) 的行为钉死：摊销追加一轮循环只动常数次分配。
extern "C" uint64_t thesis_total_allocations() noexcept { return state.total_allocations; }

extern "C" void *thesis_empty_list() noexcept {
  return const_cast<ThesisListPayload *>(&emptyList.payload);
}

extern "C" void *thesis_list_alloc(uint32_t heap_type, int64_t capacity, int64_t stride) noexcept {
  if (capacity < 0 || stride <= 0) fail("invalid List capacity or element size");
  if (capacity == 0) return thesis_empty_list();
  if (heap_type < THESIS_FIRST_DYNAMIC_HEAP) fail("nonempty List requires a dynamic heap type");
  const auto count = static_cast<uint64_t>(capacity);
  const auto size = static_cast<uint64_t>(stride);
  if (count > (std::numeric_limits<uint64_t>::max() - sizeof(ThesisListPayload)) / size)
    fail("List allocation size overflow");
  auto *payload = static_cast<ThesisListPayload *>(thesis_alloc(heap_type, sizeof(ThesisListPayload) + count * size));
  payload->count = 0;
  payload->capacity = capacity;
  return payload;
}

