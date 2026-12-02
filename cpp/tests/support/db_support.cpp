// 内存表引擎的 C 侧（ROADMAP §9 的「数据库驱动」缺口，最小可用形状）。
//
// 为什么不是 SQLite：仓库没有 vendor 任何第三方 C 库，而把 SQLite 的
// amalgamation 拉进来是几 MB 的第三方代码 + 自己的构建矩阵。这里做的是**同一组
// 操作**（建表、插入、按列查、排序、计数），用来证明 thesis 侧能走通「C 侧分配
// 对象 → thesis 只持有不透明句柄 → 显式释放」这条路。接真 SQLite 时 thesis 侧那份
// `.ths` 的形状不变，只换 library / symbol。
//
// 句柄三条不变量（specs/foreign-handle-design.md §1）：
//   * 是 malloc/new 出来的 `void*`，thesis 侧不可解引用、不可比较、不可打印；
//   * 不是引用计数对象，作用域结束不会自动释放；
//   * 释放只有一个入口（`thesis_db_close` / `thesis_cursor_close`），显式传回。
//
// 返回 `const char*` 的函数（`cursor_next`）交出的是**引擎自己持有**的字符串：
// 运行时会把它复制成 `Text`（见 `emit_calls.cpp` 的返回值转换），所以调用方
// 既不需要、也不该释放它。这条规则让「查到的值」与「表的生命周期」解耦：
// 先关表再读结果不会悬空，因为值在取出的那一刻已经进了 thesis 的堆。

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <string>
#include <vector>

namespace {

/// 一列的类型。和 CSV 一样不推断：插入时按建表声明解释，解释不了就报错。
enum class Kind { Text, Integer, Real };

struct Cell {
  std::string text;        ///< 原文，Text 列直接用
  int64_t integer = 0;
  double real = 0.0;
};

struct Table {
  std::vector<std::string> names;   ///< 列名，同时也是列下标
  std::vector<Kind> kinds;
  std::vector<std::vector<Cell>> rows;
};

struct Database {
  std::map<std::string, Table> tables;
};

/// 游标：结果 + 读位置。位置放在游标里，不用全局可变状态。
struct Cursor {
  std::vector<std::string> values;
  size_t position = 0;
};

Database *dbOf(void *handle) { return static_cast<Database *>(handle); }

std::string_view view(const char *text) {
  return text == nullptr ? std::string_view{} : std::string_view{text};
}

/// 复制成 C 堆上的 NUL 结尾字符串。失败返回 nullptr。
const char *duplicate(const std::string &text) {
  auto *copy = static_cast<char *>(std::malloc(text.size() + 1));
  if (copy == nullptr) return nullptr;
  std::memcpy(copy, text.data(), text.size());
  copy[text.size()] = '\0';
  return copy;
}

/// 按逗号切成若干段。空串给一段空串（和 CSV 的「一列一个空字段」一致）。
std::vector<std::string_view> split(std::string_view text) {
  std::vector<std::string_view> parts;
  size_t at = 0;
  for (;;) {
    const size_t comma = text.find(',', at);
    if (comma == std::string_view::npos) {
      parts.push_back(text.substr(at));
      return parts;
    }
    parts.push_back(text.substr(at, comma - at));
    at = comma + 1;
  }
}

/// 列名 → 下标；找不到给 -1。
int64_t columnIndex(const Table &table, std::string_view name) {
  for (size_t i = 0; i < table.names.size(); ++i)
    if (table.names[i] == name) return static_cast<int64_t>(i);
  return -1;
}

/// 按声明的类型解释一个值。解析失败返回 false（调用方报错，不猜）。
bool coerce(Kind kind, std::string_view raw, Cell &out) {
  out.text.assign(raw.data(), raw.size());
  switch (kind) {
    case Kind::Text:
      return true;
    case Kind::Integer: {
      if (raw.empty()) return false;
      size_t i = 0;
      bool negative = false;
      if (raw[0] == '-' || raw[0] == '+') {
        negative = raw[0] == '-';
        i = 1;
        if (raw.size() == 1) return false;
      }
      int64_t value = 0;
      for (; i < raw.size(); ++i) {
        if (raw[i] < '0' || raw[i] > '9') return false;
        const int64_t digit = raw[i] - '0';
        if (value > (INT64_MAX - digit) / 10) return false;   // 溢出拒绝，不静默回绕
        value = value * 10 + digit;
      }
      out.integer = negative ? -value : value;
      return true;
    }
    case Kind::Real: {
      // 只接受 `strtod` 吃完整串：`"1.5x"` 是错误，不是 1.5。
      if (raw.empty()) return false;
      std::string buffer(raw);
      char *end = nullptr;
      const double value = std::strtod(buffer.c_str(), &end);
      if (end != buffer.c_str() + buffer.size()) return false;
      out.real = value;
      return true;
    }
  }
  return false;
}

/// 把单元格渲染成文本。整型与实数按固定格式（实数六位小数），Text 原样。
std::string render(Kind kind, const Cell &cell) {
  switch (kind) {
    case Kind::Integer:
      return std::to_string(cell.integer);
    case Kind::Real: {
      char buffer[64];
      std::snprintf(buffer, sizeof buffer, "%.6f", cell.real);
      return buffer;
    }
    case Kind::Text:
      return cell.text;
  }
  return {};
}

/// `<` 在某一列上的真值，按列类型比较（Text 按字节序）。
bool lessThan(Kind kind, const Cell &left, const Cell &right) {
  switch (kind) {
    case Kind::Integer:
      return left.integer < right.integer;
    case Kind::Real:
      return left.real < right.real;
    case Kind::Text:
      return left.text < right.text;
  }
  return false;
}

}  // namespace

