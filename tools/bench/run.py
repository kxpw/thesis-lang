#!/usr/bin/env python3
"""thesis 性能基线运行器（路线图 5.3）。

固定基准集，每个基准的各语言实现使用**同一种算法**。
默认运行 thesis / Go / Python；Rust 和独立的 Map、Set 基准需显式选择。
输入由本脚本用固定种子生成，各语言读同一份文件；不碰网络，没有随机输出。

计时口径：
  - thesis 用 `thesis build` 的 AOT 产物，**不用** `thesis run`（后者含编译）。
  - Go 和 Rust 用 `go build` / `rustc -O` 后的二进制；Python 用解释器直接跑脚本。
  - 进程启动单独列为 `hello` 基准；其余基准的绝对时间同样包含进程启动，
    因为各语言都按「启动进程、算完、退出」测量。短基准的启动底噪在
    specs/perf/README.md 里单独说明。
  - 每个基准先按语言交替预热，再按语言交替采样，取中位数。

用法：
  python tools/bench/run.py
  python tools/bench/run.py --only hello,int_loop --langs thesis,go
  python tools/bench/run.py --only list_append,map_set,map_put,set_add --langs thesis,go,python,rust
  python tools/bench/run.py --compare specs/perf/baseline-2026-11-19.json
  python tools/bench/run.py --compare old.json --explain "Map 改成哈希索引，先接受这次抖动"
"""

from __future__ import annotations

import argparse
import datetime as _dt
import hashlib
import json
import os
import platform
import random
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BENCH = ROOT / "tools" / "bench"
CASES_DIR = BENCH / "cases"
BUILD_DIR = BENCH / "build"
DATA_DIR = BUILD_DIR / "data"
BIN_DIR = BUILD_DIR / "bin"

SEED = 20261119
CSV_ROWS = 20000
JSON_ELEMENTS = 20000

# 每个基准的固定负载。`input` 是 run.py 生成的确定性输入文件（没有就是空）。
CASES = [
    {
        "name": "hello",
        "kind": "startup",
        "workload": "进程启动 + 打印一行",
        "input": None,
    },
    {
        "name": "int_loop",
        "kind": "compute",
        "workload": "5,000,000 次整数取模累加",
        "input": None,
    },
    {
        "name": "recursion",
        "kind": "compute",
        "workload": "fib(30) × 3（朴素递归）",
        "input": None,
    },
    {
        "name": "list_append",
        "kind": "compute",
        "workload": "List 追加 1,000,000 个整数后求和",
        "input": None,
    },
    {
        "name": "map_set",
        "kind": "compute",
        "workload": "Map/Set 各写入 10,000 次（5,000 个键）",
        "input": None,
    },
    {
        "name": "text_ops",
        "kind": "compute",
        "workload": "20,000 行 split/join/查找",
        "input": None,
    },
    {
        "name": "json_parse",
        "kind": "compute",
        "workload": "解析 20,000 个元素的平铺 JSON 数组",
        "input": "json_parse.json",
    },
    {
        "name": "csv_agg",
        "kind": "compute",
        "workload": "聚合 20,000 行 CSV（id / value）",
        "input": "csv_agg.csv",
    },
]

EXTRA_CASES = [
    {
        "name": "map_put",
        "kind": "compute",
        "workload": "Map 写入 10,000 次（5,000 个键），再按值求和",
        "input": None,
    },
    {
        "name": "set_add",
        "kind": "compute",
        "workload": "Set 写入 10,000 次（5,000 个键），再取大小",
        "input": None,
    },
]
DEFAULT_LANGS = ("thesis", "go", "python")
LANGS = (*DEFAULT_LANGS, "rust")
RUST_CASES = {"list_append", "map_set", "map_put", "set_add"}
DEFAULT_THESIS = ROOT / "cpp" / "build" / "bin" / "thesis.exe"
if os.name != "nt":
    DEFAULT_THESIS = ROOT / "cpp" / "build" / "bin" / "thesis"


class BenchError(RuntimeError):
    pass


def log(message: str) -> None:
    print(message, file=sys.stderr, flush=True)


def sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run(cmd: list[str], cwd: Path | None = None, capture: bool = True) -> subprocess.CompletedProcess:
    return subprocess.run(
        cmd,
        cwd=str(cwd or ROOT),
        stdout=subprocess.PIPE if capture else subprocess.DEVNULL,
        stderr=subprocess.PIPE if capture else subprocess.DEVNULL,
        text=True,
        encoding="utf-8",
        errors="replace",
    )


