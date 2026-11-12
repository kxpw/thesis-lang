// 语法分析内部共享的声明（parser.cpp 与 parser_expr.cpp）。
//
// 拆文件是为了让每个源文件保持在 CI 的 1000 行上限以内：`describe` 与
// `keywordReject` 两个表达式解析也要用的工具放在这里。
#pragma once

#include <string>

#include "thesis/error.h"
#include "thesis/lexer.h"

namespace thesis {

/// token 的人话描述（「关键字 if」「名字 x」「文件结尾」…）。
std::string describe(const Token &tok);

/// 关键字级别的「这不是本语言的写法」提醒：别的语言的习惯写法与保留名字，
/// 各给一句能照着改的话。返回 false 表示这个词不属于这两类。
struct KeywordReject {
  DiagCode code = DiagCode::None;
  std::string message;
  std::string hint;
};
bool keywordReject(const Token &tk, KeywordReject &out);

}  // namespace thesis
