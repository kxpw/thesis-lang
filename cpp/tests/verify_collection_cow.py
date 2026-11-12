"""1.8 collection write-on-copy scaling evidence.

Measures the *execution* cost of `xs = list_append(xs, i)` at two sizes that
differ by 10x. The append count comes from `THESIS_APPEND_N`, so both runs use
the identical compiled program; the process start-up and compile cost is shared
and is subtracted using a size-1 baseline.

Expected: the 10x larger run costs roughly 10x the append time (bounded here to
8..12x). A quadratic implementation would land near 100x.

Usage:  python tests/verify_collection_cow.py [--compiler PATH]
Exit code 0 means the ratio is inside the band; non-zero prints the measurement.
"""
from __future__ import annotations

import argparse
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SOURCE = """fn append_n(n: Int) -> Int
  intent "唯一持有者原地追加，规模由调用者给出。"
  example append_n(3) => 3
  let xs: List<Int> = []
  let i = 0
  while i < n
    xs = list_append(xs, i)
    i = i + 1
  println(len(xs))
  otherwise → len(xs)

fn from_env(fallback: Int) -> Int
  intent "从环境里读规模，取不到就用兜底值。"
  example from_env(7) => 7
  let raw = env_get("THESIS_APPEND_N", "unset")
  let parsed = text_to_int(raw, fallback)
  otherwise → parsed

fn driver() -> Int
  intent "读规模后跑一次追加，返回结果长度。"
  example driver() => 1
  let n = from_env(1)
  let result = append_n(n)
  otherwise → result
"""

SMALL = 10_000_000
LARGE = 100_000_000
LOW, HIGH = 8.0, 12.0


def measure(compiler: Path, program: Path, size: int, runs: int) -> float:
    env = dict(__import__("os").environ, THESIS_APPEND_N=str(size))
    samples = []
    for _ in range(runs):
        start = time.perf_counter()
        result = subprocess.run(
            [str(compiler), "test", str(program)], capture_output=True, env=env
        )
        samples.append(time.perf_counter() - start)
        # The example itself may fail (the driver expects 1); what matters is that
        # the program ran and printed the requested length.
        if result.returncode not in (0, 1):
            raise SystemExit(f"compiler failed for size {size}:\n{result.stderr.decode('utf-8', 'replace')}")
        if str(size).encode() not in result.stdout:
            raise SystemExit(f"program did not print {size}:\n{result.stdout.decode('utf-8', 'replace')}")
    return statistics.median(samples)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", default=str(Path("build/bin/thesis.exe")))
    parser.add_argument("--runs", type=int, default=3)
    args = parser.parse_args()
    compiler = Path(args.compiler).resolve()
    if not compiler.exists():
        print(f"compiler not found: {compiler}", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory(prefix="thesis-cow-") as directory:
        program = Path(directory) / "append.ths"
        program.write_text(SOURCE, encoding="utf-8")
        baseline = measure(compiler, program, 1, args.runs)
        small = measure(compiler, program, SMALL, args.runs)
        large = measure(compiler, program, LARGE, args.runs)
    small_work = max(small - baseline, 1e-3)
    large_work = max(large - baseline, 1e-3)
    ratio = large_work / small_work
    print(f"baseline(1 append)   {baseline:.3f}s")
    print(f"{SMALL:>9} appends   {small:.3f}s  (work {small_work:.3f}s)")
    print(f"{LARGE:>9} appends   {large:.3f}s  (work {large_work:.3f}s)")
    print(f"ratio {ratio:.2f} (expected {LOW:.0f}..{HIGH:.0f} for linear append)")
    return 0 if LOW <= ratio <= HIGH else 1


if __name__ == "__main__":
    sys.exit(main())