def tool_version(cmd: list[str]) -> str:
    try:
        result = run(cmd)
    except OSError:
        return "unavailable"
    line = (result.stdout or result.stderr or "").strip().splitlines()
    return line[0].strip() if line else "unknown"


def git_state() -> dict:
    commit = run(["git", "rev-parse", "HEAD"])
    status = run(["git", "status", "--porcelain"])
    return {
        "commit": (commit.stdout or "").strip() if commit.returncode == 0 else "unknown",
        "dirty": bool((status.stdout or "").strip()) if status.returncode == 0 else None,
    }


def machine_info(thesis: Path, langs: list[str]) -> dict:
    llvm_root = os.environ.get("LLVM_ROOT", "")
    if not llvm_root:
        candidates = sorted(ROOT.glob(".llvm/clang+llvm-*"))
        llvm_root = str(candidates[-1]) if candidates else ""
    cpu = platform.processor() or os.environ.get("PROCESSOR_IDENTIFIER", "unknown")
    return {
        "os": platform.platform(),
        **({"rustc": tool_version(["rustc", "--version"])} if "rust" in langs else {}),
        "arch": platform.machine(),
        "cpu": cpu,
        "logical_cores": os.cpu_count(),
        "python": platform.python_version(),
        "python_executable": sys.executable,
        "go": tool_version(["go", "version"]),
        "thesis_binary": str(thesis.relative_to(ROOT)) if thesis.is_relative_to(ROOT) else str(thesis),
        "thesis_sha256_16": sha256_file(thesis)[:16] if thesis.exists() else "missing",
        "llvm_root": Path(llvm_root).name if llvm_root else "unknown",
    }


def generate_inputs() -> dict:
    """固定种子生成输入；三语言读同一份文件，结果可比。"""
    DATA_DIR.mkdir(parents=True, exist_ok=True)

    csv_path = DATA_DIR / "csv_agg.csv"
    rows = [f"{i},item-{i},{(i * 7) % 99991}" for i in range(CSV_ROWS)]
    csv_path.write_text("\n".join(rows), encoding="utf-8", newline="")

    rng = random.Random(SEED)
    items = []
    for i in range(JSON_ELEMENTS):
        kind = i % 3
        if kind == 0:
            items.append(rng.randint(-1_000_000, 1_000_000))
        elif kind == 1:
            items.append("item-%d-%s" % (i, "x" * (i % 7)))
        else:
            # 带转义引号，逼三份解析器走同一条转义跳过路径。
            items.append('q"%d' % i)
    json_path = DATA_DIR / "json_parse.json"
    json_path.write_text(
        json.dumps(items, separators=(",", ":"), ensure_ascii=True),
        encoding="utf-8",
        newline="",
    )

    return {
        "seed": SEED,
        "csv_rows": CSV_ROWS,
        "json_elements": JSON_ELEMENTS,
        "files": {
            "csv_agg.csv": {
                "bytes": csv_path.stat().st_size,
                "sha256_16": sha256_file(csv_path)[:16],
            },
            "json_parse.json": {
                "bytes": json_path.stat().st_size,
                "sha256_16": sha256_file(json_path)[:16],
            },
        },
    }