extern "C" {

/// `db_open() -> ForeignHandle`：开一个空的数据库。失败是 nullptr。
void *thesis_db_open() { return new (std::nothrow) Database(); }

/// `db_close(h) -> Unit`：销毁整个数据库（表、行、单元格全部释放）。
void thesis_db_close(void *handle) { delete dbOf(handle); }

/// `db_create(h, name, columns, kinds) -> Int`：建表。
///
/// `columns` 是逗号分隔的列名，`kinds` 是同样长度的类型串（`t` 文本 / `i` 整数 /
/// `r` 实数）。返回 0 表示成功，非 0 是错误码：
///   1 = 空句柄/空名，2 = 表已存在，3 = 空列名，4 = 类型串长度不符，5 = 未知类型字母。
/// **不覆盖已有的表**：建表是声明，不是重置。
int64_t thesis_db_create(void *handle, const char *name, const char *columns, const char *kinds) {
  Database *db = dbOf(handle);
  if (db == nullptr || name == nullptr) return 1;
  auto found = db->tables.find(std::string(view(name)));
  if (found != db->tables.end()) return 2;

  const std::string_view columnText = view(columns);
  const std::string_view kindText = view(kinds);
  const auto names = split(columnText);
  if (names.size() != kindText.size()) return 4;

  Table table;
  table.names.reserve(names.size());
  table.kinds.reserve(names.size());
  for (size_t i = 0; i < names.size(); ++i) {
    if (names[i].empty()) return 3;
    table.names.emplace_back(names[i]);
    switch (kindText[i]) {
      case 't': table.kinds.push_back(Kind::Text); break;
      case 'i': table.kinds.push_back(Kind::Integer); break;
      case 'r': table.kinds.push_back(Kind::Real); break;
      default: return 5;
    }
  }
  db->tables.emplace(std::string(view(name)), std::move(table));
  return 0;
}

/// `db_insert(h, name, values) -> Int`：插一行。`values` 是逗号分隔的原文。
///
/// 列数必须等于建表时的列数，每个值必须能按列类型解释。任一处不合法就**整行不插**：
///   1 = 空句柄/空名，2 = 表不存在，3 = 列数不符，4 = 值解释不了。
int64_t thesis_db_insert(void *handle, const char *name, const char *values) {
  Database *db = dbOf(handle);
  if (db == nullptr || name == nullptr) return 1;
  auto found = db->tables.find(std::string(view(name)));
  if (found == db->tables.end()) return 2;
  Table &table = found->second;

  const auto parts = split(view(values));
  if (parts.size() != table.kinds.size()) return 3;

  std::vector<Cell> row;
  row.reserve(parts.size());
  for (size_t i = 0; i < parts.size(); ++i) {
    Cell cell;
    if (!coerce(table.kinds[i], parts[i], cell)) return 4;
    row.push_back(std::move(cell));
  }
  table.rows.push_back(std::move(row));
  return 0;
}

/// `db_count(h, name) -> Int`：行数；表不存在给 -1。
int64_t thesis_db_count(void *handle, const char *name) {
  Database *db = dbOf(handle);
  if (db == nullptr || name == nullptr) return -1;
  auto found = db->tables.find(std::string(view(name)));
  if (found == db->tables.end()) return -1;
  return static_cast<int64_t>(found->second.rows.size());
}

/// `db_cursor(h, table, column, orderColumn, descending) -> ForeignHandle`
///
/// 查一列，结果作为**游标句柄**交回。`orderColumn` 为 nullptr 时保持插入序。
///
/// 为什么是游标而不是一次返回整个列表：thesis 侧没有「从 C 拿回一个字符串数组」的
/// ABI 形状（`Text` 的表示是运行时的对象，C 侧造不出来）。游标把「结果集」变成
/// 「C 侧对象 + 逐条取值」，与 SQLite 的 `sqlite3_stmt` 是同一个思路。
///
/// 结果在创建时**拷走**：之后关表不影响游标，反过来也成立。
/// 失败（表/列不存在）返回 nullptr。
void *thesis_db_cursor(void *handle, const char *name, const char *column,
                       const char *orderColumn, int64_t descending) {
  Database *db = dbOf(handle);
  if (db == nullptr || name == nullptr || column == nullptr) return nullptr;
  auto found = db->tables.find(std::string(view(name)));
  if (found == db->tables.end()) return nullptr;
  const Table &table = found->second;

  const int64_t valueAt = columnIndex(table, view(column));
  if (valueAt < 0) return nullptr;
  // 空串与 nullptr 都表示「保持插入序」：thesis 侧没有 null，用 `""` 表达
  // 「不排序」比让调用方再造一个布尔参数更省事（而多一个参数就是多一处不一致）。
  const bool sortRequested = orderColumn != nullptr && *orderColumn != '\0';
  const int64_t orderAt = sortRequested ? columnIndex(table, view(orderColumn)) : -1;
  if (sortRequested && orderAt < 0) return nullptr;

  std::vector<const std::vector<Cell> *> picked;
  picked.reserve(table.rows.size());
  for (const auto &row : table.rows) picked.push_back(&row);

  if (orderAt >= 0) {
    const size_t sortColumn = static_cast<size_t>(orderAt);
    const Kind sortKind = table.kinds[sortColumn];
    // 稳定插入排序：结果集是内存里的一张表，不值得引入比较器与 <algorithm>。
    for (size_t i = 1; i < picked.size(); ++i) {
      const auto *current = picked[i];
      size_t j = i;
      while (j > 0) {
        const auto *previous = picked[j - 1];
        // 升序：前一个**大于**当前才继续往左挪；降序反过来。
        const bool outOfOrder = descending != 0
            ? lessThan(sortKind, (*previous)[sortColumn], (*current)[sortColumn])
            : lessThan(sortKind, (*current)[sortColumn], (*previous)[sortColumn]);
        if (!outOfOrder) break;
        picked[j] = previous;
        --j;
      }
      picked[j] = current;
    }
  }

  auto *cursor = new (std::nothrow) Cursor();
  if (cursor == nullptr) return nullptr;
  cursor->values.reserve(picked.size());
  for (const auto *row : picked) {
    const size_t at = static_cast<size_t>(valueAt);
    cursor->values.push_back(render(table.kinds[at], (*row)[at]));
  }
  return cursor;
}

/// `cursor_has_next(c) -> Int`：还有没有下一条（1 有 / 0 没有）。
///
/// 为什么要单独一个函数：`extern fn` 的返回类型里没有「可能为空」这一档
/// （`Text` 映射到非空的运行时字符串，C 的 `nullptr` 表达不出来）。SQLite 的
/// `sqlite3_step` 用返回码而不是空指针，也是同一个理由。
int64_t thesis_cursor_has_next(void *cursorHandle) {
  auto *cursor = static_cast<Cursor *>(cursorHandle);
  if (cursor == nullptr) return 0;
  return cursor->position < cursor->values.size() ? 1 : 0;
}

/// `cursor_next(c) -> Text`：下一条。**只在 `has_next` 为 1 时调用**；取完返回空串。
///
/// 注意这里的 `const char*` 会被运行时**复制**成自己的 `Text` 对象（`extern fn`
/// 的 `Text` 返回值是拷贝语义），所以调用方**不能**、也不需要再释放它。
/// 早先这里返回 `malloc` 出来的指针并要求调用方 `free`，那是错的：运行时已经
/// 复制过一份，原指针既没人持有也不该被谁释放 —— 对运行时对象调 `free` 会立刻
/// 打坏堆（实测 `0xC0000374`）。
///
/// 因此这个字符串由引擎自己持有：放在游标的槽里，`cursor_close` 时随游标一起走。
const char *thesis_cursor_next(void *cursorHandle) {
  auto *cursor = static_cast<Cursor *>(cursorHandle);
  if (cursor == nullptr || cursor->position >= cursor->values.size()) return "";
  return cursor->values[cursor->position++].c_str();
}

/// `cursor_remaining(c) -> Int`：还有几条；空句柄给 -1。
int64_t thesis_cursor_remaining(void *cursorHandle) {
  auto *cursor = static_cast<Cursor *>(cursorHandle);
  if (cursor == nullptr) return -1;
  return static_cast<int64_t>(cursor->values.size() - cursor->position);
}

/// `cursor_close(c) -> Unit`：释放游标。与表无关，先后顺序任意。
void thesis_cursor_close(void *cursorHandle) { delete static_cast<Cursor *>(cursorHandle); }

/// `handle_is_null(h) -> Int`：句柄是不是空（1 空 / 0 非空）。
///
/// 为什么要单独一个函数：thesis 侧拿不到「这个句柄是不是 nullptr」这个信息 ——
/// 语言层不允许把句柄当指针比较，也不允许解引用（设计稿 §1）。和 SQLite 的
/// `sqlite3_open` 返回错误码而不是让人去判指针，是同一个理由。
int64_t thesis_db_handle_is_null(void *handle) { return handle == nullptr ? 1 : 0; }

}  // extern "C"