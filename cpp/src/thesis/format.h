// 文本格式化:把 AST 表达式渲染成给人看的字符串。
//
// 这些函数和「怎么执行程序」没关系,只关心「怎么把一个值写成文本」。
// 编译到 LLVM 之后求值器没了,这份代码还得留着:
// `test` 靠它拼出 example 的显示文本,`tokens` 靠它转义字符串。
#pragma once

#include <string>

#include "thesis/ast.h"

namespace thesis {

class Variants;

/// 把 example 右边那个表达式,渲染成运行时会打印出来的样子。
///
/// 这是 `test` 做比较的基准。三条规矩都来自 v0 的类型擦除:
///
/// 1. `Ok(x)` / `Err(x)` 只留 `x`。标签在 IR 里被抹掉了,运行期看不见。
/// 2. 枚举变体输出**编号**,不是名字。要打名字就得在运行期维护一张
///    编号到名字的表,而 v0 没有任何构造能观测到名字,这张表不该存在。
/// 3. `Unit` 输出 `()`。
///
/// 第 2 条意味着 `example half(3) => Err(DivideError.Odd)` 比对的是 `0`。
/// 这不如 `DivideError.Odd` 好看,但它诚实地反映了程序里真正存在的东西。
/// 期望值和实际值必须用同一套规矩渲染,否则永远对不上。
std::string describeExpr(const Expr &e, const Variants &variants);

/// 把 AST 表达式渲染成源码形式,用于 `test` 的输出(`greet("world")`)。
std::string formatExpr(const Expr &e);

/// 第一阶段源码排版：两空格缩进、续行缩进、清理行尾空白。
/// 字符串（尤其 intent）和注释原文保留；输入及输出都必须可解析。
std::string formatSource(const std::string &source, const std::string &file);

/// 把字符串包成带引号的形式,转义规则和源码字面量一致。
std::string quote(const std::string &s);

/// `JSON.stringify` 的字符串转义。
///
/// 标准 JSON.stringify 不转义斜杠、`<`、`>`、`&`、DEL(0x7f)、C1 控制符、
/// U+2028 和 U+2029。这里也照做,`thesis ast` 的输出才是稳定的。
std::string jsonQuote(const std::string &s);

}  // namespace thesis
