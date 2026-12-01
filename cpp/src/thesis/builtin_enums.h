// 语言预置的错误枚举声明（`IoError` / `NetError` / `HttpError` …）。
//
// 这些声明由 parser 注入每个程序：它们是标准库签名的一部分，但没有「预置模块」机制，
// 所以在语法阶段合成。从 `parser.cpp` 搬出来只是为了让那个文件回到行数预算内 ——
// 行为一个字没变。
#pragma once

#include "ast.h"

namespace thesis {

Decl makeIoErrorDecl();
Decl makeJsonDecodeErrorDecl();
Decl makeTextErrorDecl();
Decl makeProcessOutputDecl();
Decl makeProcessErrorDecl();
Decl makeTimeErrorDecl();
Decl makeRegexErrorDecl();
Decl makeRegexMatchDecl();
Decl makeNetErrorDecl();
Decl makeHttpErrorDecl();
Decl makeHttpResponseDecl();
Decl makeHttpServiceRecord(bool request);
Decl makeTlsServeErrorDecl();
Decl makeFileStatDecl();

}  // namespace thesis
