#!/usr/bin/env python3
"""Merge repeated stdlib benchmark runs into one higher-sample-count report.

The stdlib runner takes `--samples N` per process. For cheap operations a
single process can still drift with machine load, so a report may run the
whole suite several times and merge the per-case samples: every
(module, case, language) keeps all samples from every run, the median is
taken over the union, and the peer median is recomputed.

The checksum of each case must agree across runs; otherwise the runs measured
different work and the merge fails.

Usage:
    python tools/bench/stdlib/merge_runs.py \
        specs/perf/stdlib-2026-11-22-run1.json \
        specs/perf/stdlib-2026-11-22-run2.json \
        specs/perf/stdlib-2026-11-22-run3.json \
        --output specs/perf/stdlib-2026-11-22.json
"""

import argparse
import datetime
import json
import statistics
from pathlib import Path


def merge(paths):
    runs = [json.loads(path.read_text(encoding='utf-8')) for path in paths]
    if len(runs) < 2:
        raise SystemExit('need at least two runs to merge')
    first = runs[0]
    modules = {}
    for module, base in first['modules'].items():
        cases = {}
        for name, case in base['cases'].items():
            samples = {}
            checksum = None
            for run in runs:
                other = run['modules'][module]['cases'][name]
                if checksum is None:
                    checksum = other['checksum']
                elif other['checksum'] != checksum:
                    raise SystemExit(f'{module}/{name}: checksum differs across runs')
                for lang, values in other['samples_ns'].items():
                    samples.setdefault(lang, []).extend(values)
            ns = {lang: statistics.median(values) / case['operations']
                  for lang, values in samples.items()}
            peers = [lang for lang in ns if lang != 'thesis'] or list(ns)
            cases[name] = {
                'operations': case['operations'],
                'ops_kind': case['ops_kind'],
                'checksum': checksum,
                'samples_ns': samples,
                'ns_per_operation': ns,
                'peer_median_ns_per_operation': statistics.median(ns[lang] for lang in peers),
            }
        modules[module] = dict(base)
        modules[module]['cases'] = cases
        modules[module]['samples'] = first['samples'] * len(runs)
        modules[module]['source_runs'] = [path.name for path in paths]
    return {
        'generated_at': datetime.datetime.now().astimezone().isoformat(timespec='seconds'),
        'samples': runs[0]['samples'] * len(runs),
        'warmup': runs[0]['warmup'],
        'langs': runs[0]['langs'],
        'merged_from': [path.name for path in paths],
        'modules': modules,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path, help='JSON files from run_all.py')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    merged = merge([path.resolve() for path in args.runs])
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(merged, indent=2) + '\n', encoding='utf-8')
    total = sum(len(run['cases']) for run in merged['modules'].values())
    above = sum(1 for run in merged['modules'].values() for case in run['cases'].values()
                if (case['ns_per_operation']['thesis']
                    > case['peer_median_ns_per_operation']))
    print(f'merged {len(args.runs)} runs x {merged["samples"] // len(args.runs)} samples '
          f'-> {merged["samples"]} samples/case, {total} cases, {above} above peer median')
    print(args.output)


if __name__ == '__main__':
    main()