def copy_project(case: str) -> Path:
    source = CASES_DIR / case / "thesis"
    target = BUILD_DIR / case / "thesis"
    if target.exists():
        shutil.rmtree(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(source, target)
    return target


def build_thesis(thesis: Path, case: str) -> Path:
    project = copy_project(case)
    result = run([str(thesis), "build", str(project)])
    if result.returncode != 0:
        raise BenchError(
            f"thesis build 失败（{case}）\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}"
        )
    exe = project / "build" / ("thesis.exe" if os.name == "nt" else "thesis")
    if not exe.exists():
        raise BenchError(f"thesis build 没有产物：{exe}")
    return exe


def build_go(case: str) -> Path:
    source = CASES_DIR / case / "go"
    BIN_DIR.mkdir(parents=True, exist_ok=True)
    exe = BIN_DIR / (case + ("-go.exe" if os.name == "nt" else "-go"))
    result = run(["go", "build", "-trimpath", "-o", str(exe), "main.go"], cwd=source)
    if result.returncode != 0:
        raise BenchError(f"go build 失败（{case}）\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}")
    return exe


def rust_executable(case: str) -> Path:
    return BIN_DIR / (case + ("-rust.exe" if os.name == "nt" else "-rust"))


def build_rust(case: str) -> Path:
    source = CASES_DIR / case / "rust"
    BIN_DIR.mkdir(parents=True, exist_ok=True)
    exe = rust_executable(case)
    try:
        result = run(["rustc", "--edition=2021", "-O", "-o", str(exe), "main.rs"], cwd=source)
    except FileNotFoundError as error:
        raise BenchError("找不到 rustc；请先安装 Rust，或从 --langs 移除 rust") from error
    if result.returncode != 0:
        raise BenchError(f"rustc 编译失败（{case}）\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}")
    return exe


def build_all(thesis: Path, langs: list[str], cases: list[dict], rebuild: bool) -> dict:
    exes: dict[str, dict[str, Path | None]] = {}
    for case in cases:
        name = case["name"]
        exes[name] = {}
        for lang in langs:
            if lang == "thesis":
                if rebuild:
                    log(f"[build] thesis {name}")
                    exes[name][lang] = build_thesis(thesis, name)
                else:
                    candidate = BUILD_DIR / name / "thesis" / "build" / (
                        "thesis.exe" if os.name == "nt" else "thesis"
                    )
                    if not candidate.exists():
                        raise BenchError(f"--skip-build 但找不到已有产物：{candidate}")
                    exes[name][lang] = candidate
            elif lang == "go":
                if rebuild:
                    log(f"[build] go {name}")
                    exes[name][lang] = build_go(name)
                else:
                    candidate = BIN_DIR / (name + ("-go.exe" if os.name == "nt" else "-go"))
                    if not candidate.exists():
                        raise BenchError(f"--skip-build 但找不到已有产物：{candidate}")
                    exes[name][lang] = candidate
            elif lang == "rust":
                if rebuild:
                    log(f"[build] rust {name}")
                    exes[name][lang] = build_rust(name)
                else:
                    candidate = rust_executable(name)
                    if not candidate.exists():
                        raise BenchError(f"--skip-build 但找不到已有产物：{candidate}")
                    exes[name][lang] = candidate
            else:
                exes[name][lang] = None
    return exes


def command_for(lang: str, case: dict, exe: Path | None) -> list[str]:
    name = case["name"]
    args: list[str] = []
    if case["input"]:
        args.append(str(DATA_DIR / case["input"]))
    if lang in ("thesis", "go", "rust"):
        assert exe is not None
        return [str(exe)] + args
    return [sys.executable, str(CASES_DIR / name / "python" / "main.py")] + args


def verify_checksums(exes: dict, langs: list[str], cases: list[dict]) -> dict:
    checksums: dict[str, dict[str, str]] = {}
    for case in cases:
        name = case["name"]
        checksums[name] = {}
        for lang in langs:
            cmd = command_for(lang, case, exes[name][lang])
            result = run(cmd)
            if result.returncode != 0:
                raise BenchError(
                    f"基准 {name} / {lang} 退出码 {result.returncode}\n"
                    f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}"
                )
            out = (result.stdout or "").strip()
            checksums[name][lang] = out.splitlines()[0] if out else ""
        values = set(checksums[name].values())
        if len(values) != 1:
            raise BenchError(
                f"基准 {name} 的各语言校验和不一致：{checksums[name]}。"
                "这说明实现不是同一种算法，先修基准，不要继续计时。"
            )
    return checksums


def measure(exes: dict, langs: list[str], cases: list[dict], warmup: int, samples: int,
            startup_samples: int) -> dict:
    timings: dict[str, dict[str, list[int]]] = {}
    for case in cases:
        name = case["name"]
        rounds = startup_samples if case["kind"] == "startup" else samples
        case_warmup = max(warmup, 20) if case["kind"] == "startup" else warmup
        cmds = {lang: command_for(lang, case, exes[name][lang]) for lang in langs}
        log(f"[time] {name}: warmup={case_warmup}, samples={rounds}, langs={','.join(langs)}")
        for _ in range(case_warmup):
            for lang in langs:
                result = run(cmds[lang], capture=False)
                if result.returncode != 0:
                    raise BenchError(f"预热时 {name} / {lang} 退出码 {result.returncode}")
        samples_by_lang = {lang: [] for lang in langs}
        for _ in range(rounds):
            for lang in langs:
                start = time.perf_counter_ns()
                result = run(cmds[lang], capture=False)
                elapsed = time.perf_counter_ns() - start
                if result.returncode != 0:
                    raise BenchError(f"计时中 {name} / {lang} 退出码 {result.returncode}")
                samples_by_lang[lang].append(elapsed)
        timings[name] = samples_by_lang
    return timings


