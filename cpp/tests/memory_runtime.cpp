#ifdef NDEBUG
#undef NDEBUG
#endif
#include "runtime_test_types.h"
#include "../runtime/collections.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace runtime_test {
namespace {
// 进程当前常驻内存。负数表示这个平台没有采样器（与 THESIS_MEMORY_PROFILE 的
// rss_bytes 同一个约定），调用方据此跳过 RSS 断言而不是伪造 0。
int64_t currentRss() {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS counters{};
  if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) return -1;
  return static_cast<int64_t>(counters.WorkingSetSize);
#elif defined(__linux__)
  std::FILE *file = std::fopen("/proc/self/statm", "rb");
  if (!file) return -1;
  unsigned long long virtualPages = 0, residentPages = 0;
  const int read = std::fscanf(file, "%llu %llu", &virtualPages, &residentPages);
  std::fclose(file);
  const long page = sysconf(_SC_PAGESIZE);
  if (read != 2 || page <= 0) return -1;
  return static_cast<int64_t>(residentPages * static_cast<unsigned long long>(page));
#else
  return -1;
#endif
}
}

bool memoryDeathMode(const char *mode) {
  if (std::strcmp(mode, "profile-only") == 0) {
    for (int i = 0; i < 10000; ++i) thesis_release(thesis_text_from_utf8("x", 1));
    assert(thesis_live_objects() == 0 && thesis_live_bytes() == 0);
    return true;
  }
  // 6.1 起 refs 为负数表示「共享」，不再是致命错误；只有真正非法的入参才该死。
  if (std::strcmp(mode, "invalid-heap") == 0) { thesis_alloc(0, 8); return true; }
  if (std::strcmp(mode, "invalid-size") == 0) { thesis_alloc(NODE, sizeof(Node) + 1); return true; }
  return false;
}

