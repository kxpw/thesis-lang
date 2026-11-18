#!/usr/bin/env python3
"""基准流水线：任务 × 语言 × 模型槽位 × 重复次数 → `results.jsonl` + `summary.json`。

设计见 `specs/benchmark-design.md`。这里只说**跑起来**要什么：

* 每个组合做一次「首轮提交」+ 至多 `--max-rounds` 次修复轮；
* 一次提交 = 一个 agent 调用（`--agent-cmd` 模板）+ 一次判分（`judge.py`）；
* 判分失败就把**隐藏测试的输出**喂回给 agent 再要一版，直到通过或轮数用完；
* 结果一行一个组合，`summary.json` 带每指标的均值与 95% 置信区间。

`--agent-cmd` 的模板变量：

| 变量 | 含义 |
|---|---|
| `{prompt_file}` | 这次要交给模型的提示词文件（含 task.md、语言说明、上一轮的失败输出） |
| `{workdir}` | agent 产出实现的目录（判分器会把它当「实现目录」） |
| `{task}` | 任务 id |
| `{lang}` | 语言（thesis / python / python-typed / go） |
| `{run}` | 这是第几次重复（0 起） |
| `{round}` | 第几轮（0 = 首轮） |

离线桩：`--agent-cmd echo-stub`（或 `echo-stub-fail`）走 `agent_stub.py`，
不调任何模型，把「参考实现」当作模型的产出 —— 用来验证整条管道。

    python run_benchmark.py --tasks all --lang thesis,python --runs 1 \\
        --slots provider_a_fast,provider_b_strong --out results/selftest --agent-cmd echo-stub
"""

from __future__ import annotations

import argparse
import json
import os
import shlex
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
BENCH = HERE.parent
TASKS_DIR = BENCH / "tasks"
REFERENCE = BENCH / "reference"
REPO = BENCH.parent.parent

# 修复轮上限：写死。超过就算失败，且「失败」在统计里按 0 通过、轮数记 MAX_ROUNDS。
MAX_ROUNDS = 5

# 语言 → 参考实现目录名
REF_DIR = {"thesis": "thesis", "python": "python", "python-typed": "python_typed", "go": "go"}

# 语言 → 给模型看的语言说明文件（相对仓库根）
LANG_DOC = {
    "thesis": "docs/AGENT-ONE-PAGER.md",
    "python": "specs/benchmark/prompts/python.md",
    "python-typed": "specs/benchmark/prompts/python-typed.md",
    "go": "specs/benchmark/prompts/go.md",
}

# 语言 → 交叉跑时判分器要用的 lang 名（与 adapters/ 的文件名一致）
JUDGE_LANG = {"thesis": "thesis", "python": "python", "python-typed": "python-typed", "go": "go"}

# 语言 → 入口文件名（写进提示词，告诉模型交什么形状的东西）
ENTRY_NAME = {"thesis": "main.ths（`fn main`）", "python": "main.py", "python-typed": "main.py", "go": "main.go"}


# ---------------------------------------------------------------- 任务与提示词


def task_list(pattern: str) -> list[Path]:
    if pattern in ("", "all"):
        return sorted(p for p in TASKS_DIR.iterdir() if p.is_dir())
    selected = []
    for item in pattern.split(","):
        item = item.strip()
        if not item:
            continue
        matches = sorted(TASKS_DIR.glob(item))
        selected.extend(p for p in matches if p.is_dir())
    return selected


def build_prompt(task_dir: Path, lang: str, round_index: int, failure_text: str) -> str:
    meta = json.loads((task_dir / "meta.json").read_text(encoding="utf-8"))
    task_md = (task_dir / "task.md").read_text(encoding="utf-8")
    doc_path = REPO / LANG_DOC[lang]
    doc = doc_path.read_text(encoding="utf-8") if doc_path.is_file() else "（这一组的语言说明缺失）"

    parts = [
        "# 你要写一个程序",
        "",
        "你在做一道命令行 / 数据处理题目。题目完全由下面的 `task.md` 定义。",
        "判分在一个干净的工作目录里跑你的程序：工作目录里已经铺好了 `fixtures/` 里的文件，",
        "程序通过标准输入、命令行参数、以及工作目录里的文件拿输入，用标准输出、退出码和",
        "写出来的文件交结果。**只按题目正文写，不要猜隐藏测试。**",
        "",
        "## 交付形状",
        "",
        "- 实现写在 `%s`，放在工作目录的**根**下（可以是单文件）。" % ENTRY_NAME[lang],
        "- 不要改、不要删 `fixtures/` 里的输入文件。",
        "",
        "## 题目",
        "",
        task_md,
        "",
        "## 你用的语言",
        "",
        doc,
        "",
    ]
    if round_index > 0 and failure_text:
        parts += [
            "## 上一版的失败信息",
            "",
            "这是判分器的原样输出（隐藏测试的失败项）。按它修，不要重写全部：",
            "",
            "```text",
            failure_text.strip()[:12000],
            "```",
            "",
        ]
    return "\n".join(parts)