def summarize(timings: dict, checksums: dict, cases: list[dict], langs: list[str]) -> list[dict]:
    rows = []
    for case in cases:
        name = case["name"]
        row = {
            "name": name,
            "kind": case["kind"],
            "workload": case["workload"],
            "input": case["input"],
            "checksum": checksums[name][langs[0]],
            "time_ns": {},
            "samples": {},
            "samples_ns": {},
        }
        for lang in langs:
            values = timings[name][lang]
            row["time_ns"][lang] = int(statistics.median(values))
            row["samples"][lang] = len(values)
            row["samples_ns"][lang] = values
        rows.append(row)
    return rows


def load_result(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise BenchError(f"读不了基线 {path}: {error}")


def compare(old: dict, new_rows: list[dict], threshold: float) -> tuple[list[dict], list[dict]]:
    old_by_name = {row.get("name"): row for row in old.get("cases", [])}
    comparisons = []
    regressions = []
    for row in new_rows:
        old_row = old_by_name.get(row["name"])
        if not old_row:
            continue
        for lang, new_ns in row["time_ns"].items():
            old_ns = (old_row.get("time_ns") or {}).get(lang)
            if not old_ns:
                continue
            delta = (new_ns - old_ns) / old_ns * 100.0
            item = {
                "case": row["name"],
                "lang": lang,
                "old_time_ns": old_ns,
                "new_time_ns": new_ns,
                "delta_pct": round(delta, 2),
            }
            comparisons.append(item)
            if delta > threshold:
                regressions.append(item)
    return comparisons, regressions


def fmt_ms(ns: int) -> str:
    return f"{ns / 1e6:.2f}"


def fmt_ratio(new_ns: int, base_ns: int) -> str:
    if not base_ns:
        return "-"
    return f"{new_ns / base_ns:.2f}×"


def markdown(result: dict, comparison: dict | None) -> str:
    rows = result["cases"]
    langs = result["langs"]
    lines = []
    lines.append(f"日期：{result['generated_at'][:10]}　提交：`{result['git']['commit'][:12]}`")
    lines.append("")
    header = ["基准", *[f"{lang} (ms)" for lang in langs], "thesis / Go", "thesis / Python", "校验和"]
    lines.append("| " + " | ".join(header) + " |")
    lines.append("|" + "|".join(["---"] * len(header)) + "|")
    for row in rows:
        times = row["time_ns"]
        base_go = times.get("go")
        base_py = times.get("python")
        thesis_ns = times.get("thesis")
        cells = [row["name"]]
        cells += [fmt_ms(times[lang]) if lang in times else "-" for lang in langs]
        cells.append(fmt_ratio(thesis_ns, base_go) if thesis_ns and base_go else "-")
        cells.append(fmt_ratio(thesis_ns, base_py) if thesis_ns and base_py else "-")
        cells.append(f"`{row['checksum']}`")
        lines.append("| " + " | ".join(cells) + " |")
    if comparison:
        lines.append("")
        lines.append(
            f"与基线 `{comparison['baseline']}` 比较，阈值 {comparison['threshold_pct']:g}%："
            + ("**通过**" if not comparison["regressions"] else f"**{len(comparison['regressions'])} 项变慢**")
        )
        if comparison.get("explain"):
            lines.append("")
            lines.append(f"解释：{comparison['explain']}")
        lines.append("")
        lines.append("| 基准 | 语言 | 基线 (ms) | 本次 (ms) | 变化 |")
        lines.append("|---|---|---|---|---|")
        for item in comparison["comparisons"]:
            lines.append(
                "| {case} | {lang} | {old} | {new} | {delta:+.2f}% |".format(
                    case=item["case"],
                    lang=item["lang"],
                    old=fmt_ms(item["old_time_ns"]),
                    new=fmt_ms(item["new_time_ns"]),
                    delta=item["delta_pct"],
                )
            )
    return "\n".join(lines) + "\n"


def parse_langs(raw: str) -> list[str]:
    langs = [part.strip() for part in raw.split(",") if part.strip()]
    unknown = [lang for lang in langs if lang not in LANGS]
    if unknown:
        raise BenchError(f"未知语言：{', '.join(unknown)}（可选 {', '.join(LANGS)}）")
    return langs


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="thesis 性能基线运行器（路线图 5.3）")
    parser.add_argument("--langs", default=",".join(DEFAULT_LANGS),
                        help="逗号分隔：thesis,go,python,rust（Rust 仅支持集合基准）")
    parser.add_argument("--only", default="", help="只跑这些基准（逗号分隔；可额外选择 map_put,set_add）")
    parser.add_argument("--compare", default="", help="与旧结果 JSON 比较")
    parser.add_argument("--threshold", type=float, default=5.0, help="变慢阈值百分比（默认 5）")
    parser.add_argument("--explain", default="", help="超过阈值时的解释；给了就放行")
    parser.add_argument("--samples", type=int, default=7, help="每个基准的采样数（默认 7）")
    parser.add_argument("--startup-samples", type=int, default=61, help="启动基准的采样数（默认 61）")
    parser.add_argument("--warmup", type=int, default=3, help="预热次数（默认 3）")
    parser.add_argument("--json", default=str(BUILD_DIR / "last.json"), help="结果 JSON 路径")
    parser.add_argument("--md", default="", help="另外把 markdown 表写到这个路径")
    parser.add_argument("--thesis", default=str(DEFAULT_THESIS), help="thesis 编译器路径")
    parser.add_argument("--skip-build", action="store_true", help="复用 build/ 下已有产物")
    args = parser.parse_args(argv)

    langs = parse_langs(args.langs)
    only = {part.strip() for part in args.only.split(",") if part.strip()}
    cases = [case for case in (*CASES, *EXTRA_CASES) if case["name"] in only] if only else CASES
    if not cases:
        raise BenchError(f"--only 没有匹配到基准：{args.only}")
    if "rust" in langs:
        unsupported = [case["name"] for case in cases if case["name"] not in RUST_CASES]
        if unsupported:
            raise BenchError(f"Rust 尚不支持：{', '.join(unsupported)}；请使用 --only 选择集合基准")

    thesis = Path(args.thesis).resolve()
    if "thesis" in langs and not thesis.exists():
        raise BenchError(f"找不到 thesis 编译器：{thesis}\n先构建 cpp/build，或用 --thesis 指定")

    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    log(f"[inputs] seed={SEED}, csv_rows={CSV_ROWS}, json_elements={JSON_ELEMENTS}")
    inputs = generate_inputs()

    exes = build_all(thesis, langs, cases, rebuild=not args.skip_build)
    checksums = verify_checksums(exes, langs, cases)
    timings = measure(exes, langs, cases, args.warmup, args.samples, args.startup_samples)
    rows = summarize(timings, checksums, cases, langs)

    result = {
        "schema_version": 1,
        "suite": "thesis-perf-baseline-5.3",
        "generated_at": _dt.datetime.now().astimezone().isoformat(timespec="seconds"),
        "git": git_state(),
        "machine": machine_info(thesis, langs),
        "langs": langs,
        "params": {
            "samples": args.samples,
            "startup_samples": args.startup_samples,
            "warmup": args.warmup,
            "threshold_pct": args.threshold,
        },
        "inputs": inputs,
        "cases": rows,
    }

    comparison = None
    exit_code = 0
    if args.compare:
        old = load_result(Path(args.compare))
        comparisons, regressions = compare(old, rows, args.threshold)
        comparison = {
            "baseline": str(args.compare),
            "threshold_pct": args.threshold,
            "comparisons": comparisons,
            "regressions": regressions,
            "explain": args.explain or None,
        }
        result["comparison"] = comparison
        if regressions and not args.explain:
            exit_code = 1

    output_json = Path(args.json)
    output_json.parent.mkdir(parents=True, exist_ok=True)
    output_json.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    table = markdown(result, comparison)
    print(table, end="")
    if args.md:
        output_md = Path(args.md)
        output_md.parent.mkdir(parents=True, exist_ok=True)
        output_md.write_text(table, encoding="utf-8")
    log(f"[result] {output_json}")

    if comparison and comparison["regressions"]:
        if args.explain:
            log(f"[compare] {len(comparison['regressions'])} 项超过阈值，已按 --explain 放行")
        else:
            log(f"[compare] {len(comparison['regressions'])} 项超过阈值，没有 --explain")
            for item in comparison["regressions"]:
                log(
                    "  {case}/{lang}: {old:.2f} ms -> {new:.2f} ms ({delta:+.2f}%)".format(
                        case=item["case"],
                        lang=item["lang"],
                        old=item["old_time_ns"] / 1e6,
                        new=item["new_time_ns"] / 1e6,
                        delta=item["delta_pct"],
                    )
                )
    return exit_code


if __name__ == "__main__":
    try:
        sys.exit(main())
    except BenchError as error:
        print(f"错误：{error}", file=sys.stderr)
        sys.exit(2)
