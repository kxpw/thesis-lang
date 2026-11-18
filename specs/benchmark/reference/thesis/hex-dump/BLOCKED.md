# BLOCKED：需要 stdin 的原始字节序列

**缺的语言特性**：同上——读原始字节的入口。

`hex-dump` 按每 8 字节一行输出十六进制。`read_all` 补出来的末尾 `\n` 会多出一个字节
（`0a`），4 条无末尾换行的用例（`two-bytes` / `eight` / `nine` / `utf8`）全部对不上。
