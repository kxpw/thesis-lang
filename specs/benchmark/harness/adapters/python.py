"""Python 适配器：对照组「Python」。

不编译（`compile_sec` 恒为 0.0）：每个 case 直接 `python -B <入口> <参数…>`，
入口是实现目录下的 `main.py`。

`BENCH_TASK` 环境变量把**任务 id** 递给实现：参考实现一个文件里装着全部任务的
解，靠它选；被评测的实现也可以完全忽略它。
"""

from __future__ import annotations

import os
import sys
from pathlib import Path

ENTRY = "main.py"


def _python() -> str:
    return os.environ.get("BENCH_PYTHON") or sys.executable


def compile(src: Path, meta: dict, scratch: Path) -> dict:
    entry = src / ENTRY
    if not entry.is_file():
        raise RuntimeError("Python 实现目录里没有 %s" % ENTRY)
    return {"entry": str(entry), "python": _python(), "task": meta.get("id", "")}


def run_argv(handle: dict, argv: list[str]) -> list[str]:
    return [handle["python"], "-B", handle["entry"], *argv]


def run_env(handle: dict) -> dict:
    return {"BENCH_TASK": handle["task"]} if handle.get("task") else {}
