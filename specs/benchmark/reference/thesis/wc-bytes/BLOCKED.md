# BLOCKED：读不到 stdin 的原始字节

**缺的语言特性**：一个能读标准输入**原始字节**（或至少能观测「最后一行有没有换行 / 有没有 CR」）的 Console 内建。

今天读 stdin 只有 `read_line(src: Console) -> Option<Text>`：按行返回、**吸收行尾的 `\n`**（`\r` 也被吞掉）。于是
`read_all` 拼回来的是「每行 + `\n`」，与真实输入差两件事：末尾是否本来有换行、行尾是否本来有 `\r`。

隐藏用例里恰好有这两类：
- `no-trailing-newline`（输入末尾没有换行）：期望字节数比重建的少 1；
- `tabs-and-crlf`（`a\tb\r\n`）：期望 5 字节，重建后是 `a\tb\n` = 4 字节。

`len(text_bytes(read_all(src)))` 因此**必然算错**，没有别的入口能拿到原始字节（`fs_read_bytes` 只能读文件）。
这是语言缺口，不是实现取巧能补的；本包不改编译器（硬约束）。