# ---------------------------------------------------------------- agent 调用


def resolve_agent_cmd(template: str) -> tuple[list[str], str | None]:
    """把 `--agent-cmd` 变成 argv 前缀。

    `echo-stub` / `echo-stub-fail` 是内置离线桩；别的模板原样按 shell 规则切词，
    `{prompt_file}` 等占位符在调用时替换。
    """
    if template in ("echo-stub", "echo-stub-fail"):
        return [sys.executable, str(HERE / "agent_stub.py"), "--mode", template], template
    return shlex.split(template, posix=(os.name != "nt")), "external"


def call_agent(cmd: list[str], kind: str | None, ctx: dict, reference: Path | None) -> tuple[int, str]:
    argv = []
    for part in cmd:
        argv.append(
            part.format(**{k: str(v) for k, v in ctx.items()})
            if "{" in part
            else part
        )
    env = dict(os.environ)
    env["BENCH_TASK"] = ctx["task"]
    if kind and kind.startswith("echo-stub") and reference is not None:
        argv += ["--reference", str(reference), "--lang", ctx["lang"], "--task", ctx["task"], "--round", str(ctx["round"])]
    proc = subprocess.run(argv, capture_output=True, text=True, encoding="utf-8", errors="replace", env=env)
    output = (proc.stdout or "") + (proc.stderr or "")
    return proc.returncode, output


# ---------------------------------------------------------------- 一个组合


