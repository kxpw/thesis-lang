#include "runtime_test_types.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace runtime_test {
namespace {
thread_local uint64_t visits = 0, depth = 0, maxDepth = 0;
thread_local uint64_t envVisitCount = 0, envVisitDepth = 0, envVisitMax = 0;
thread_local uint64_t listVisitCount = 0, listVisitDepth = 0, listVisitMax = 0;

uint64_t listSize(const void *payload, uint64_t stride) {
  const auto &list = *static_cast<const ThesisListPayload *>(payload);
  if (list.count < 0 || list.capacity < list.count ||
      static_cast<uint64_t>(list.capacity) > (std::numeric_limits<uint64_t>::max() - 16) / stride)
    std::abort();
  return 16 + static_cast<uint64_t>(list.capacity) * stride;
}
uint64_t intListSize(const void *p) { return listSize(p, sizeof(int64_t)); }
uint64_t pointerListSize(const void *p) { return listSize(p, sizeof(void *)); }
uint64_t optionListSize(const void *p) { return listSize(p, sizeof(OptionText)); }
void pointerListVisit(const void *payload, ThesisVisitFn visitor, void *context) {
  const auto &list = *static_cast<const ThesisListPayload *>(payload);
  ++listVisitCount;
  listVisitMax = std::max(listVisitMax, ++listVisitDepth);
  for (int64_t i = 0; i < list.count; ++i) visitor(data<void *>(payload)[i], context);
  --listVisitDepth;
}
void optionListVisit(const void *payload, ThesisVisitFn visitor, void *context) {
  const auto &list = *static_cast<const ThesisListPayload *>(payload);
  for (int64_t i = 0; i < list.count; ++i) optionVisit(&data<OptionText>(payload)[i], visitor, context);
}
void nodeVisit(const void *payload, ThesisVisitFn visitor, void *context) {
  ++visits;
  maxDepth = std::max(maxDepth, ++depth);
  visitor(static_cast<const Node *>(payload)->next, context);
  thesis_drain();  // A reentrant drain must be a no-op while the core is visiting.
  --depth;
}
void pairVisit(const void *payload, ThesisVisitFn visitor, void *context) {
  const auto &pair = *static_cast<const Pair *>(payload);
  visitor(pair.first, context);
  visitor(pair.second, context);
}
void envVisit(const void *payload, ThesisVisitFn visitor, void *context) {
  const auto &env = *static_cast<const Env *>(payload);
  ++envVisitCount;
  envVisitMax = std::max(envVisitMax, ++envVisitDepth);
  visitor(env.text, context);
  visitor(env.list, context);
  thesis_drain();  // reentrant drain stays a no-op while the core visits
  --envVisitDepth;
}
uint64_t variableSize(const void *payload) { return static_cast<const Variable *>(payload)->bytes; }
void variableDrop(void *payload) { static_cast<Variable *>(payload)->bytes = 1; }

const ThesisHeapTypeInfo listInt{0, intListSize, nullptr, nullptr};
const ThesisHeapTypeInfo listPointer{0, pointerListSize, pointerListVisit, nullptr};
const ThesisHeapTypeInfo listOption{0, optionListSize, optionListVisit, nullptr};
const ThesisHeapTypeInfo node{sizeof(Node), nullptr, nodeVisit, nullptr};
const ThesisHeapTypeInfo pair{sizeof(Pair), nullptr, pairVisit, nullptr};
const ThesisHeapTypeInfo env{sizeof(Env), nullptr, envVisit, nullptr};
const ThesisHeapTypeInfo variable{0, variableSize, nullptr, variableDrop};
const ThesisHeapTypeInfo *const table[]{&listInt, &listPointer, &listOption, &node, &pair, &env, &variable};
}
void resetNodeVisits() { visits = depth = maxDepth = 0; }
uint64_t nodeVisits() { return visits; }
uint64_t nodeMaxDepth() { return maxDepth; }
void resetReleaseVisits() {
  envVisitCount = envVisitDepth = envVisitMax = 0;
  listVisitCount = listVisitDepth = listVisitMax = 0;
}
uint64_t envVisits() { return envVisitCount; }
uint64_t envMaxDepth() { return envVisitMax; }
uint64_t listVisits() { return listVisitCount; }
uint64_t listMaxDepth() { return listVisitMax; }
}  // namespace runtime_test

// This provider is linked only into native runtime tests, never the AOT archive
// or compiler/JIT host. Every descriptor and the dispatch array is immutable.
extern "C" const ThesisHeapTypeInfo *thesis_type_info(uint32_t id) noexcept {
  if (id < THESIS_FIRST_DYNAMIC_HEAP) return thesis_builtin_type_info(id);
  constexpr size_t count = sizeof(runtime_test::table) / sizeof(runtime_test::table[0]);
  if (id - THESIS_FIRST_DYNAMIC_HEAP >= count) return nullptr;
  return runtime_test::table[id - THESIS_FIRST_DYNAMIC_HEAP];
}
