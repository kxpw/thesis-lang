#!/usr/bin/env python3
"""统计：配对 bootstrap 置信区间 + 「thesis 更好 / 没有差别 / 更差」的判定。

输入是 `run_benchmark.py` 写出的 `results.jsonl`，输出是给人看的 JSON。
判定阈值**写死在这里**，与 `specs/benchmark-design.md` §5 的正文一一对应：
改这里必须同时改那份文档，否则 `selftest.py` 会报不一致。

    python stats.py --results results/selftest/results.jsonl
    python stats.py --results results/selftest/results.jsonl --json

配对设计：同一个 (任务, 模型槽位, 重复次数) 上，thesis 的一次通过与对照组的一次
通过配对成一个「差值」，然后在**有配对**的那些组合上做 bootstrap（重采样组合，
不是重采样任务），得到差值的 95% 置信区间。
"""

from __future__ import annotations

import argparse
import json
import math
import random
import statistics
import sys
from pathlib import Path

# ---------------------------------------------------------------- 阈值（写死）

#: 主指标：pass@1 的差值（thesis − 对照组），单位「百分点」。
#: 与 benchmark-design.md §5 的表格逐项对应。
THRESHOLDS = {
    # 判定为「thesis 更好」：差值 95% 置信区间的**下界**严格大于这个数
    "better_lower_bound_pp": 5.0,
    # 判定为「更差」：差值 95% 置信区间的**上界**严格小于这个数
    "worse_upper_bound_pp": 5.0,
    # 「没有差别」：区间跨 0 且宽度不超过这个数（否则是「不确定」）
    "equivalent_max_width_pp": 10.0,
    # 次要门槛：修复轮数的配对差值中位数（thesis − 对照）必须优于这个数才配叫「更好」
    "rounds_median_advantage": 0.0,
    # 配对少于这个数时，任何判定一律降为「不确定」（benchmark-design.md §6.1）
    "min_pairs": 200,
    # bootstrap 次数与置信水平
    "bootstrap": 10000,
    "confidence": 0.95,
    "seed": 20261118,
}

#: 对照组 → 判定时用哪个作为「主对照」（强对照）。
PRIMARY_BASELINE = "python-typed"

#: 每个判定对应的下一步（ROADMAP §3「thesis 没有更好就回头改设计」的具体化）。
NEXT_STEPS = {
    "better": "写进 3.6 的公开结果；进入阶段 4 的筹备（先按 §1.2 第 1、3 条补生态）",
    "equivalent": "回头改设计：先查「example 形态」、「诊断质量」两项，再重跑；不改语言语义",
    "worse": "回头改设计，且**不进阶段 4**：按 benchmark-design.md §5.4 的顺序逐项排查后重跑",
    "inconclusive": "加重复次数 / 加任务，直到区间收窄；不收窄就按「更差」处理",
}