def judge(task_dir: Path, impl_dir: Path, lang: str) -> dict:
    cmd = [
        sys.executable,
        "-B",
        str(HERE / "judge.py"),
        "--task",
        str(task_dir),
        "--lang",
        JUDGE_LANG[lang],
        "--impl",
        str(impl_dir),
        "--json",
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    try:
        return json.loads(proc.stdout)
    except json.JSONDecodeError:
        return {
            "task": task_dir.name,
            "language": lang,
            "status": "fail",
            "stage": "judge_crash",
            "failures": [{"kind": "judge_crash", "detail": (proc.stdout or "")[-2000:] + (proc.stderr or "")[-2000:]}],
        }


def failures_text(result: dict) -> str:
    lines = []
    for case in result.get("cases") or []:
        if case.get("status") == "pass":
            continue
        lines.append("FAIL %s" % case.get("name"))
        for failure in case.get("failures") or []:
            lines.append("  " + json.dumps(failure, ensure_ascii=False))
    if not lines:
        for failure in result.get("failures") or []:
            lines.append(json.dumps(failure, ensure_ascii=False)[:4000])
    return "\n".join(lines)


def run_one(
    task_dir: Path,
    lang: str,
    slot: str,
    run_index: int,
    out_root: Path,
    agent_cmd: list[str],
    agent_kind: str | None,
    keep_work: bool,
) -> dict:
    meta = json.loads((task_dir / "meta.json").read_text(encoding="utf-8"))
    workdir = out_root / "work" / task_dir.name / ("%s-run%d" % (lang, run_index))
    if workdir.exists():
        shutil.rmtree(workdir)
    workdir.mkdir(parents=True)

    reference = REFERENCE / REF_DIR[lang] / task_dir.name
    if not reference.is_dir():
        reference = None

    prompts = out_root / "prompts"
    prompts.mkdir(parents=True, exist_ok=True)

    rounds = 0
    result: dict = {}
    records = []
    started = time.perf_counter()
    failure_text = ""
    for round_index in range(MAX_ROUNDS + 1):
        prompt_path = prompts / ("%s.%s.%s.run%d.round%d.md" % (task_dir.name, lang, slot, run_index, round_index))
        prompt_path.write_text(build_prompt(task_dir, lang, round_index, failure_text), encoding="utf-8")
        ctx = {
            "prompt_file": prompt_path,
            "workdir": workdir,
            "task": task_dir.name,
            "lang": lang,
            "run": run_index,
            "round": round_index,
        }
        code, agent_output = call_agent(agent_cmd, agent_kind, ctx, reference)
        records.append({"round": round_index, "agent_exit": code, "agent_output": agent_output[-3000:]})
        result = judge(task_dir, workdir, lang)
        if result.get("status") == "pass":
            rounds = round_index
            break
        failure_text = failures_text(result)
        if round_index == MAX_ROUNDS:
            rounds = MAX_ROUNDS
    elapsed = time.perf_counter() - started

    record = {
        "task": task_dir.name,
        "language": lang,
        "model_slot": slot,
        "run": run_index,
        "difficulty": meta.get("difficulty"),
        "domains": meta.get("domains"),
        "max_rounds": MAX_ROUNDS,
        "passed": result.get("status") == "pass",
        "pass_at_1": result.get("status") == "pass" and rounds == 0,
        "rounds_to_pass": rounds if result.get("status") == "pass" else None,
        "gave_up": result.get("status") != "pass",
        "passed_cases": result.get("passed"),
        "total_cases": result.get("total"),
        "compile_sec": result.get("compile_sec"),
        "run_sec": result.get("run_sec"),
        "wall_sec": round(elapsed, 3),
        "judge_stage": result.get("stage"),
        "rounds": records,
    }
    if not keep_work:
        shutil.rmtree(workdir, ignore_errors=True)
    return record


# ---------------------------------------------------------------- 入口


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="跑基准：任务 × 语言 × 模型槽位")
    parser.add_argument("--tasks", default="all", help="all 或逗号分隔的任务 id / glob")
    parser.add_argument("--lang", default="thesis,python,python-typed,go")
    parser.add_argument("--slots", default="provider_a_fast,provider_a_strong,provider_b_fast,provider_b_strong",
                        help="模型槽位（角色），真实模型映射在 benchmark.config.json 里")
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--out", required=True)
    parser.add_argument("--agent-cmd", default="echo-stub",
                        help="调用模型的命令模板；内置 echo-stub / echo-stub-fail")
    parser.add_argument("--keep-work", action="store_true")
    parser.add_argument("--run-id", default="")
    args = parser.parse_args(argv)

    out_root = Path(args.out)
    if not out_root.is_absolute():
        out_root = HERE / out_root
    out_root.mkdir(parents=True, exist_ok=True)
    run_id = args.run_id or time.strftime("%Y%m%d-%H%M%S")

    tasks = task_list(args.tasks)
    if not tasks:
        print("没有匹配的任务：%s" % args.tasks, file=sys.stderr)
        return 2
    langs = [x.strip() for x in args.lang.split(",") if x.strip()]
    slots = [x.strip() for x in args.slots.split(",") if x.strip()]
    agent_cmd, agent_kind = resolve_agent_cmd(args.agent_cmd)

    results_path = out_root / "results.jsonl"
    started = time.perf_counter()
    count = 0
    with results_path.open("w", encoding="utf-8", newline="\n") as handle:
        for slot in slots:
            for lang in langs:
                for run_index in range(args.runs):
                    for task_dir in tasks:
                        record = run_one(task_dir, lang, slot, run_index, out_root,
                                         agent_cmd, agent_kind, args.keep_work)
                        record["run_id"] = run_id
                        handle.write(json.dumps(record, ensure_ascii=False) + "\n")
                        handle.flush()
                        count += 1
                        status = "pass" if record["passed"] else "FAIL"
                        print("[%s] %-24s %-12s %-18s run%d rounds=%s (%s)"
                              % status, record["task"], lang, slot, run_index,
                              record["rounds_to_pass"], record["wall_sec"])

    elapsed = time.perf_counter() - started
    import stats  # 同目录

    summary = stats.summarize(results_path, langs=langs, slots=slots)
    summary["run_id"] = run_id
    summary["elapsed_sec"] = round(elapsed, 1)
    summary["agent_cmd"] = args.agent_cmd
    summary["max_rounds"] = MAX_ROUNDS
    summary["task_count"] = len(tasks)
    summary["runs"] = args.runs
    (out_root / "summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    print("写出 %d 条结果 → %s（耗时 %.1f 秒）" % (count, results_path, elapsed))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
