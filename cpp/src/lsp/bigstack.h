// 在指定大小的栈上跑一段函数。
//
// 为什么需要（照抄 src/main.cpp 的理由，因为 LSP 踩的是同一个坑）：
// 前端整条流水线都是递归的，Windows 主线程只有 1 MB 栈，深一点的程序
// 就会 `STATUS_STACK_OVERFLOW` —— 编辑器看到的是语言服务器**无声退出**，
// 连一句「你的文件太深了」都没有。所以 LSP 也跑在显式指定栈的线程上。
//
// 抽成独立文件是因为有两个调用方：`thesis-lsp` 的 main，和 lsp_tests
// 的 main（测试也要解析同样的文件）。两处各写一遍必然有一处忘了改。
#pragma once

#include <functional>

namespace thesis {
namespace lsp {

/// 在新线程上跑 `body`，栈大小 `stackBytes`，返回它的返回值。
/// 创建线程失败时返回 1（和 `cliExitCode` 一致）。
int runWithBigStack(const std::function<int()> &body, unsigned stackBytes = 16u * 1024u * 1024u);

}  // namespace lsp
}  // namespace thesis
