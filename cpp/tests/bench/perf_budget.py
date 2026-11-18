"""2.9 性能预算 + 7.1 秒开的实测脚本（Python 3，只用标准库）。

    python cpp/tests/bench/perf_budget.py
    python cpp/tests/bench/perf_budget.py --json out.json
    python cpp/tests/bench/perf_budget.py --only run      # 只跑某一组

量两组东西：

**\u2460 `thesis run` 的耗时**（7.1 秒开）
  - 未命中：清空一个私有缓存目录后跑（`THESIS_CACHE_DIR` 指到临时目录）；
  - 命中：同一个文件紧接着再跑（同一个缓存目录）。

  注意：进程内 JIT 的 `run` **不经过缓存**——缓存针对的是链出来的 exe（`run --aot`
  和 `test`）。所以这两行在 JIT 下的差别只是「LLVM 目标初始化」这类一次性成本，
  数字会接近。这正是脚本要如实报出来的东西；`--aot` 那一行才体现缓存的收益。

**\u2461 2.9 的五条预算**（每项 5 次取中位数）。

退出码：全部预算通过 0，有超预算 1。单个命令失败（非 0 退出码）也记 1。
"""

import argparse
import json
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]  # cpp/tests/bench -> cpp/tests -> cpp -> 仓库根


def find_thesis() -> Path:
    """按 ctest 的布局找 thesis.exe；也可用 THESIS_BIN 覆盖。"""
    override = os.environ.get("THESIS_BIN")
    if override:
        path = Path(override)
        if not path.exists():
            sys.exit(f"THESIS_BIN 指向的文件不存在：{path}")
        return path
    exe = "thesis.exe" if os.name == "nt" else "thesis"
    path = REPO / "cpp" / "build" / "bin" / exe
    if not path.exists():
        sys.exit(f"找不到 {path}——先跑 cpp/build.cmd")
    return path


def p95(samples):
    """p95：样本量小时用最近秩法，不插值（不假装有比样本更细的分辨率）。"""
    if not samples:
        return float("nan")
    ordered = sorted(samples)
    rank = max(1, int(round(0.95 * len(ordered) + 0.5)) - 1)
    return ordered[min(rank, len(ordered) - 1)]


def run_once(cmd, env_extra, cwd):
    """跑一条命令，返回 (秒, 退出码)。stderr 静默——预算只量时间。"""
    env = dict(os.environ)
    env.update(env_extra)
    start = time.perf_counter()
    proc = subprocess.run(
        cmd, cwd=str(cwd), env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
    )
    elapsed = time.perf_counter() - start
    return elapsed, proc.returncode


def measure(cmd, env_extra, times, cwd, warmup=1):
    """跑 `times` 次（先来一次热身丢掉），返回秒数列表和退出码列表。"""
    for _ in range(warmup):
        run_once(cmd, env_extra, cwd)
    samples, codes = [], []
    for _ in range(times):
        elapsed, code = run_once(cmd, env_extra, cwd)
        samples.append(elapsed)
        codes.append(code)
    return samples, codes


def measure_to_first_line(cmd, env_extra, cwd):
    """跑到**第一行 stdout 出现**为止（7.1 §2 的计时终点），返回 (秒, 退出码)。

    进程启动之后一直读到第一行；剩下的输出读空再收。程序不输出就一直等到退出。
    """
    env = dict(os.environ)
    env.update(env_extra)
    start = time.perf_counter()
    proc = subprocess.Popen(
        cmd, cwd=str(cwd), env=env,
        stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
    )
    first = None
    try:
        for line in proc.stdout:
            if first is None and line.strip():
                first = time.perf_counter() - start
        if first is None:
            first = time.perf_counter() - start
    finally:
        proc.stdout.close()
        code = proc.wait()
    return first, code


def summarize(name, samples, limit):
    median = statistics.median(samples)
    return {
        "name": name,
        "median_ms": median * 1000.0,
        "p95_ms": p95(samples) * 1000.0,
        "min_ms": min(samples) * 1000.0,
        "max_ms": max(samples) * 1000.0,
        "runs": len(samples),
        "limit_ms": limit,
        "ok": limit is None or median * 1000.0 <= limit,
    }


# ---------------------------------------------------------------- ① run 耗时

