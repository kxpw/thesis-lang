"""Python 适配器（强对照）：带类型标注 + doctest 的 Python。

和 `python` 的唯一区别在**准备阶段**（见 benchmark-design.md §3）：

1. 跑 `python -m doctest <入口>`：模块里任何 `>>>` 例子断言失败就算编译失败；
2. 跑 `python -m compileall -q <目录>`：语法不通过算编译失败。

这条对 thesis 是公平的对照：thesis 的 `thesis test` 在「示例即规格」这层
上等价于 doctest，两边的「一次通过」都要求 **代码通过 + 自带例子通过**。
运行阶段与 `python` 完全相同。
"""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

ENTRY = "main.py"


def _python() -> str:
    return os.environ.get("BENCH_PYTHON") or sys.executable


def compile(src: Path, meta: dict, scratch: Path) -> dict:
    entry = src / ENTRY
    if not entry.is_file():
        raise RuntimeError("Python 实现目录里没有 %s" % ENTRY)
    python = _python()

    syntax = subprocess.run(
        [python, "-m", "compileall", "-q", str(src)],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=120,
    )
    if syntax.returncode != 0:
        raise RuntimeError("compileall 失败：\n%s\n%s" % (syntax.stdout[-2000:], syntax.stderr[-2000:]))

    doctest = subprocess.run(
        [python, "-m", "doctest", str(entry)],
        cwd=str(src),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=300,
    )
    if doctest.returncode != 0:
        raise RuntimeError(
            "doctest 失败（强对照要求自带例子通过）：\n%s\n%s"
            % (doctest.stdout[-3000:], doctest.stderr[-2000:])
        )
    return {"entry": str(entry), "python": python}


def run_argv(handle: dict, argv: list[str]) -> list[str]:
    return [handle["python"], handle["entry"], *argv]


def run_env(handle: dict) -> dict:
    env = {}
    if handle.get("task"):
        env["BENCH_TASK"] = handle["task"]
    return env
