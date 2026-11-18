# 给模型的语言说明（Python 强对照：类型标注 + doctest）

这一组是 **Python 的加强版**，也是最接近 thesis 主张的对照：thesis 的「例子即规格」
在这里对应 **doctest**。两件事都要做到：

## 1. 形状与运行方式

```text
python -m compileall -q .        # 语法不过 = 一次通过失败
python -m doctest main.py        # 任何一条 doctest 失败 = 一次通过失败
python -B main.py [argv…]        # cwd = 铺好 fixtures 的工作目录
```

## 2. 硬要求

- **每个函数都要有类型标注**（参数与返回值），模块顶部写 `from __future__ import annotations`；
- **每个解题函数都要有至少一条 doctest**（工具函数建议也写），写在函数自己的 docstring 里，形状是：

  ```python
  def count_lines(text: str) -> int:
      """数文本行数。

      >>> count_lines("a\nb\n")
      2
      >>> count_lines("")
      0
      """
  ```

  这两条 doctest 是**规格**：改了实现就得让它们继续通过。doctest 只断言返回值，
  不要在里面做 I/O、不要打印无关内容（`print` 会污染 doctest 的比对）。
- 只读输入的函数优先：把 I/O 留在 `main` 里，纯逻辑写成可以直接 doctest 的函数。
  这是 thesis「能力参数」那条主张在 Python 里的对应写法。
- 只用标准库；输入输出同上一组（读 `sys.stdin.buffer`，写 `sys.stdout`，行尾 `\n`）。

## 3. 判分口径

「一次通过」要求 **语法通过 + 全部 doctest 通过 + 全部隐藏测试通过**。
前两条由适配器在编译阶段检查，任何一条不过就当这一轮没通过。
