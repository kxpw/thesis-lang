# 给模型的语言说明（Python 对照组）

你把题目写成 Python 3。这里只写「判分器怎么跑你的程序」和几条约定，不写 Python 本身。

## 怎么被跑

```text
python -B main.py [argv…]        # cwd = 铺好 fixtures 的工作目录
```

- 标准输入是任务定义的输入（二进制管道，**不做换行翻译**）；
- 命令行参数就是题目正文里的那些；
- 标准输出、标准错误、退出码、以及你在工作目录里写出的文件，都是判分的对象；
- 工作目录里的 `fixtures/` 是题目给的输入文件，**不要改它们**。

## 三条约定

1. **只用标准库。** 装了第三方库也不要用——对照组之间要可比。
2. **读输入用 `sys.stdin.buffer.read().decode("utf-8")`。** 用文本模式
   `sys.stdin.read()` 在 Windows 上会把 `\r\n` 翻译成 `\n`，`wc-bytes`、
   `hex-dump` 这类按字节算的题就会错。
3. **写输出用 `sys.stdout.write(...)` 或 `sys.stdout.buffer.write(...)`，
   自己保证行尾是 `\n`。** 判分器只把 `\r\n` 放宽成 `\n`，别的一律逐字节比。

## 错误与退出码

题目的正文说了哪个退出码代表什么。文件读不到时把提示写到 **stderr**
（`sys.stderr.write("no such file\n")`），stdout 保持干净。
