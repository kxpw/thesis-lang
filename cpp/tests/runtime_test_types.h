#pragma once

#include "../runtime/memory.h"
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

namespace runtime_test {
constexpr uint32_t LIST_INT = 256;
constexpr uint32_t LIST_POINTER = 257;
constexpr uint32_t LIST_OPTION_TEXT = 258;
constexpr uint32_t NODE = 259;
constexpr uint32_t PAIR = 260;
constexpr uint32_t ENV = 261;
constexpr uint32_t VARIABLE = 262;

struct OptionText { uint8_t present; void *text; };
struct Node { void *next; };
struct Pair { void *first; void *second; };
struct Env { void *text; void *list; };
struct Closure { void *code; void *env; };
struct Variable { uint64_t bytes; };

class Owner {
 public:
  explicit Owner(void *value = nullptr) : value_(value) {}
  ~Owner() { thesis_release(value_); }
  Owner(const Owner &) = delete;
  Owner &operator=(const Owner &) = delete;
  Owner(Owner &&other) noexcept : value_(other.take()) {}
  Owner &operator=(Owner &&other) noexcept {
    if (this != &other) { thesis_release(value_); value_ = other.take(); }
    return *this;
  }
  void *get() const { return value_; }
  operator void *() const { return value_; }
  void *take() { return std::exchange(value_, nullptr); }
 private:
  void *value_;
};
class Text : public Owner {
 public:
  explicit Text(const char *raw) : Owner(thesis_text_from_utf8(raw, static_cast<int64_t>(std::strlen(raw)))) {}
  explicit Text(const std::string &raw) : Owner(thesis_text_from_utf8(raw.data(), static_cast<int64_t>(raw.size()))) {}
  explicit Text(void *owned) : Owner(owned) {}
  const char *data() const { return thesis_text_data(get()); }
};

inline const ThesisHeader &header(const void *payload) {
  return *reinterpret_cast<const ThesisHeader *>(static_cast<const char *>(payload) - 8);
}
template<class T> T *data(void *list) {
  return reinterpret_cast<T *>(static_cast<char *>(list) + sizeof(ThesisListPayload));
}
template<class T> const T *data(const void *list) {
  return reinterpret_cast<const T *>(static_cast<const char *>(list) + sizeof(ThesisListPayload));
}
inline void retainEdge(void *p, void *) { thesis_retain(p); }
inline void releaseEdge(void *p, void *) { thesis_release(p); }
inline void pointerVisit(const void *slot, ThesisVisitFn visitor, void *context) {
  visitor(*static_cast<void *const *>(slot), context);
}
inline void pointerRetain(void *slot) { pointerVisit(slot, retainEdge, nullptr); }
inline void pointerRelease(void *slot) { pointerVisit(slot, releaseEdge, nullptr); }
inline void optionVisit(const void *slot, ThesisVisitFn visitor, void *context) {
  const auto &value = *static_cast<const OptionText *>(slot);
  if (value.present) visitor(value.text, context);
}
inline void optionRetain(void *slot) { optionVisit(slot, retainEdge, nullptr); }
inline void optionRelease(void *slot) { optionVisit(slot, releaseEdge, nullptr); }
inline void closureVisit(const void *slot, ThesisVisitFn visitor, void *context) {
  visitor(static_cast<const Closure *>(slot)->env, context);
}
inline void closureRetain(void *slot) { closureVisit(slot, retainEdge, nullptr); }
inline void closureRelease(void *slot) { closureVisit(slot, releaseEdge, nullptr); }

void resetNodeVisits();
uint64_t nodeVisits();
uint64_t nodeMaxDepth();
// 释放队列的迭代性：列表与闭包环境各记访问次数与访问深度。
// 深度恒为 1 表示子对象是入队后由 drain 处理的，不是在 visit 里递归释放的。
void resetReleaseVisits();
uint64_t envVisits();
uint64_t envMaxDepth();
uint64_t listVisits();
uint64_t listMaxDepth();
void testMemoryRuntime(const char *executable);
bool memoryDeathMode(const char *mode);
}  // namespace runtime_test