def load(path: Path) -> list[dict]:
    records = []
    with path.open(encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if line:
                records.append(json.loads(line))
    return records


def paired_values(records: list[dict], language: str, baseline: str, metric: str) -> list[float]:
    """按 (task, model_slot, run) 配对，返回 thesis − 对照 的差值列表。"""
    index: dict[tuple, dict[str, dict]] = {}
    for record in records:
        key = (record["task"], record["model_slot"], record["run"])
        index.setdefault(key, {})[record["language"]] = record

    diffs = []
    for key, group in sorted(index.items()):
        if language not in group or baseline not in group:
            continue
        mine = group[language]
        theirs = group[baseline]
        if metric == "pass_at_1":
            diffs.append((100.0 if mine["pass_at_1"] else 0.0) - (100.0 if theirs["pass_at_1"] else 0.0))
        elif metric == "passed":
            diffs.append((100.0 if mine["passed"] else 0.0) - (100.0 if theirs["passed"] else 0.0))
        elif metric == "rounds":
            # 没通过按 MAX_ROUNDS+1 计（比跑满上限还差）：轮数越小越好，所以取「对照 − 自己」
            mine_rounds = mine["rounds_to_pass"] if mine["rounds_to_pass"] is not None else mine["max_rounds"] + 1
            theirs_rounds = theirs["rounds_to_pass"] if theirs["rounds_to_pass"] is not None else theirs["max_rounds"] + 1
            diffs.append(float(theirs_rounds - mine_rounds))
        else:  # pragma: no cover
            raise ValueError("未知指标 %s" % metric)
    return diffs


def bootstrap_ci(values: list[float], rounds: int, confidence: float, seed: int) -> tuple[float, float]:
    """对均值做百分位 bootstrap。样本少于 2 个时区间就是那个点（并在输出里标注）。"""
    if not values:
        return (float("nan"), float("nan"))
    if len(values) == 1:
        return (values[0], values[0])
    rng = random.Random(seed)
    count = len(values)
    means = []
    for _ in range(rounds):
        total = 0.0
        for _ in range(count):
            total += values[rng.randrange(count)]
        means.append(total / count)
    means.sort()
    alpha = (1.0 - confidence) / 2.0
    low = means[max(0, int(math.floor(alpha * rounds)) - 1)]
    high = means[min(rounds - 1, int(math.ceil((1.0 - alpha) * rounds)))]
    return (low, high)


def describe(mean: float, low: float, high: float, pairs: int) -> str:
    if math.isnan(mean):
        return "no_data"
    # 样本不够就什么都不判：区间在 n 小的时候不可信（benchmark-design.md §6.1）
    if pairs < THRESHOLDS["min_pairs"]:
        return "inconclusive"
    if low > THRESHOLDS["better_lower_bound_pp"]:
        verdict = "better"
    elif high < -THRESHOLDS["worse_upper_bound_pp"]:
        verdict = "worse"
    elif low <= 0.0 <= high and (high - low) <= THRESHOLDS["equivalent_max_width_pp"]:
        verdict = "equivalent"
    else:
        verdict = "inconclusive"
    return verdict


def group_mean(records: list[dict], language: str, metric: str) -> float:
    values = []
    for record in records:
        if record["language"] != language:
            continue
        if metric == "pass_at_1":
            values.append(1.0 if record["pass_at_1"] else 0.0)
        elif metric == "passed":
            values.append(1.0 if record["passed"] else 0.0)
        elif metric == "rounds":
            values.append(record["rounds_to_pass"] if record["rounds_to_pass"] is not None
                          else record["max_rounds"] + 1)
    return statistics.fmean(values) if values else float("nan")


def summarize(results_path: Path | str, langs: list[str] | None = None,
              slots: list[str] | None = None) -> dict:
    records = load(Path(results_path))
    langs = langs or sorted({r["language"] for r in records})
    slots = slots or sorted({r["model_slot"] for r in records})

    summary: dict = {
        "thresholds": THRESHOLDS,
        "next_steps": NEXT_STEPS,
        "record_count": len(records),
        "languages": {},
        "comparisons": [],
    }

    # 1. 每个语言自己的均值与区间（区间是「以组合为单位的 pass@1 均值」）
    for lang in langs:
        rng = random.Random(THRESHOLDS["seed"])
        per_combo = {}
        for record in records:
            if record["language"] != lang:
                continue
            per_combo.setdefault((record["task"], record["model_slot"], record["run"]), []).append(
                1.0 if record["pass_at_1"] else 0.0
            )
        values = [statistics.fmean(v) * 100.0 for v in per_combo.values()] if per_combo else []
        low, high = bootstrap_ci(values, THRESHOLDS["bootstrap"], THRESHOLDS["confidence"], rng.randrange(1 << 30))
        summary["languages"][lang] = {
            "combos": len(values),
            "pass_at_1_mean": round(group_mean(records, lang, "pass_at_1") * 100.0, 2),
            "passed_mean": round(group_mean(records, lang, "passed") * 100.0, 2),
            "rounds_mean": round(group_mean(records, lang, "rounds"), 3),
            "pass_at_1_ci95": [round(low, 2), round(high, 2)],
            "compile_sec_mean": round(statistics.fmean(
                [r["compile_sec"] or 0.0 for r in records if r["language"] == lang]) or 0.0, 3),
            "run_sec_mean": round(statistics.fmean(
                [r["run_sec"] or 0.0 for r in records if r["language"] == lang]) or 0.0, 3),
        }

    # 2. 配对比较：thesis 对每个对照组
    if "thesis" in langs:
        for baseline in langs:
            if baseline == "thesis":
                continue
            for metric in ("pass_at_1", "passed", "rounds"):
                diffs = paired_values(records, "thesis", baseline, metric)
                mean = statistics.fmean(diffs) if diffs else float("nan")
                low, high = bootstrap_ci(diffs, THRESHOLDS["bootstrap"], THRESHOLDS["confidence"],
                                         THRESHOLDS["seed"] + len(diffs))
                entry = {
                    "metric": metric,
                    "against": baseline,
                    "pairs": len(diffs),
                    "mean_diff": round(mean, 3) if diffs else None,
                    "ci95": [round(low, 3), round(high, 3)] if diffs else None,
                }
                if metric == "rounds":
                    entry["median_diff"] = round(statistics.median(diffs), 3) if diffs else None
                    entry["verdict"] = "not_applicable"
                else:
                    entry["verdict"] = describe(mean, low, high, len(diffs)) if diffs else "no_data"
                summary["comparisons"].append(entry)

    # 3. 对外的一句话结论：对**主对照**的 pass@1 判定 + 轮数门槛
    summary["verdicts"] = {}
    for baseline in langs:
        if baseline == "thesis":
            continue
        pass_entry = next((c for c in summary["comparisons"]
                           if c["against"] == baseline and c["metric"] == "pass_at_1"), None)
        rounds_entry = next((c for c in summary["comparisons"]
                             if c["against"] == baseline and c["metric"] == "rounds"), None)
        verdict = pass_entry["verdict"] if pass_entry else "no_data"
        if verdict == "better" and rounds_entry and rounds_entry.get("median_diff") is not None:
            if rounds_entry["median_diff"] > THRESHOLDS["rounds_median_advantage"]:
                verdict = "better"
            else:
                verdict = "inconclusive"
        summary["verdicts"][baseline] = {
            "verdict": verdict,
            "next_step": NEXT_STEPS.get(verdict, NEXT_STEPS["inconclusive"]),
            "primary": baseline == PRIMARY_BASELINE,
        }
    return summary


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="从 results.jsonl 算判定")
    parser.add_argument("--results", required=True)
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--langs", default="")
    parser.add_argument("--slots", default="")
    args = parser.parse_args(argv)

    summary = summarize(
        args.results,
        langs=[x.strip() for x in args.langs.split(",") if x.strip()] or None,
        slots=[x.strip() for x in args.slots.split(",") if x.strip()] or None,
    )
    if args.json:
        json.dump(summary, sys.stdout, ensure_ascii=False, indent=2)
        sys.stdout.write("\n")
        return 0

    print("记录 %d 条（%d 个语言）" % (summary["record_count"], len(summary["languages"])))
    for lang, info in summary["languages"].items():
        print("  %-14s pass@1 %6.2f%%  CI95 [%6.2f, %6.2f]  通过(含修复) %6.2f%%  平均轮数 %.2f"
              % (lang, info["pass_at_1_mean"], info["pass_at_1_ci95"][0], info["pass_at_1_ci95"][1],
                 info["passed_mean"], info["rounds_mean"]))
    for entry in summary["comparisons"]:
        if entry["metric"] == "rounds":
            print("  配对 %-12s 轮数差中位数 %s（%d 对）"
                  % (entry["against"], entry.get("median_diff"), entry["pairs"]))
            continue
        print("  配对 %-12s %-9s 差 %6.2f   CI95 [%6.2f, %6.2f]  → %s"
              % (entry["against"], entry["metric"], entry["mean_diff"] or 0.0,
                 entry["ci95"][0] if entry["ci95"] else 0.0,
                 entry["ci95"][1] if entry["ci95"] else 0.0,
                 entry["verdict"]))
    for baseline, verdict in summary["verdicts"].items():
        print("判定（对 %s%s）：%s → %s"
              % (baseline, "，主对照" if verdict["primary"] else "",
                 verdict["verdict"], verdict["next_step"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
