// `thesis` 命令行入口。真正的逻辑在 thesis/cli.cpp。

#include "thesis/cli.h"

// 主线程的栈在 Windows 上只有 1 MB，而前端整条流水线都是递归的：
// 表达式每深一层就多几 KB 的解析栈帧，深嵌套的程序在 debug 构建里
// 四百层左右就能把主线程打爆（`STATUS_STACK_OVERFLOW`，退出码
// 0xC00000FD），连「嵌套太深」这句话都来不及说。
//
// 所以整个程序跑在显式指定栈大小的线程上。16 MB 有近十倍余量，
// 也让深度上限成为**唯一**的边界——它报了错就是报错，不会变成崩溃。
int main(int argc, char **argv) {
  return thesis::cliExitCode(argc, argv, 16u * 1024u * 1024u);
}
