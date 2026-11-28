#!/usr/bin/env python3
"""Compare the project's JSON implementation with Rust/Go/Python library APIs."""

import argparse
import hashlib
import json
import os
import platform
import random
import statistics
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BUILD = HERE / "build"
EXE = ".exe" if os.name == "nt" else ""
SOURCE = ROOT / "examples/json.ths"


def cmd(args, cwd=ROOT):
    p = subprocess.run([str(a) for a in args], cwd=cwd, capture_output=True,
                       encoding="utf-8", timeout=180)
    if p.returncode:
        raise RuntimeError(f"{args} exited {p.returncode}\n{p.stdout}{p.stderr}")
    return p.stdout.strip()


def build_thesis(thesis, input_source, name):
    project = BUILD / name
    (project / "src").mkdir(parents=True, exist_ok=True)
    (project / "thesis.toml").write_text(f'[package]\nname = "{name}"\n', encoding="utf-8")
    library, delimiter, _ = input_source.decode("utf-8").replace("\r\n", "\n").rpartition("\nfn main(")
    if not delimiter or "\nfn main(" in library:
        raise ValueError("expected exactly one demonstration main in the JSON source")
    (project / "src/main.ths").write_text(library + "\n" + (HERE / "driver.ths").read_text(encoding="utf-8"), encoding="utf-8")
    cmd([thesis, "build", project])
    return [project / "build" / f"{name}{EXE}"]


def binaries(thesis, offline, source, baseline, variants):
    implementations = {"Thesis": build_thesis(thesis, source, "ths_json_bench")}
    if baseline is not None:
        implementations["Thesis before"] = build_thesis(thesis, baseline, "ths_json_before")
    for i, (label, variant) in enumerate(variants.items()):
        implementations[label] = build_thesis(thesis, variant, f"ths_json_variant_{i}")
    go_bin = BUILD / f"go_json_bench{EXE}"
    cmd(["go", "build", "-o", go_bin, HERE / "bench.go"])
    cargo = ["cargo", "build", "--locked", "--release", "--target-dir", BUILD / "cargo"]
    cmd(cargo + (["--offline"] if offline else []), HERE)
    return {
        **implementations,
        "Rust": [BUILD / "cargo/release" / f"thesis-json-bench{EXE}"],
        "Go": [go_bin],
        "Python": [sys.executable, HERE / "bench.py"],
    }


def fixtures():
    compact = lambda v: json.dumps(v, ensure_ascii=False, separators=(",", ":"))
    rows = [{"id": i, "value": i * 0.25 - 10.5, "tag": f"订单-{i}",
             "flags": [True, False, None], "meta": {"note": '引号" / 反斜杠\\\n下一行'}}
            for i in range(64)]
    return {
        "small": '{"id":42,"ok":true,"tags":["red","blue"],"empty":null}',
        "numbers": compact([i * 0.125 - 60.5 for i in range(512)]),
        "escaped": compact(['编号' + str(i) + '：\t"引号"\\\n换行' for i in range(128)]),
        "mixed": compact({"rows": rows, "status": "ok"}),
        "invalid": compact({"rows": rows, "status": "ok"})[:-1] + ",}",
        "dense-escapes": compact(('中\t"\\\n' * 128) + '末'),
    }


def measure(command, mode, path, n, verify=False):
    first, _, payload = cmd(command + [mode, path, n] + (["verify"] if verify else [])).partition("\n")
    elapsed = int(first)
    if elapsed < 0:
        raise ValueError("clock moved backwards during sample")
    if mode in ("round", "reject") and payload != {"round": "ok", "reject": "rejected"}[mode]:
        raise ValueError(f"wrong validation status: {payload!r}")
    return elapsed, payload


