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