void testMemoryRuntime(const char *executable) {
  const auto baseline = thesis_live_objects();
  const auto bytes = thesis_live_bytes();
  assert(!thesis_retain(nullptr));
  thesis_release(nullptr);
  assert(!thesis_is_unique(nullptr));
  {
    struct Literal { ThesisHeader head; int64_t length; char data[3]; } literal{{0, THESIS_HEAP_TEXT}, 2, {'h', 'i', '\0'}};
    static_assert(offsetof(Literal, length) == 8, "canonical Text payload offset");
    void *p = &literal.length;
    assert(sizeof(ThesisHeader) == 8 && header(p).type_index == THESIS_HEAP_TEXT);
    assert(thesis_text_data(p) == literal.data && thesis_text_byte_length(p) == 2);
    assert(thesis_retain(p) == p && !thesis_is_unique(p));
    thesis_release(p); thesis_release(p);
    assert(literal.head.refs == 0);
    literal.head.refs = std::numeric_limits<int32_t>::max();  // test fixture initialization
    assert(thesis_retain(p) == p && literal.head.refs == 0);
    thesis_release(p);
    assert(literal.head.refs == 0);
  }
  {
    Owner text(thesis_text_from_utf8("abcd", 4));
    assert(thesis_live_objects() == baseline + 1 && thesis_live_bytes() == bytes + 8 + 4 + 9);
    assert(header(text).refs == 1 && thesis_is_unique(text));
    thesis_retain(text);
    assert(header(text).refs == 2 && !thesis_is_unique(text));
    thesis_release(text);
    assert(header(text).refs == 1);
  }
  {
    void *empty = thesis_list_alloc(LIST_INT, 0, sizeof(int64_t));
    assert(empty && empty == thesis_empty_list());
    assert(header(empty).refs == 0 && header(empty).type_index == THESIS_HEAP_EMPTY_LIST);
    assert(static_cast<ThesisListPayload *>(empty)->count == 0);
    thesis_retain(empty); thesis_release(empty);
    // 永久对象：加减都是 no-op，计数仍是 0，活对象统计不变。
    assert(header(empty).refs == 0);
    assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
  }
  {
    Owner list(thesis_list_alloc(LIST_POINTER, 3, sizeof(void *)));
    auto *prefix = static_cast<ThesisListPayload *>(list.get());
    assert(prefix->count == 0 && prefix->capacity == 3);
    assert(thesis_live_bytes() == bytes + 8 + 16 + 3 * sizeof(void *));
    data<void *>(list)[0] = thesis_text_from_utf8("first", 5);
    prefix->count = 1;
    data<void *>(list)[1] = reinterpret_cast<void *>(uintptr_t{1});
    data<void *>(list)[2] = reinterpret_cast<void *>(uintptr_t{2});
    // Only initialized_count, not capacity, may be traversed.
  }
  assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
  {
    Owner list(thesis_list_alloc(LIST_OPTION_TEXT, 2, sizeof(OptionText)));
    data<OptionText>(list)[0] = {1, thesis_text_from_utf8("active", 6)};
    data<OptionText>(list)[1] = {0, reinterpret_cast<void *>(uintptr_t{1})};
    static_cast<ThesisListPayload *>(list.get())->count = 2;
  }
  {
    void *child = thesis_text_from_utf8("shared", 6);
    thesis_retain(child);  // second owned edge in Pair
    thesis_retain(child);  // an independent external owner survives Pair destruction
    Owner pair(thesis_alloc(PAIR, sizeof(Pair)));
    *static_cast<Pair *>(pair.get()) = {child, child};
    assert(header(child).refs == 3);
    thesis_release(pair.take());
    assert(header(child).refs == 1);
    thesis_release(child);
  }
  {
    auto *p = static_cast<Variable *>(thesis_alloc(VARIABLE, 40));
    p->bytes = 40;
    assert(thesis_live_bytes() == bytes + 48);
    thesis_release(p);  // drop changes p->bytes; accounting must have saved the original size
    assert(thesis_live_bytes() == bytes);
  }
  resetNodeVisits();
  void *head = nullptr;
  for (int i = 0; i < 100000; ++i) {
    auto *node = static_cast<Node *>(thesis_alloc(NODE, sizeof(Node)));
    node->next = head;  // move the previous owned root into the new node
    head = node;
  }
  assert(thesis_live_objects() == baseline + 100000);
  thesis_release(head);
  thesis_drain();
  assert(nodeVisits() == 100000 && nodeMaxDepth() == 1);
  assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
  // 大集合：十万个独立拥有的 Text 元素。列表的 visit 只跑一次，元素全部入队，
  // 所以访问深度恒为 1 —— 这是「释放队列是迭代的」在宽对象上的证据。
  resetReleaseVisits();
  {
    Owner list(thesis_list_alloc(LIST_POINTER, 100000, sizeof(void *)));
    auto *items = static_cast<ThesisListPayload *>(list.get());
    for (int i = 0; i < 100000; ++i) {
      data<void *>(list)[i] = thesis_text_from_utf8("item", 4);
      items->count = i + 1;
    }
    assert(thesis_live_objects() == baseline + 100001);
    thesis_release(list.take());
    thesis_drain();
    assert(listVisits() == 1 && listMaxDepth() == 1);
    assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
  }
  // 闭包链：每层环境捕获上一层的闭包环境。环境访问深度恒为 1 表示释放没有递归。
  resetReleaseVisits();
  {
    void *environment = nullptr;
    for (int i = 0; i < 100000; ++i) {
      auto *next = static_cast<Env *>(thesis_alloc(ENV, sizeof(Env)));
      next->text = environment;  // the previous closure environment is an owned edge
      next->list = nullptr;
      environment = next;
    }
    assert(thesis_live_objects() == baseline + 100000);
    thesis_release(environment);
    thesis_drain();
    assert(envVisits() == 100000 && envMaxDepth() == 1);
    assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
  }
  // 反复构造并丢弃十万节点链：第一次循环之后 RSS 不再随轮次增长。
  // 分配器保留空闲页是允许的（释放时机不可观察），所以门限是「不再增长」
  // 而不是「回到分配前的值」。
  const int64_t rssWarm = [&] {
    void *head = nullptr;
    for (int i = 0; i < 100000; ++i) {
      auto *node = static_cast<Node *>(thesis_alloc(NODE, sizeof(Node)));
      node->next = head;
      head = node;
    }
    thesis_release(head);
    thesis_drain();
    assert(thesis_live_objects() == baseline);
    return currentRss();
  }();
  int64_t rssMax = rssWarm;
  for (int round = 0; round < 16; ++round) {
    void *head = nullptr;
    for (int i = 0; i < 100000; ++i) {
      auto *node = static_cast<Node *>(thesis_alloc(NODE, sizeof(Node)));
      node->next = head;
      head = node;
    }
    thesis_release(head);
    thesis_drain();
    assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes);
    rssMax = std::max(rssMax, currentRss());
  }
  if (rssWarm > 0) {
    // 16 MiB 或 10%（取大者）：覆盖 Windows 工作集在采样间隙里的抖动，
    // 同时仍能抓住「每轮泄漏一个 100000 节点链」这种量级的增长。
    const int64_t allowance = std::max<int64_t>(16 * 1024 * 1024, rssWarm / 10);
    std::printf("release-scale: 17 x 100000 nodes, RSS warm=%lld max=%lld allowance=%lld\n",
                static_cast<long long>(rssWarm), static_cast<long long>(rssMax),
                static_cast<long long>(allowance));
    assert(rssMax <= rssWarm + allowance);
  } else {
    std::printf("release-scale: no RSS sampler on this platform; live-object baseline still checked\n");
  }
  for (const char *mode : {"negative-retain", "negative-release", "negative-unique", "invalid-heap", "invalid-size"}) {
  // ---- 6.1 三态计数：共享标记、原子加减、账目迁移、写时复制 ----
  const auto sharedBaseline = thesis_shared_live_objects();
  assert(sharedBaseline == 0 && thesis_shared_live_bytes() == 0);
  thesis_reset_atomic_refcount_ops();
  {
    Owner list(thesis_list_alloc(LIST_INT, 4, sizeof(int64_t)));
    auto *prefix = static_cast<ThesisListPayload *>(list.get());
    data<int64_t>(list)[0] = 7;
    prefix->count = 1;
    assert(thesis_is_unique(list.get()) && header(list).refs == 1);
    thesis_share(list.get());
    thesis_share(list.get());  // 幂等：再标一次什么都不做
    assert(header(list).refs == -1 && !thesis_is_unique(list.get()));
    // 标记用普通写入，不是计数操作：单线程程序零原子计数。
    assert(thesis_atomic_refcount_ops() == 0);
    // 账目从线程本地挪到进程级，总数不变。
    assert(thesis_live_objects() == baseline + 1 && thesis_shared_live_objects() == 1);
    thesis_retain(list.get());
    assert(header(list).refs == -2 && thesis_atomic_refcount_ops() == 1);
    thesis_release(list.get());
    assert(header(list).refs == -1 && thesis_atomic_refcount_ops() == 2);
    // 写时复制：共享的缓冲区上追加必须拷贝，原值不动。
    void *original = list.get();
    int64_t appended = 9;
    void *grown = thesis_list_append_take(thesis_retain(original), LIST_INT, sizeof(int64_t), &appended);
    assert(grown != original);
    assert(header(original).refs == -1);
    assert(static_cast<ThesisListPayload *>(original)->count == 1 &&
           data<int64_t>(original)[0] == 7);
    assert(header(grown).refs == 1 && data<int64_t>(grown)[0] == 7 &&
           data<int64_t>(grown)[1] == 9);
    thesis_release(grown);
    assert(thesis_shared_live_objects() == 1);
  }
  assert(header(thesis_empty_list()).refs == 0);
  thesis_share(thesis_empty_list());  // 永久对象：标记是空操作
  assert(header(thesis_empty_list()).refs == 0);
  assert(thesis_live_objects() == baseline && thesis_shared_live_objects() == 0 &&
         thesis_shared_live_bytes() == 0);
  {
    // 标记沿类型表 visit 走到子对象：列表和它的两个 Text 都变成共享。
    thesis_reset_atomic_refcount_ops();
    Owner list(thesis_list_alloc(LIST_POINTER, 2, sizeof(void *)));
    auto *prefix = static_cast<ThesisListPayload *>(list.get());
    void *first = thesis_text_from_utf8("a", 1);
    void *second = thesis_text_from_utf8("bb", 2);
    data<void *>(list)[0] = first;
    data<void *>(list)[1] = second;
    prefix->count = 2;
    thesis_share(list.get());
    assert(header(list).refs < 0 && header(first).refs < 0 && header(second).refs < 0);
    assert(thesis_shared_live_objects() == 3 && thesis_atomic_refcount_ops() == 0);
    assert(thesis_live_objects() == baseline + 3);
  }
  // 共享对象在别的线程上归零也要把账还回进程级基线（单线程下等价）。
  assert(thesis_live_objects() == baseline && thesis_live_bytes() == bytes &&
         thesis_shared_live_objects() == 0 && thesis_shared_live_bytes() == 0);
  // 6.1 起 refs 为负数表示「共享」，不再是死亡模式。
  for (const char *mode : {"invalid-heap", "invalid-size"}) {
    std::string command = std::string("\"") + executable + "\" " + mode;
#ifdef _WIN32
    command += " >nul 2>nul";
#else
    command += " >/dev/null 2>/dev/null";
#endif
    assert(std::system(command.c_str()) != 0);
  }
}

}  // namespace runtime_test
