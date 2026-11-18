#!/usr/bin/env python3
"""打包 thesis 参考实现：把 `_frag/*.ths` 里的片段拼进每个任务的 `solution.ths`。

**为什么用片段而不是一整个大文件**：thesis 的 `thesis build <目录>` 只编译**一个**
入口文件（`thesis.toml` 的 `entry`，默认 `src/main.ths`），跨文件要用 `import`；
而 63 道题的公共部分（读标准输入、切行、切词、取列表元素）远远超过「一个入口文件
该有的样子」。所以公共部分抽成 `_frag/*.ths` 的片段，打包时按顺序拼进入口，
**只保留这次用到的片段** —— 一边是语言里没有宏也没有 include，另一边是判分器
永远只看到一个 `main.ths`。

拼接规则：

1. 片段按下面的 `FRAGMENTS` 顺序拼；每段都带一行注释标题；
2. 函数定义（`^fn 名字`）与枚举（`^enum 名字`）按**名字**去重：先出现的留下，
   后来的整块跳过（连同它的 intent/example 行）；
3. 最后接上任务自己的 `_main/<task>.ths`（那里面只有一个 `main`）。

`solution.ths` 就是这四段拼起来的**产物**，也在仓库里提交，方便人直接打开看某道题。
`selftest.py` 会跑 `--check` 保证「片段改了但没重新打包」这类漂移会被抓出来。
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
BENCH = HERE.parent
TASKS = BENCH / "tasks"
FRAG_DIR = HERE / "_frag"
MAIN_DIR = HERE / "_main"

# 片段顺序：后面的片段可以用前面的名字。
FRAGMENTS = ["wc.ths", "grep.ths", "common.ths", "text.ths", "paths.ths", "data.ths", "json.ths", "io.ths"]


def blocks(text: str) -> list[list[str]]:
    """按「声明可见或空行」切块：一个块 = 连续的若干行，属于同一个声明。"""
    result: list[list[str]] = []
    current: list[str] = []
    for line in text.split("\n"):
        starts_decl = bool(re.match(r"^(fn|enum|const|trait|impl|import) ", line))
        if starts_decl and current:
            result.append(current)
            current = [line]
            continue
        if line == "" and current:
            result.append(current)
            current = []
            continue
        if line != "":
            current.append(line)
    if current:
        result.append(current)
    return result


DECL_NAME = re.compile(r"^(fn|enum|const|trait|impl|import)\s+([A-Za-z_][A-Za-z0-9_]*)")


def decl_of(block: list[str]) -> str | None:
    match = DECL_NAME.match(block[0])
    return match.group(2) if match else None


def pack(task_id: str) -> str:
    """拼出一个任务的入口文件。"""
    seen: set[str] = set()
    parts: list[str] = []
    for name in FRAGMENTS:
        path = FRAG_DIR / name
        if not path.is_file():
            continue
        kept: list[str] = []
        for block in blocks(path.read_text(encoding="utf-8")):
            key = decl_of(block)
            if key is not None:
                if key in seen:
                    continue
                seen.add(key)
            kept.extend(block)
            kept.append("")
        body = "\n".join(kept).strip("\n")
        if body:
            parts.append(body)
            parts.append("")
    main_path = MAIN_DIR / ("%s.ths" % task_id)
    if not main_path.is_file():
        raise SystemExit("缺入口：%s" % main_path)
    parts.append(main_path.read_text(encoding="utf-8").strip("\n"))
    return "\n\n".join(parts) + "\n"


def task_ids() -> list[str]:
    return sorted(p.name for p in TASKS.iterdir() if p.is_dir())


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--only", default="")
    args = parser.parse_args(argv)

    problems = []
    count = 0
    for task_id in task_ids():
        if args.only and not task_id.startswith(args.only):
            continue
        target = HERE / task_id / "solution.ths"
        try:
            text = pack(task_id)
        except SystemExit as exc:
            problems.append(str(exc))
            continue
        if args.check:
            if not target.is_file():
                problems.append("%s: 缺 solution.ths" % task_id)
            elif target.read_text(encoding="utf-8") != text:
                problems.append("%s: solution.ths 与片段不一致（跑一次 pack_thesis.py）" % task_id)
        else:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(text, encoding="utf-8", newline="\n")
        count += 1

    if problems:
        for line in problems:
            print("DRIFT " + line)
        return 1
    print("%s %d 个 thesis 参考实现" % ("校验" if args.check else "写出", count))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
