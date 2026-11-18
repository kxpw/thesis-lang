#!/usr/bin/env python3
"""参考实现自检：把每道题的**参考实现**当模型产出，跑一遍它自己的隐藏测试。

它是「可表达性实测」的唯一实现（见 `specs/benchmark-design.md` §2.5、§2.6）：
判分器只走进程边界、从不读源码，所以这份脚本只做一件事——对
`reference/<lang>/<task>/` 跑 `judge.py`，然后按任务记下通过 / 失败 / 缺失。

**三种状态，含义不同，不许合并**：

| 状态 | 含义 | 计入 `not_expressible` |
|---|---|---|
| `pass` | 该语言的参考实现通过全部隐藏 case | 否 |
| `fail` | 有参考实现但过不了（实现错、或语言写不出） | thesis 上是**语言缺口**，见下 |
| `blocked` | 有 `BLOCKED.md`，明确记了缺哪个语言特性 | 是 |
| `missing` | 没有参考实现，也没写 `BLOCKED.md` | 否（这是**没做完**，要补） |

thesis 的 `fail` 与 `blocked` 都进 `not_expressible` 的**候选**，但只有 `blocked`
是「已判定为语言缺口」；`fail` 是「还没弄清楚」，必须继续查。这个区分是刻意的：
把「实现写错了」记成「语言写不出」会让可表达性数字变得好看，是作弊。

用法：

    python check_refs.py                       # 全跑，人类可读表格
    python check_refs.py --summary             # 只打汇总表（回填设计稿 §2.6）
    python check_refs.py --json                # 机器可读（selftest 用）
    python check_refs.py --lang thesis         # 只看一种语言
    python check_refs.py --task wc-lines,head-lines
    python check_refs.py --only-fail           # 只打印非 pass 的行

退出码：全部 pass（或 blocked）→ 0；有 `fail` 或 `missing` → 1；参数错 → 2。

**不写一次性调试脚本。** 要查某一题，用 `--task` 或 `judge.py --keep`。
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
BENCH = HERE.parent
TASKS = BENCH / "tasks"
REFERENCE = BENCH / "reference"
JUDGE = HERE / "judge.py"

#: 语言 → 参考实现目录名（与 `run_benchmark.REF_DIR` 一致）
REF_DIR = {"thesis": "thesis", "python": "python", "python-typed": "python_typed", "go": "go"}

#: 每种语言在参考实现目录里的入口文件名（有任意一个就算「有参考实现」）
ENTRY_NAMES = {
    "thesis": ("solution.ths", "main.ths"),
    "python": ("main.py",),
    "python-typed": ("main.py",),
    "go": ("main.go",),
}

ALL_LANGS = ["thesis", "python", "python-typed", "go"]

#: 汇总里用来算「可表达性」的语言（thesis 是唯一会被判「语言缺口」的组）
EXPRESSIBILITY_LANG = "thesis"


def task_ids() -> list[str]:
    return sorted(p.name for p in TASKS.iterdir() if p.is_dir())


def has_entry(lang: str, task: str) -> bool:
    directory = REFERENCE / REF_DIR[lang] / task
    return any((directory / name).is_file() for name in ENTRY_NAMES[lang])


def has_blocked(task: str) -> bool:
    return (REFERENCE / REF_DIR[EXPRESSIBILITY_LANG] / task / "BLOCKED.md").is_file()


def run_judge(lang: str, task: str, timeout: float = 900.0) -> dict:
    """跑 `judge.py --json`，返回它的 JSON；判分器自己炸了也折成一条 fail。"""
    impl = REFERENCE / REF_DIR[lang] / task
    cmd = [
        sys.executable,
        "-B",
        str(JUDGE),
        "--task",
        str(TASKS / task),
        "--lang",
        lang,
        "--impl",
        str(impl),
        "--json",
    ]
    started = time.perf_counter()
    try:
        proc = subprocess.run(
            cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout
        )
        output = proc.stdout
    except subprocess.TimeoutExpired:
        return {
            "status": "fail",
            "stage": "timeout",
            "detail": "judge.py 超过 %.0f 秒" % timeout,
            "elapsed": round(time.perf_counter() - started, 2),
        }

    try:
        result = json.loads(output)
    except json.JSONDecodeError:
        return {
            "status": "fail",
            "stage": "judge_crash",
            "detail": ((output or "") + (proc.stderr or ""))[-3000:],
            "elapsed": round(time.perf_counter() - started, 2),
        }
    result["elapsed"] = round(time.perf_counter() - started, 2)
    return result


def first_failure(result: dict) -> str:
    """把判分结果压成一句原因（给表格用，不替代看 JSON）。"""
    stage = result.get("stage")
    if stage == "compile":
        for failure in result.get("failures") or []:
            detail = (failure.get("detail") or "").strip().split("\n")
            line = next((x for x in detail if x.strip()), "")
            return "compile: " + line[:180]
        return "compile: 未知原因"
    failures = result.get("failures") or []
    if failures:
        return "judge: " + json.dumps(failures[0], ensure_ascii=False)[:180]
    for case in result.get("cases") or []:
        if case.get("status") != "pass":
            detail = (case.get("failures") or [{}])[0]
            return "%s: %s" % (case.get("name"), json.dumps(detail, ensure_ascii=False)[:170])
    return ""


def status_of(lang: str, task: str) -> tuple[str, dict | None]:
    """一个 (语言, 任务) 的状态。blocked 优先于「没有入口」。"""
    if lang == EXPRESSIBILITY_LANG and has_blocked(task):
        return "blocked", None
    if not has_entry(lang, task):
        return "missing", None
    result = run_judge(lang, task)
    return ("pass" if result.get("status") == "pass" else "fail"), result


def summarize(rows: list[dict], tasks: list[str], langs: list[str]) -> dict:
    """汇总：每个语言的 pass / fail / blocked / missing 计数。"""
    summary: dict = {"tasks": len(tasks), "languages": {}}
    for lang in langs:
        counts = {"pass": 0, "fail": 0, "blocked": 0, "missing": 0}
        for row in rows:
            cell = row["languages"].get(lang)
            if cell is None:
                continue
            counts[cell["status"]] += 1
        counts["total"] = len(tasks)
        summary["languages"][lang] = counts

    thesis = summary["languages"].get(EXPRESSIBILITY_LANG)
    if thesis:
        # 可表达性：blocked 是「已判定缺口」，fail 是「还没查清」，分开报。
        summary["expressibility"] = {
            "tasks": len(tasks),
            "blocked": thesis["blocked"],
            "fail": thesis["fail"],
            "pass": thesis["pass"],
            "missing": thesis["missing"],
            "blocked_ratio": round(thesis["blocked"] / len(tasks), 4) if tasks else 0.0,
            # §5.5 的降级门槛：> 20% 时判定一律降级为不确定
            "degrades_verdict": thesis["blocked"] / len(tasks) > 0.20 if tasks else False,
        }
    return summary


def print_table(rows: list[dict], langs: list[str], only_fail: bool) -> None:
    header = "%-26s" % "task" + "".join("%-14s" % lang for lang in langs)
    print(header)
    print("-" * len(header))
    for row in rows:
        cells = [row["languages"].get(lang) for lang in langs]
        if only_fail and all(cell and cell["status"] == "pass" for cell in cells):
            continue
        line = "%-26s" % row["task"]
        for cell in cells:
            line += "%-14s" % (cell["status"] if cell else "-")
        print(line)
        for lang, cell in zip(langs, cells):
            if cell and cell["status"] in ("fail", "missing", "blocked") and cell.get("reason"):
                print("    %-12s %s" % (lang, cell["reason"]))


def print_summary(summary: dict) -> None:
    langs = list(summary["languages"])
    print("任务 %d 个" % summary["tasks"])
    print("%-14s %6s %6s %8s %8s" % ("语言", "pass", "fail", "blocked", "missing"))
    print("-" * 48)
    for lang in langs:
        counts = summary["languages"][lang]
        print("%-14s %6d %6d %8d %8d" % (lang, counts["pass"], counts["fail"],
                                         counts["blocked"], counts["missing"]))
    expr = summary.get("expressibility")
    if expr:
        print()
        print("可表达性（thesis）：pass %d / fail %d / blocked %d / missing %d"
              % (expr["pass"], expr["fail"], expr["blocked"], expr["missing"]))
        print("  blocked 占比 %.1f%%（>20%% 时判定降级为不确定：%s）"
              % (expr["blocked_ratio"] * 100.0, "是" if expr["degrades_verdict"] else "否"))


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="参考实现自检（可表达性实测）")
    parser.add_argument("--lang", default=",".join(ALL_LANGS))
    parser.add_argument("--task", default="", help="逗号分隔的任务 id；空 = 全部")
    parser.add_argument("--summary", action="store_true", help="只打汇总表")
    parser.add_argument("--json", action="store_true", help="机器可读")
    parser.add_argument("--only-fail", action="store_true", help="只打印非 pass 的任务")
    parser.add_argument("--timeout", type=float, default=900.0, help="单个 judge 的超时（秒）")
    args = parser.parse_args(argv)

    langs = [x.strip() for x in args.lang.split(",") if x.strip()]
    unknown = [x for x in langs if x not in REF_DIR]
    if unknown:
        print("未知语言：%s（可选 %s）" % (", ".join(unknown), ", ".join(REF_DIR)), file=sys.stderr)
        return 2

    tasks = [x.strip() for x in args.task.split(",") if x.strip()] or task_ids()
    missing_tasks = [t for t in tasks if not (TASKS / t).is_dir()]
    if missing_tasks:
        print("没有这些任务：%s" % ", ".join(missing_tasks), file=sys.stderr)
        return 2

    rows = []
    started = time.perf_counter()
    for task in tasks:
        row: dict = {"task": task, "languages": {}}
        for lang in langs:
            status, result = status_of(lang, task)
            cell: dict = {"status": status}
            if status == "fail" and result is not None:
                cell["reason"] = first_failure(result)
                cell["passed_cases"] = result.get("passed")
                cell["total_cases"] = result.get("total")
                cell["stage"] = result.get("stage")
            elif status == "missing":
                cell["reason"] = "没有参考实现（也没写 BLOCKED.md）"
            elif status == "blocked":
                cell["reason"] = "BLOCKED.md：语言缺口"
            row["languages"][lang] = cell
        rows.append(row)
        if not args.summary and not args.json:
            cells = "".join("%-14s" % row["languages"][lang]["status"] for lang in langs)
            print("%-26s%s" % (task, cells), flush=True)

    summary = summarize(rows, tasks, langs)
    summary["elapsed_sec"] = round(time.perf_counter() - started, 1)

    if args.json:
        json.dump({"summary": summary, "rows": rows}, sys.stdout, ensure_ascii=False, indent=2)
        sys.stdout.write("\n")
    else:
        if args.summary:
            print_table(rows, langs, only_fail=False)
            print()
        print_summary(summary)
        if not args.summary:
            print()
            print("耗时 %.1f 秒" % summary["elapsed_sec"])

    bad = any(
        cell["status"] in ("fail", "missing")
        for row in rows
        for cell in row["languages"].values()
    )
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))