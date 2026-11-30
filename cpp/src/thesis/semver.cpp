#include "semver.h"

#include <cctype>
#include <cstdlib>

namespace thesis {
namespace {

bool digits(const std::string &s, size_t &at, int &out) {
  const size_t begin = at;
  long long value = 0;
  while (at < s.size() && std::isdigit(static_cast<unsigned char>(s[at]))) {
    if (value > 1000000) return false;  // 防止一段超长数字把 int 撑爆
    value = value * 10 + (s[at] - '0');
    ++at;
  }
  if (at == begin) return false;
  out = static_cast<int>(value);
  return true;
}

std::string lower(std::string s) {
  for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

}  // namespace

bool parseSemVer(const std::string &text, SemVer &out) {
  size_t at = 0;
  if (at < text.size() && (text[at] == 'v' || text[at] == 'V')) ++at;
  SemVer value;
  if (!digits(text, at, value.major)) return false;
  if (at >= text.size() || text[at] != '.') return false;
  ++at;
  if (!digits(text, at, value.minor)) return false;
  if (at >= text.size() || text[at] != '.') return false;
  ++at;
  if (!digits(text, at, value.patch)) return false;
  if (at < text.size()) {
    if (text[at] != '-') return false;
    value.pre = text.substr(at + 1);
    if (value.pre.empty()) return false;
    for (const char c : value.pre) {
      const bool ok = std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-';
      if (!ok) return false;
    }
  }
  out = value;
  return true;
}

int compareSemVer(const SemVer &a, const SemVer &b) {
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
  // 稳定版高于同号的预发布版（SemVer §11）。
  if (a.pre.empty() != b.pre.empty()) return a.pre.empty() ? 1 : -1;
  if (a.pre == b.pre) return 0;
  return a.pre < b.pre ? -1 : 1;  // 只在两者都非空时用到；够用即可
}

namespace {

struct Term {
  enum Kind { Any, Caret, Tilde, Exact, Greater, GreaterEqual, Less, LessEqual } kind = Any;
  SemVer version;
};

/// 区间里的版本允许省略低位：`^1`、`^1.2` 都合法，缺的位补 0。
/// （版本号本身仍然要求三段 —— 那是 tag 上的形状，见 `parseSemVer`。）
bool parseRangeVersion(const std::string &text, SemVer &out) {
  int parts[3] = {0, 0, 0};
  int count = 0;
  size_t at = text.rfind('-');
  const std::string core = at == std::string::npos ? text : text.substr(0, at);
  const std::string pre = at == std::string::npos ? std::string() : text.substr(at + 1);
  size_t index = 0;
  while (index < core.size() && count < 3) {
    const int before = parts[count];
    (void)before;
    if (!digits(core, index, parts[count])) return false;
    ++count;
    if (index < core.size()) {
      if (core[index] != '.') return false;
      ++index;
    }
  }
  if (count == 0 || index != core.size()) return false;
  out = SemVer{parts[0], parts[1], parts[2], pre};
  return true;
}

bool parseTerm(const std::string &token, Term &term, std::string &error) {
  if (token == "*") { term.kind = Term::Any; return true; }
  const std::pair<const char *, Term::Kind> prefixed[] = {
      {">=", Term::GreaterEqual}, {"<=", Term::LessEqual}, {">", Term::Greater},
      {"<", Term::Less},          {"^", Term::Caret},      {"~", Term::Tilde},
      {"=", Term::Exact}};
  size_t offset = 0;
  for (const auto &entry : prefixed) {
    const std::string prefix(entry.first);
    if (token.rfind(prefix, 0) == 0) {
      term.kind = entry.second;
      offset = prefix.size();
      break;
    }
  }
  if (term.kind == Term::Any) term.kind = Term::Exact;
  if (!parseRangeVersion(token.substr(offset), term.version)) {
    error = "看不懂的版本比较项: " + token;
    return false;
  }
  return true;
}

SemVer bump(SemVer version, int level) {
  if (level == 0) { ++version.major; version.minor = 0; version.patch = 0; }
  else if (level == 1) { ++version.minor; version.patch = 0; }
  else ++version.patch;
  version.pre.clear();
  return version;
}

bool satisfiesTerm(const SemVer &version, const Term &term) {
  const int order = compareSemVer(version, term.version);
  switch (term.kind) {
    case Term::Any: return true;
    case Term::Exact: return order == 0;
    case Term::Greater: return order > 0;
    case Term::GreaterEqual: return order >= 0;
    case Term::Less: return order < 0;
    case Term::LessEqual: return order <= 0;
    case Term::Caret: {
      if (order < 0) return false;
      // `^1.2.3` → <2.0.0；`^0.3.1` → <0.4.0；`^0.0.2` → <0.0.3。
      const int level = term.version.major != 0 ? 0 : term.version.minor != 0 ? 1 : 2;
      return compareSemVer(version, bump(term.version, level)) < 0;
    }
    case Term::Tilde:
      return order >= 0 && compareSemVer(version, bump(term.version, 1)) < 0;
  }
  return false;
}

}  // namespace

bool validVersionRange(const std::string &range, std::string &error) {
  if (range.empty()) { error = "版本区间是空的"; return false; }
  size_t at = 0;
  bool any = false;
  while (at < range.size()) {
    while (at < range.size() && std::isspace(static_cast<unsigned char>(range[at]))) ++at;
    if (at >= range.size()) break;
    const size_t begin = at;
    while (at < range.size() && !std::isspace(static_cast<unsigned char>(range[at]))) ++at;
    Term term;
    if (!parseTerm(range.substr(begin, at - begin), term, error)) return false;
    if (term.version.pre.empty() && term.kind != Term::Any) {
      // parseSemVer 成功即是稳定号；预发布在区间里明确不支持（见头文件）。
    }
    any = true;
  }
  if (!any) { error = "版本区间里没有比较项"; return false; }
  if (range.find('-') != std::string::npos) {
    // 只拒绝「看起来是预发布」的写法：`1.2.3-beta` 作为区间项。
    SemVer probe;
    if (parseSemVer(range, probe) && !probe.pre.empty()) {
      error = "不支持预发布版本的区间: " + range;
      return false;
    }
  }
  return true;
}

bool versionSatisfies(const SemVer &version, const std::string &range) {
  if (!version.pre.empty()) return false;  // 预发布一律不参与匹配
  size_t at = 0;
  while (at < range.size()) {
    while (at < range.size() && std::isspace(static_cast<unsigned char>(range[at]))) ++at;
    if (at >= range.size()) break;
    const size_t begin = at;
    while (at < range.size() && !std::isspace(static_cast<unsigned char>(range[at]))) ++at;
    Term term;
    std::string ignored;
    if (!parseTerm(range.substr(begin, at - begin), term, ignored)) return false;
    if (!satisfiesTerm(version, term)) return false;
  }
  return true;
}

const SemVer *highestSatisfying(const std::vector<SemVer> &candidates,
                                const std::string &range) {
  const SemVer *best = nullptr;
  for (const SemVer &candidate : candidates) {
    if (!versionSatisfies(candidate, range)) continue;
    if (best == nullptr || compareSemVer(candidate, *best) > 0) best = &candidate;
  }
  return best;
}

}  // namespace thesis