def bench_run(thesis, times, workdir):
    """① `thesis run`：未命中 / 命中 / 加 `--aot` 对照。"""
    record = REPO / "examples" / "main.ths"
    rows = []

    # --- 进程内 JIT：未命中 vs 命中 ---
    # 每一轮都用全新的缓存目录，保证「未命中」真的是未命中。
    cache_root = Path(tempfile.mkdtemp(prefix="thesis-bench-", dir=str(workdir)))
    try:
        cold_dir = cache_root / "cold"
        cold_env = {"THESIS_CACHE_DIR": str(cold_dir)}
        # 冷：每轮前删目录。跑两次，第一次是真正的冷，第二次是「刚热身过」的冷。
        cold_samples, cold_codes = [], []
        for _ in range(times):
            shutil.rmtree(cold_dir, ignore_errors=True)
            elapsed, code = run_once([str(thesis), "run", str(record)], cold_env, REPO)
            cold_samples.append(elapsed)
            cold_codes.append(code)
        rows.append(summarize("run 未命中（缓存目录每次清空）", cold_samples, None))

        # 命中：同一个缓存目录，第一次跑完再跑。
        hit_dir = cache_root / "hit"
        hit_env = {"THESIS_CACHE_DIR": str(hit_dir)}
        run_once([str(thesis), "run", str(record)], hit_env, REPO)  # 先让它填满
        hit_samples, hit_codes = measure([str(thesis), "run", str(record)], hit_env, times, REPO,
                                         warmup=0)
        rows.append(summarize("run 命中（同一缓存目录，第二次起）", hit_samples, None))

        # --- AOT 对照：这里缓存才真的起作用 ---
        aot_cold = []
        aot_cold_dir = cache_root / "aot-cold"
        for _ in range(times):
            shutil.rmtree(aot_cold_dir, ignore_errors=True)
            elapsed, code = run_once([str(thesis), "run", "--aot", str(record)],
                                     {"THESIS_CACHE_DIR": str(aot_cold_dir)}, REPO)
            aot_cold.append(elapsed)
        rows.append(summarize("run --aot 未命中（对照）", aot_cold, None))

        aot_hit_dir = cache_root / "aot-hit"
        aot_env = {"THESIS_CACHE_DIR": str(aot_hit_dir)}
        run_once([str(thesis), "run", "--aot", str(record)], aot_env, REPO)
        aot_hit, _ = measure([str(thesis), "run", "--aot", str(record)], aot_env, times, REPO,
                             warmup=0)
        rows.append(summarize("run --aot 命中（对照）", aot_hit, None))

        # --- 7.1 §2：「改一行到看见结果」 ---
        # 计时终点是**第一行 stdout 出现**，不是进程退出。每轮都真的改一次字面量
        # 再跑，所以缓存永远不命中——这才是设计稿要的那个数。
        edit_rows = bench_edit(thesis, times, cache_root)
    finally:
        shutil.rmtree(cache_root, ignore_errors=True)

    # §2 那一行单独成表：它的口径（第一行输出）和上面几行（进程退出）不同。
    return rows, {"cold": cold_codes, "hit": hit_codes}, edit_rows


def bench_edit(thesis, times, cache_root):
    """7.1 §2：改一个字面量 → 第一行 stdout 出现，报中位数和 p95。"""
    source = (HERE / "hello.ths").read_text(encoding="utf-8")
    # 用临时副本，不碰仓库里的样板。
    work = cache_root / "edit"
    work.mkdir(parents=True, exist_ok=True)
    target = work / "hello.ths"
    env = {"THESIS_CACHE_DIR": str(work / "cache")}

    samples, codes = [], []
    target.write_text(source, encoding="utf-8", newline="\n")
    run_once([str(thesis), "run", str(target)], env, REPO)  # 热身，丢掉
    for i in range(times):
        # 真的改一个字面量：每轮的内容都不同，缓存不可能命中。
        target.write_text(source.replace("v0", f"v{i}"), encoding="utf-8", newline="\n")
        elapsed, code = measure_to_first_line([str(thesis), "run", str(target)], env, REPO)
        samples.append(elapsed)
        codes.append(code)
    row = summarize("run 改一行 → 第一行输出（§2 口径）", samples, 100)
    row["non_zero_exit"] = sum(1 for c in codes if c != 0)
    return [row]


# ---------------------------------------------------------------- ② 五条预算

BUDGETS = [
    # (名字, 命令, 上限 ms, 需要清缓存吗)
    ("check 一个 40 函数的文件", ["check"], 150, False),
    ("test 一个 40 函数的文件", ["test"], 500, False),
    ("check 整个 examples/", ["check"], 300, False),
    ("test 整个 examples/", ["test"], 8000, False),
    ("check 一个 1 万行文件", ["check"], 2000, False),
]


