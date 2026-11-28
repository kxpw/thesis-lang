#!/usr/bin/env python3
"""Paired A/B benchmark for the stdlib suite.

Builds two Thesis compilers' AOT binaries for one module and measures them in
interleaved rounds (A then B, then B then A, ...). The per-round pairing cancels
the machine-load drift that makes single-run medians unreliable; the report gives
min / p25 / median and the share of rounds in which B was faster than A.

The fixtures, checksums and operation counts come from the module's cases.py
(the same contract as run.py), and a mismatching checksum aborts the run.

Usage:
    python tools/bench/stdlib/ab.py records \
        --a path/to/old/thesis.exe --b path/to/new/thesis.exe \
        --samples 21 --output specs/perf/records-ab.json
"""

import argparse
import json
import random
import statistics
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import run as harness  # noqa: E402  (same directory, script-style import)


def percentile(sorted_values, fraction):
    """Nearest-rank percentile on an already sorted list."""
    if not sorted_values:
        return float('nan')
    index = int(round(fraction * (len(sorted_values) - 1)))
    return sorted_values[index]


def build(module, compiler, tag):
    build_dir = harness.BUILD / module / f'ab-{tag}'
    binaries = harness.build_thesis(module, compiler, build_dir)
    return binaries[0]


def run_module(args):
    cases = harness.load_cases(args.module)
    expected = harness.reference_checksums(args.module)
    if expected.keys() != cases.keys():
        raise SystemExit(f'{args.module}: case table and Python reference disagree')
    for name, case in cases.items():
        if expected[name] != case.checksum:
            raise SystemExit(f'{name}: cases.py expects {case.checksum}, Python computes {expected[name]}')

    exe_a = build(args.module, args.a, 'a')
    exe_b = build(args.module, args.b, 'b')
    available = {tag: [exe] for tag, exe in (('a', exe_a), ('b', exe_b))}

    rng = random.Random(args.seed)
    raw = {name: {'a': [], 'b': []} for name in cases}
    for sample in range(args.warmup + args.samples):
        order = ['a', 'b'] if sample % 2 == 0 else ['b', 'a']
        if args.shuffle:
            rng.shuffle(order)
        for tag in order:
            for name, (elapsed, checksum) in harness.measure(tag, available[tag], cases).items():
                if checksum != cases[name].checksum:
                    raise SystemExit(f'{args.module}/{tag}/{name}: checksum {checksum}, '
                                     f'expected {cases[name].checksum}')
                if sample >= args.warmup:
                    raw[name][tag].append(elapsed / cases[name].operations)

    rows = []
    for name, samples in raw.items():
        a, b = sorted(samples['a']), sorted(samples['b'])
        pairs = [y / x for x, y in zip(samples['a'], samples['b'])]
        faster = sum(1 for y, x in zip(samples['b'], samples['a']) if y < x)
        rows.append({
            'case': name,
            'a_min': a[0], 'b_min': b[0],
            'a_p25': percentile(a, 0.25), 'b_p25': percentile(b, 0.25),
            'a_median': statistics.median(a), 'b_median': statistics.median(b),
            'min_ratio': b[0] / a[0],
            'p25_ratio': percentile(b, 0.25) / percentile(a, 0.25),
            'median_ratio': statistics.median(b) / statistics.median(a),
            'paired_ratio': statistics.median(pairs),
            'b_faster_share': faster / len(pairs),
        })

    print(f'stdlb/{args.module}: paired A/B, {args.samples} samples '
          f'(A={args.a_label}, B={args.b_label})')
    print('| case | A min | B min | min B/A | A p25 | B p25 | p25 B/A '
          '| A median | B median | median B/A | paired B/A | B faster |')
    print('|:--|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|')
    for row in rows:
        print(f"| {row['case']} | {row['a_min']:,.2f} | {row['b_min']:,.2f} | {row['min_ratio']:.3f} "
              f"| {row['a_p25']:,.2f} | {row['b_p25']:,.2f} | {row['p25_ratio']:.3f} "
              f"| {row['a_median']:,.2f} | {row['b_median']:,.2f} | {row['median_ratio']:.3f} "
              f"| {row['paired_ratio']:.3f} | {row['b_faster_share']:.0%} |")
    consistent = sum(1 for row in rows if row['b_faster_share'] in (0.0, 1.0))
    print(f'\n{consistent}/{len(rows)} cases had a unanimous faster side across every round; '
          f'median and p25 ratios are the headline numbers.')

    if args.output:
        result = {
            'module': args.module,
            'a': str(Path(args.a).resolve()),
            'b': str(Path(args.b).resolve()),
            'a_label': args.a_label,
            'b_label': args.b_label,
            'samples': args.samples,
            'warmup': args.warmup,
            'seed': args.seed,
            'cases': {name: {'operations': cases[name].operations,
                             'samples_ns_per_op': raw[name]} for name in cases},
            'summary': rows,
        }
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('module', help='module directory name, e.g. records')
    parser.add_argument('--a', type=Path, required=True, help='baseline Thesis compiler')
    parser.add_argument('--b', type=Path, required=True, help='candidate Thesis compiler')
    parser.add_argument('--a-label', default='A')
    parser.add_argument('--b-label', default='B')
    parser.add_argument('--samples', type=int, default=21, help='paired rounds (default 21)')
    parser.add_argument('--warmup', type=int, default=2)
    parser.add_argument('--seed', type=int, default=20261124)
    parser.add_argument('--shuffle', action='store_true',
                        help='shuffle A/B order per round instead of strict alternation')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    if args.samples < 1 or args.warmup < 0:
        parser.error('positive sample count and nonnegative warmup required')
    return run_module(args)


if __name__ == '__main__':
    sys.exit(main())
