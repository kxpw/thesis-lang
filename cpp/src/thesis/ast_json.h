// AST 的 JSON 序列化,用于 `thesis ast`。
//
// 输出是缩进两空格、键顺序固定的 JSON:调试用的命令,输出稳定比省代码重要。
// 空数组写成 [],缺省的对象(ret / intent / 默认值)写成 null。
// 字符串转义走 jsonQuote,和 JSON.stringify 一致。
#pragma once

#include <string>

#include "thesis/ast.h"

namespace thesis {

std::string programToJson(const Program &program);

}  // namespace thesis