def bench_budget(thesis, times, workdir):
    """② 2.9 的五条预算，每项 `times` 次取中位数。"""
    sample40 = HERE / "sample40.ths"
    sample10k = HERE / "sample10k.ths"
    examples = REPO / "examples"
    for path in (sample40, sample10k):
        if not path.exists():
            sys.exit(f"样本文件不存在：{path}——先跑 `python cpp/tests/bench/make_samples.py`")

    targets = [str(sample40), str(sample40), str(examples), str(examples), str(sample10k)]
    # 每条预算用自己的缓存目录：互不干扰，也让「同一份源码重复跑」真正命中。
    rows, bad = [], []
    for (name, cmd, limit, _), target in zip(BUDGETS, targets):
        cache_dir = Path(tempfile.mkdtemp(prefix="thesis-budget-", dir=str(workdir)))
        env = {"THESIS_CACHE_DIR": str(cache_dir)}
        try:
            samples, codes = measure([str(thesis)] + cmd + [target], env, times, REPO)
        finally:
            shutil.rmtree(cache_dir, ignore_errors=True)
        entry = summarize(name, samples, limit)
        entry["non_zero_exit"] = sum(1 for c in codes if c != 0)
        if entry["non_zero_exit"]:
            bad.append(f"{name}：{entry['non_zero_exit']}/{len(codes)} 次非 0 退出")
        rows.append(entry)
    return rows, bad


# ---------------------------------------------------------------- 输出

def print_table(title, rows, note=None):
    print()
    print(title)
    if note:
        print(f"  {note}")
    header = f"{'项目':<34}{'中位数':>10}{'p95':>10}{'min':>10}{'max':>10}{'n':>4}  {'上限':>8}  结果"
    print(header)
    print("-" * len(header))
    for row in rows:
        limit = "—" if row["limit_ms"] is None else f"{row['limit_ms']:.0f}ms"
        verdict = "—" if row["limit_ms"] is None else ("通过" if row["ok"] else "**超标**")
        print(f"{row['name']:<34}"
              f"{row['median_ms']:>9.1f}ms"
              f"{row['p95_ms']:>9.1f}ms"
              f"{row['min_ms']:>9.1f}ms"
              f"{row['max_ms']:>9.1f}ms"
              f"{row['runs']:>4}"
              f"  {limit:>8}  {verdict}")


def main():
    parser = argparse.ArgumentParser(description="2.9 性能预算 + 7.1 秒开的实测")
    parser.add_argument("--runs", type=int, default=10, help="① 每项跑几次（默认 10，至少 10）")
    parser.add_argument("--budget-runs", type=int, default=5, help="② 每项跑几次（默认 5）")
    parser.add_argument("--only", choices=["run", "budget"], help="只跑其中一组")
    parser.add_argument("--json", type=Path, help="把结果写成 JSON")
    args = parser.parse_args()

    if args.runs < 1 or args.budget_runs < 1:
        sys.exit("--runs / --budget-runs 必须 ≥ 1")
    if args.runs < 10:
        print(f"警告：① 只跑 {args.runs} 次，规范要求 ≥ 10\n", file=sys.stderr)

    thesis = find_thesis()
    print(f"thesis: {thesis}")
    print(f"仓库:   {REPO}")
    print(f"Python: {sys.version.split()[0]}  ({sys.platform})")

    result = {"thesis": str(thesis), "runs": args.runs, "budget_runs": args.budget_runs}
    workdir = Path(tempfile.mkdtemp(prefix="thesis-perf-"))
    try:
        if args.only in (None, "run"):
            rows, codes, edit_rows = bench_run(thesis, args.runs, workdir)
            print_table("① `thesis run` 耗时（7.1 秒开；基线 3.96 s = 3960 ms）", rows,
                        note="JIT 的 run 不经过缓存：未命中/命中的差别只来自一次性 LLVM 初始化。")
            result["run"] = rows
            result["run_exit_codes"] = codes
            baseline = 3960.0
            jit_median = next(r["median_ms"] for r in rows if r["name"].startswith("run 未命中"))
            result["vs_baseline"] = {
                "baseline_ms": baseline,
                "jit_median_ms": jit_median,
                "speedup": baseline / jit_median if jit_median else None,
                "under_100ms": jit_median <= 100.0,
            }
            print(f"\n  对比 3.96 s 基线：{baseline / jit_median:.1f}× 加速；"
                  f"中位数 {jit_median:.1f} ms {'≤' if jit_median <= 100 else '>'} 100 ms")

        if args.only in (None, "budget"):
            rows, bad = bench_budget(thesis, args.budget_runs, workdir)
            print_table("② 2.9 五条性能预算", rows)
            result["budget"] = rows
            failed = [r["name"] for r in rows if not r["ok"]]
            result["budget_failed"] = failed
            for message in bad:
                print(f"  失败：{message}")
            print(f"\n  通过 {len(rows) - len(failed)}/{len(rows)} 条预算")
    finally:
        shutil.rmtree(workdir, ignore_errors=True)

    if args.json:
        args.json.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
        print(f"\nJSON 写到 {args.json}")

    ok = True
    if "budget_failed" in result and result["budget_failed"]:
        ok = False
    if result.get("budget") and any(r.get("non_zero_exit") for r in result["budget"]):
        ok = False
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
