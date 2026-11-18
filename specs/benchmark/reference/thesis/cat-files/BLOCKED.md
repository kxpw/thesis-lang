# BLOCKED：`Console` 只有 `println`，没有不带换行的 `print`

**缺的语言特性**：向标准输出写一段**不以换行结尾**的文本。

`cat-files` 的输出是若干个文件内容的**逐字节拼接**：两条隐藏用例（`two` / `missing-skipped`）
的期望 stdout 都不以 `\n` 结尾。thesis 的 `Console` 只有 `println(out, text)`（总补一个 `\n`）
和 `eprintln`；没有 `print`。所以无论怎么拼，末尾都会多一个换行。

注意这不是「少一个便利函数」：**任何**要求精确字节输出的题都卡在同一个洞上。
