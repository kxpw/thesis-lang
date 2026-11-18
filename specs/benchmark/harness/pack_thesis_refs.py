#!/usr/bin/env python3
"""打包 thesis 参考实现：把片段与任务入口拼成每个任务的 `solution.ths`。

**为什么用片段而不是一整个大文件**：thesis 的 `thesis build <目录>` 只编译**一个**
入口文件（`thesis.toml` 的 `entry`，默认 `src/main.ths`），跨文件要用 `import`；而 63 道题
的公共部分（读标准输入、切行、切词、取列表元素）远远超过「一个入口文件该有的样子」。
所以公共部分抽成 `thesis-src/fragments/*.ths`，任务自己的入口写成
`thesis-src/mains/<task>.ths`，打包时按顺序拼起来（**去重**：同名声明只留第一次出现的）。

产物是 `reference/thesis/<task>/solution.ths`，也提交进仓库，方便人直接打开看某道题。
`harness/selftest.py` 跑 `--check`，保证「片段改了但没重新打包」这类漂移会被抓出来。

**写不出实现的任务**：在 `reference/thesis/<task>/BLOCKED.md` 里写明缺哪个语言特性，
打包时跳过它（不生成 `solution.ths`），`--check` 也不把它算作漂移。

    python pack_thesis_refs.py            # 写出全部 solution.ths
    python pack_thesis_refs.py --check    # 只校验（CI）
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
BENCH = HERE.parent
TASKS = BENCH / "tasks"
SRC = BENCH / "thesis-src"
FRAG_DIR = SRC / "fragments"
MAIN_DIR = SRC / "mains"
THESIS_REF = BENCH / "reference" / "thesis"

# 片段顺序：后面的片段可以用前面的名字（去重按名字，重复的后者整块丢弃）。
FRAGMENTS = [
    "common.ths",
    "io.ths",
    "wc.ths",
    "grep.ths",
    "text.ths",
    "paths.ths",
    "data.ths",
    "json.ths",
    "tasks.ths",
]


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


def blocked_tasks() -> list[str]:
    return sorted(p.parent.name for p in THESIS_REF.glob("*/BLOCKED.md"))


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

    blocked = set(blocked_tasks())
    problems = []
    written = 0
    for task_id in task_ids():
        if args.only and not task_id.startswith(args.only):
            continue
        target = THESIS_REF / task_id / "solution.ths"
        if task_id in blocked:
            # 写不出来的任务不该有 solution.ths；有就是漂移。
            if target.is_file():
                problems.append("%s: 有 BLOCKED.md 却还有 solution.ths" % task_id)
            continue
        try:
            text = pack(task_id)
        except SystemExit as exc:
            problems.append(str(exc))
            continue
        if args.check:
            if not target.is_file():
                problems.append("%s: 缺 solution.ths" % task_id)
            elif target.read_text(encoding="utf-8") != text:
                problems.append("%s: solution.ths 与片段不一致（跑一次 pack_thesis_refs.py）" % task_id)
        else:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(text, encoding="utf-8", newline="\n")
        written += 1

    if problems:
        for line in problems:
            print("DRIFT " + line)
        return 1
    print("%s %d 个 thesis 参考实现（另有 %d 个 BLOCKED）"
          % ("校验" if args.check else "写出", written, len(blocked)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))