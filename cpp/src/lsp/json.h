// 最小 JSON 读写，只够 LSP 用。
//
// 为什么自己写而不是引一个库（见 specs/lsp-design.md §3）：
// 本项目的构建只依赖 LLVM，「只有一个第三方依赖」是一个刻意维持的性质。
// LSP 需要的 JSON 子集很小——对象、数组、字符串、数字、三个字面量——
// 而一个 JSON 库会同时带来它自己的构建系统、它自己的错误处理风格、
// 以及一个「字符串到底是 UTF-8 还是可能有非法序列」的额外问题。
//
// 写方向不重复实现：`jsonQuote` 已经在 format.h 里（`thesis ast` 用它），
// 转义规则和 JSON.stringify 一致。这里只做**读**。
#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace thesis {
namespace lsp {

/// 一个 JSON 值。用 `shared_ptr` 的子节点而不是递归的 `variant`：
/// 递归类型在 C++ 里必须有一边先残缺，指针是最少代价的那一种。
struct Json {
  enum class Kind { Null, Bool, Number, String, Array, Object };

  Kind kind = Kind::Null;
  bool boolean = false;
  double number = 0.0;
  std::string text;     ///< String 的值（UTF-8，已解转义）
  std::vector<Json> items;                                    ///< Array
  std::map<std::string, Json> members;                        ///< Object

  bool isNull() const { return kind == Kind::Null; }
  bool isString() const { return kind == Kind::String; }
  bool isObject() const { return kind == Kind::Object; }
  bool isArray() const { return kind == Kind::Array; }
  bool isNumber() const { return kind == Kind::Number; }

  /// 取对象成员；不存在或不是对象时返回一个静态的空值。
  const Json &operator[](const std::string &key) const;
  /// 取数组元素；越界返回空值。
  const Json &at(size_t index) const;

  /// 便捷读法：不是字符串就给空串，不是数字就给 0。
  const std::string &asString() const;
  long long asInt() const;
  bool asBool() const;
};

/// 解析失败时抛这个。`at` 是出错前的字节偏移，用于报错定位。
struct JsonError {
  std::string message;
  size_t at = 0;
};

// ---- 构造器 ----
//
// 用它们而不是聚合初始化：`Json{Kind::String, {}, 0, "x"}` 依赖字段顺序，
// 一旦结构体加字段就会静默错位。构造器只有一个意思，改不动。
Json jnull();
Json jbool(bool v);
Json jnum(double v);
Json jstr(std::string v);
Json jarr();
Json jobj();

/// 往对象里放一个成员。返回 `*this` 以支持链式：`jobj().set("a", jnum(1))`。
Json &set(Json &obj, const std::string &key, Json value);
/// 往数组里追加一个元素。
Json &push(Json &arr, Json value);

/// 解析一段完整的 JSON 文本。允许前后有空白，不允许尾随垃圾。
Json parseJson(const std::string &text);

/// 一行紧凑 JSON（不带换行）。对象成员的顺序按 `std::map` 的键序——
/// 稳定的输出让测试可以用字符串比对，也让抓下来的会话 diff 得动。
std::string writeJson(const Json &value);

}  // namespace lsp
}  // namespace thesis
