#!/usr/bin/env python3
"""任务集生成器：写出 `specs/benchmark/tasks/*`（task.md / meta.json / hidden/ / fixtures/）。

**这是任务的唯一来源。** 手写 84 个目录会让「任务定义」和「参考实现」很快对不上，
而这个脚本把两边放在同一个 `Task` 记录里：`thesis` 那一栏的每个 case
（argv / stdin 文件 / 期望 stdout / 产物）同时喂给两处：

1. `hidden/cases.json` —— 判分器用它判**任何**语言的实现；
2. `selftest.py` 里「参考实现的 example 与隐藏 case 对得上」那条检查。

也就是说：参考实现跑出来的 stdout **就是** hidden case 的期望值（生成时写死，
不是运行时算的），两边不会漂。

用法（在 `specs/benchmark/harness/` 下）：

    python gen_tasks.py             # 写出全部任务
    python gen_tasks.py --check     # 只检查仓库里的任务与脚本是否一致（CI 用）

`--check` 是防「手改任务目录」的门：谁改了 task.md / cases.json / fixtures 但没改
这个脚本，CI 会红。3.6 之后如果要在不重编生成器的前提下加任务，把 `--check`
从门里去掉并在这里留一句说明。
"""

from __future__ import annotations

import argparse
import json
import shutil
import sys
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
BENCH = HERE.parent
TASKS = BENCH / "tasks"

HARNESS_HEADER = """#!/usr/bin/env python3
# 由 gen_tasks.py 生成，不要手改。任务定义在 specs/benchmark/harness/gen_tasks.py。
"""


# ---------------------------------------------------------------- 记录


@dataclass
class Task:
    id: str
    title: str
    domains: list[str]
    difficulty: str
    capabilities: list[str]
    timeouts: list[int] | None  # None = 不读 stdin、不用真超时
    spec: str  # 任务正文（中文，给模型看的全部输入）
    constraints: list[str] = field(default_factory=list)
    io: dict = field(default_factory=dict)  # {"stdin": ..., "stdout": ..., "exit": ...}
    fixtures: dict[str, str] = field(default_factory=dict)
    script: str = ""  # 剧本 case（需要跑多步命令时）
    notes: str = ""  # 给生成器自己的说明：为什么这么定


def parse(text: str) -> str:
    """把对拍表变成 cases.json 的 cases 列表（Python 侧，参考实现和判分共用）。"""
    raise NotImplementedError  # 由下面 pick 函数逐任务给出


# ---------------------------------------------------------------- 公共片段

STD_IN_HEAD = """程序从标准输入读全部内容，直到 EOF。"""

CONSTRAINTS_STDIN = [
    "输入以 UTF-8 文本给出，行以 `\\n` 分隔；最后一行可能没有换行。",
    "行内不会出现 NUL 字节。",
    "不要输出任何提示性文字（如“请输入…”），也不要往 stderr 写东西。",
]

CONSTRAINTS_ARGV = [
    "命令行参数的顺序和名字由本任务的规定决定，不要自作主张加参数。",
    "不要输出任何提示性文字，也不要往 stderr 写东西。",
]

CONSTRAINTS_FS = [
    "只读写本任务点名的文件，不要扫描目录或访问网络。",
    "不要输出任何提示性文字，也不要往 stderr 写东西。",
]


def task_md(task: Task) -> str:
    lines = ["# %s" % task.title, "", task.spec.strip(), ""]
    if task.io:
        lines.append("## 输入与输出")
        lines.append("")
        for key, label in (
            ("stdin", "标准输入"),
            ("argv", "命令行参数"),
            ("files", "文件"),
            ("stdout", "标准输出"),
            ("exit", "退出码"),
            ("other", "其它"),
        ):
            if key in task.io:
                lines.append("- **%s**：%s" % (label, task.io[key]))
        lines.append("")
    if task.constraints:
        lines.append("## 约束")
        lines.append("")
        for item in task.constraints:
            lines.append("- " + item)
        lines.append("")
    if task.notes:
        lines.append("## 说明")
        lines.append("")
        lines.append(task.notes.strip())
        lines.append("")
    return "\n".join(lines).rstrip() + "\n"


def meta_json(task: Task) -> dict:
    return {
        "id": task.id,
        "title": task.title,
        "domains": task.domains,
        "difficulty": task.difficulty,
        "capabilities": task.capabilities,
        "timeout_sec": 20 if task.script else 10,
        "required_fixtures": sorted(task.fixtures),
        "judged_by": "process",
        "languages": ["thesis", "python", "python-typed", "go"],
    }


def cases_json(task: Task, cases: list[dict]) -> dict:
    return {
        "id": task.id,
        "judge": "process",
        "cases": cases,
    }


def write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)


def emit(task: Task, cases: list[dict], hidden_script: str | None = None) -> dict[str, str]:
    """返回 {相对任务目录的路径: 内容}，供写入与 --check 共用。"""
    files: dict[str, str] = {
        "task.md": task_md(task),
        "meta.json": json.dumps(meta_json(task), ensure_ascii=False, indent=2) + "\n",
        "hidden/cases.json": json.dumps(cases_json(task, cases), ensure_ascii=False, indent=2) + "\n",
    }
    if hidden_script is not None:
        files["hidden/script.py"] = HARNESS_HEADER + hidden_script
    for rel, content in task.fixtures.items():
        files["fixtures/" + rel] = content
    return files


def apply(task: Task, files: dict[str, str], check: bool) -> list[str]:
    root = TASKS / task.id
    problems: list[str] = []
    if check:
        for rel, content in files.items():
            path = root / rel
            if not path.is_file():
                problems.append("%s: 缺 %s" % (task.id, rel))
                continue
            if path.read_text(encoding="utf-8") != content:
                problems.append("%s: %s 与 gen_tasks.py 不一致" % (task.id, rel))
        expected = set(files)
        if root.is_dir():
            for path in root.rglob("*"):
                if path.is_file():
                    rel = path.relative_to(root).as_posix()
                    if rel not in expected:
                        problems.append("%s: 多出 %s" % (task.id, rel))
        return problems

    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    for rel, content in files.items():
        write_text(root / rel, content)
    return problems


# ---------------------------------------------------------------- 任务清单
# 逐任务的 builder 在下面的 import 里注册：每个模块返回 (Task, cases) 或
# (Task, cases, script)。


def builders():
    from tasks_basic import BUILDERS as basic
    from tasks_data import BUILDERS as data
    from tasks_files import BUILDERS as files
    from tasks_text import BUILDERS as text

    return basic + text + data + files


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--only", default="", help="只处理这个 id 前缀")
    args = parser.parse_args(argv)

    problems: list[str] = []
    built = 0
    for build in builders():
        result = build()
        task: Task
        if len(result) == 3:
            task, cases, script = result
        else:
            task, cases = result
            script = None
        if args.only and not task.id.startswith(args.only):
            continue
        files = emit(task, cases, script)
        problems.extend(apply(task, files, args.check))
        built += 1

    if problems:
        for line in problems:
            print("DRIFT " + line)
        print("%d 个问题" % len(problems))
        return 1
    print("%s %d 个任务" % ("校验" if args.check else "写出", built))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
