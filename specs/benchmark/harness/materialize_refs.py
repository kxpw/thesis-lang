#!/usr/bin/env python3
"""把 `reference/<lang>/_all_solutions.py` 铺成每个任务的入口文件。

参考实现的唯一来源是三个 `_all_solutions.py`（Python / 带标注的 Python / Go）。
`selftest.py` 与本脚本都用这里的方法铺：`.../reference/<lang>/<task>/main.py`
（Go 是 `main.go`）。铺出来的文件在仓库里也提交一份——3.6 的人拿到仓库就能直接跑，
不用先跑一遍脚本。
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
BENCH = HERE.parent
TASKS = BENCH / "tasks"
REFERENCE = BENCH / "reference"

# 每种语言的（单一来源文件，铺出去的文件名）
LAYOUT = {
    "python": ("_all_solutions.py", "main.py"),
    "python-typed": ("_all_solutions.py", "main.py"),
    "go": ("_all_solutions.go", "main.go"),
}

DIR_NAME = {"python": "python", "python-typed": "python_typed", "go": "go"}


def task_ids() -> list[str]:
    return sorted(p.name for p in TASKS.iterdir() if p.is_dir())


def materialize(lang: str, targets: list[str] | None = None, check: bool = False) -> list[str]:
    source_name, entry_name = LAYOUT[lang]
    source = REFERENCE / DIR_NAME[lang] / source_name
    if not source.is_file():
        return ["%s: 缺 %s" % (lang, source)]
    text = source.read_text(encoding="utf-8")
    problems = []
    for task in targets or task_ids():
        target_dir = REFERENCE / DIR_NAME[lang] / task
        target = target_dir / entry_name
        if check:
            if not target.is_file():
                problems.append("%s/%s: 缺 %s" % (lang, task, entry_name))
            elif target.read_text(encoding="utf-8") != text:
                problems.append("%s/%s: %s 与单一来源不一致" % (lang, task, entry_name))
            continue
        target_dir.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8", newline="\n")
    return problems


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--lang", default="python,python-typed,go")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args(argv)
    problems = []
    for lang in args.lang.split(","):
        lang = lang.strip()
        if lang not in LAYOUT:
            print("未知语言 %s" % lang)
            return 2
        problems += materialize(lang, check=args.check)
    if problems:
        for line in problems:
            print("DRIFT " + line)
        return 1
    print("参考实现%s完成" % ("校验" if args.check else "铺开"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
