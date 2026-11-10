#include "thesis/codes.h"

#include <string>

namespace thesis {

namespace {

struct Row {
  DiagCode code;
  const char *id;
  const char *title;
  const char *explain;
};

/// 一张表同时供 ID / 标题 / 说明三个查询，所以三者不可能对不上。
const Row kTable[] = {
#define THESIS_DIAG_CODE_ROW(name_, id_, title_, text_) {DiagCode::name_, id_, title_, text_},
    THESIS_DIAG_CODES(THESIS_DIAG_CODE_ROW)
#undef THESIS_DIAG_CODE_ROW
};

constexpr std::size_t kRows = sizeof(kTable) / sizeof(kTable[0]);

}  // namespace

// 渲染时引用 `intent` 的码。加一条之前先问：这条诊断是不是在说
// 「你没实现自己写下的意图」？如果不是，那 intent 就是一坨噪音。
//
// 现在是两条样板（design-rulings.md §5 选的就是这两条）：
//   T0431 match 漏变体 —— intent 里点到了某个变体，match 却没写。
//   T0450 intent 与 match 矛盾 —— 只有在存在 intent 时才可能触发。
// 其余诊断（类型不匹配、未定义名字……）问题在代码，不在规格，所以不引用。
bool codeQuotesIntent(DiagCode code) {
  switch (code) {
    case DiagCode::MatchNotExhaustive:
    case DiagCode::IntentContradiction:
      return true;
    default:
      return false;
  }
}

const char *codeId(DiagCode code) {
  for (const Row &r : kTable) {
    if (r.code == code) return r.id;
  }
  return nullptr;
}

const char *codeTitle(DiagCode code) {
  for (const Row &r : kTable) {
    if (r.code == code) return r.title;
  }
  return nullptr;
}

const char *codeExplain(DiagCode code) {
  for (const Row &r : kTable) {
    if (r.code == code) return r.explain;
  }
  return nullptr;
}

DiagCode codeFromId(const std::string &id) {
  for (const Row &r : kTable) {
    if (id == r.id) return r.code;
  }
  return DiagCode::None;
}

std::size_t diagCodeCount() { return kRows; }

DiagCode diagCodeAt(std::size_t i) { return i < kRows ? kTable[i].code : DiagCode::None; }

}  // namespace thesis