def calibrate(command, mode, path, budget_ns):
    n = 16
    while True:
        elapsed, _ = measure(command, mode, path, n)
        if elapsed >= min(20_000_000, budget_ns // 2):
            return min(2_000_000, max(1, round(n * budget_ns / elapsed)))
        if n == 2_000_000:
            raise RuntimeError("could not calibrate timer")
        n = min(n * 4, 2_000_000)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--thesis", type=Path, default=ROOT / "cpp/build/bin" / f"thesis{EXE}")
    baseline_options = parser.add_mutually_exclusive_group()
    baseline_options.add_argument("--baseline-ref", help="also benchmark examples/json.ths from this Git revision")
    baseline_options.add_argument("--baseline-source", type=Path, help="also benchmark a saved copy of examples/json.ths")
    parser.add_argument("--variant", nargs=2, action="append", default=[], metavar=("LABEL", "SOURCE"),
                        help="include an additional Thesis source snapshot in the same rounds")
    parser.add_argument("--offline", action="store_true", help="build Rust using only the local Cargo cache")
    parser.add_argument("--samples", type=int, default=7)
    parser.add_argument("--batch-ms", type=int, default=125)
    parser.add_argument("--only", nargs="+", choices=tuple(fixtures()))
    parser.add_argument("--output", type=Path, default=BUILD / "results.json")
    args = parser.parse_args()
    if args.samples < 1 or args.batch_ms < 20:
        parser.error("require at least one sample and a batch interval >= 20 ms")
    BUILD.mkdir(parents=True, exist_ok=True)
    baseline_ref = baseline = None
    if args.baseline_ref:
        baseline_ref = cmd(["git", "rev-parse", "--verify", "--end-of-options", f"{args.baseline_ref}^{{commit}}"])
        baseline = subprocess.check_output(["git", "show", f"{baseline_ref}:examples/json.ths"], cwd=ROOT, timeout=180)
    elif args.baseline_source:
        baseline = args.baseline_source.read_bytes()
    variants = {}
    for label, path in args.variant:
        if not label.strip() or label in {'Thesis', 'Thesis before', 'Rust', 'Go', 'Python'} or label in variants:
            parser.error(f'invalid or duplicate variant label: {label!r}')
        variants[label] = Path(path).read_bytes()
    source = SOURCE.read_bytes()
    commands = binaries(args.thesis.resolve(), args.offline, source, baseline, variants)
    rng = random.Random(20261120)
    result = {"git": cmd(["git", "rev-parse", "HEAD"]), "system": platform.platform(),
              "thesis_json_sha256": hashlib.sha256(source).hexdigest(),
              "thesis_exe_sha256": hashlib.sha256(args.thesis.read_bytes()).hexdigest(),
              "versions": {"Rust": cmd(["rustc", "--version"]) + " / serde_json 1.0.150",
                           "Go": cmd(["go", "version"]), "Python": sys.version.splitlines()[0]},
              "batch_ms": args.batch_ms, "samples": args.samples, "results": []}
    if baseline is not None:
        result["baseline"] = {"git": baseline_ref, "thesis_json_sha256": hashlib.sha256(baseline).hexdigest()}
    if variants:
        result['variants'] = {label: {'thesis_json_sha256': hashlib.sha256(variant).hexdigest()}
                              for label, variant in variants.items()}
    for case, text in fixtures().items():
        if args.only and case not in args.only:
            continue
        path = BUILD / f"{case}.json"
        path.write_bytes(text.encode("utf-8"))
        expected = json.loads(text) if case != "invalid" else None
        modes = ("reject",) if case == "invalid" else ("parse", "text", "round")
        for mode in modes:
            for lang, command in commands.items():
                _, payload = measure(command, mode, path, 1, True)
                if mode in ("parse", "text") and json.loads(payload) != expected:
                    raise ValueError(f"{lang} {case} {mode}: incorrect JSON output")
            ns = {lang: calibrate(command, mode, path, args.batch_ms * 1_000_000)
                  for lang, command in commands.items()}
            samples = {lang: [] for lang in commands}
            for _ in range(args.samples):
                order = list(commands)
                rng.shuffle(order)
                for lang in order:
                    elapsed, _ = measure(commands[lang], mode, path, ns[lang])
                    if elapsed == 0:
                        raise RuntimeError(f"zero duration for {case}/{mode}/{lang}")
                    samples[lang].append(elapsed)
            per_op = {lang: statistics.median(times) / ns[lang] for lang, times in samples.items()}
            shares = {lang: {"n": ns[lang], "batch_ns": times, "median_ns_per_op": per_op[lang]}
                      for lang, times in samples.items()}
            result["results"].append({"case": case, "bytes": path.stat().st_size,
                                      "input_sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                                      "mode": mode, "languages": shares})
            print(f"{case:8} {path.stat().st_size:6} B {mode:6}  " +
                  "  ".join(f"{lang}={cost/1000:.3f} us" for lang, cost in per_op.items()), flush=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
