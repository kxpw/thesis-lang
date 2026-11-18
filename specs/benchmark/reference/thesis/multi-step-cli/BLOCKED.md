# BLOCKED：`main` 的退出码只有 0 / 1

**缺的语言特性**：`main` 表达「用法错误 = 退出码 2」的能力。

语言规定：`main` 返回 `Unit` / `Ok` 是 0，`Err` 是 1，陷阱是 70。题目要求
「其它子命令或参数个数不对 → stderr 写 `usage`，退出码 **2**」。这条分支**写不出来**：
`Err` 只能给 1，而陷阱是 70 且会打印自己的东西。剧本用例 `hidden/script.py` 真的断言 2。

其余三个子命令（`count` / `upper` / `append` / `verify`）本身都能用 `fs_read` / `fs_write` /
`fs_append` / `fs_exists` 写出来。**只缺退出码这一个值**——如果将来 `main` 允许返回
`Int` 退出码（或 `Result` 之外再有一个「带退出码的失败」），这题立刻可做。
