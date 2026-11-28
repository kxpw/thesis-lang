#!/usr/bin/env python3
"""Run every stdlib per-function benchmark module and print one combined table.

Each module is a self-contained four-language benchmark (Thesis, Rust, Go,
Python). This wrapper calls run.py once per module so a failure in one module
does not hide results from the others, then merges the module JSON files into a
single machine-readable report.

Usage:
    python tools/bench/stdlib/run_all.py
    python tools/bench/stdlib/run_all.py --modules set,text,bytes,numeric,regex
    python tools/bench/stdlib/run_all.py --samples 11 --warmup 2 \
        --output specs/perf/stdlib-2026-11-21.json
"""

import argparse
import datetime
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BUILD = ROOT / 'tools/bench/build/stdlib'


def discover_modules():
    return sorted(path.parent.name for path in HERE.glob('*/cases.py'))


def run_module(module, samples, warmup, langs):
    output = BUILD / f'{module}.json'
    command = [sys.executable, str(HERE / 'run.py'), module,
               '--samples', str(samples), '--warmup', str(warmup),
               '--langs', ','.join(langs), '--output', str(output)]
    print(f'\n== {module} ==', flush=True)
    result = subprocess.run(command, cwd=ROOT)
    if result.returncode:
        raise SystemExit(f'{module}: run.py exited {result.returncode}')
    return json.loads(output.read_text(encoding='utf-8'))


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--modules', default='',
                        help='comma-separated module names (default: every directory with cases.py)')
    parser.add_argument('--samples', type=int, default=11)
    parser.add_argument('--warmup', type=int, default=2)
    parser.add_argument('--langs', default='thesis,rust,go,python')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--markdown', type=Path)
    args = parser.parse_args()
    if args.samples < 1 or args.warmup < 0:
        parser.error('positive sample count and nonnegative warmup required')
    langs = [item.strip() for item in args.langs.split(',') if item.strip()]
    modules = ([item.strip() for item in args.modules.split(',') if item.strip()]
               if args.modules else discover_modules())
    if not modules:
        parser.error('no benchmark modules found')

    runs = {module: run_module(module, args.samples, args.warmup, langs)
            for module in modules}
    report = {
        'generated_at': datetime.datetime.now().astimezone().isoformat(timespec='seconds'),
        'samples': args.samples,
        'warmup': args.warmup,
        'langs': langs,
        'modules': runs,
    }
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')

    lines = []
    header = ' | '.join(['module', 'case'] + [lang.capitalize() for lang in langs]
                        + ['peer median', 'Thesis / median'])
    lines.append('| ' + header + ' |')
    lines.append('|:' + '--:|' * (len(langs) + 3))
    for module, run in runs.items():
        for name, case in run['cases'].items():
            ns = case['ns_per_operation']
            cells = ' | '.join(f'{ns[lang]:,.2f}' for lang in langs)
            peer = case['peer_median_ns_per_operation']
            ratio = ns['thesis'] / peer if 'thesis' in ns else None
            ratio_cell = f'{ratio:.2f}x' if ratio is not None else '-'
            lines.append(f'| {module} | {name} | {cells} | {peer:,.2f} | {ratio_cell} |')

    above = [(module, name, case['ns_per_operation']['thesis']
              / case['peer_median_ns_per_operation'])
             for module, run in runs.items() for name, case in run['cases'].items()
             if 'thesis' in case['ns_per_operation']
             and case['ns_per_operation']['thesis'] > case['peer_median_ns_per_operation']]
    total = sum(len(run['cases']) for run in runs.values())
    summary = [f'{len(above)}/{total} cases above the peer median']
    summary += [f'  {module}/{name}: {ratio:.2f}x'
                for module, name, ratio in sorted(above, key=lambda item: -item[2])]
    print('\n' + '\n'.join(lines))
    print('\n' + '\n'.join(summary))
    if args.markdown:
        args.markdown.parent.mkdir(parents=True, exist_ok=True)
        args.markdown.write_text('\n'.join(lines) + '\n\n' + '\n'.join(summary) + '\n',
                                 encoding='utf-8')


if __name__ == '__main__':
    main()
