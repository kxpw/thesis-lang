#!/usr/bin/env python3
"""Benchmark Map<Int, Int> against native Rust, Go, and Python maps."""

import argparse
import datetime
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
BUILD = ROOT / 'tools/bench/build/map_ops'
EXE = '.exe' if os.name == 'nt' else ''
N, R = 16384, 16
HITS = N * R
VALUE_SUM = N * (N + 1) // 2
# case: (number of logical operations in each sample, expected checksum)
CASES = {
    'new_empty': (HITS, 0), 'new_single': (HITS, HITS), 'insert': (HITS, HITS),
    'overwrite': (HITS, VALUE_SUM + N), 'get_hit': (HITS, VALUE_SUM * R),
    'get_miss': (HITS, HITS), 'has_hit': (HITS, HITS), 'has_miss': (HITS, HITS),
    'remove_hit': (HITS, 0), 'remove_miss': (HITS, N), 'iter': (HITS, VALUE_SUM * R),
    'keys': (R, (VALUE_SUM - N) * R), 'values': (R, VALUE_SUM * R), 'equal': (R, R),
}


def command(*args):
    result = subprocess.run([str(x) for x in args], cwd=ROOT, capture_output=True,
                            encoding='utf-8', errors='replace', timeout=180)
    if result.returncode:
        raise RuntimeError(f'{args}: {result.returncode}\n{result.stdout}{result.stderr}')
    return result.stdout.strip()


def build(thesis):
    BUILD.mkdir(parents=True, exist_ok=True)
    obj = BUILD / ('clock.obj' if EXE else 'clock.o')
    archive = BUILD / ('clock.lib' if EXE else 'libclock.a')
    command('clang', '-O2', '-c', HERE / 'clock.c', '-o', obj)
    command('llvm-ar', 'rcs', archive, obj)
    project = BUILD / 'thesis'
    (project / 'src').mkdir(parents=True, exist_ok=True)
    (project / 'thesis.toml').write_text('[package]\nname = "map_ops_bench"\n', encoding='utf-8')
    abi = {'tick': ('', 'Int'), 'stop': (', start: Int, stage: Int', 'Unit'),
           'reset': ('', 'Unit'), 'read': (', stage: Int', 'Int')}
    imports = ''.join(f'extern fn bench_{name}(ffi: Foreign{params}) -> {ret}\n'
                      f'  library {json.dumps(archive.as_posix(), ensure_ascii=False)}\n'
                      f'  symbol "map_bench_{name}"\n\n'
                      for name, (params, ret) in abi.items())
    (project / 'src/main.ths').write_text(imports + (HERE / 'main.ths').read_text(encoding='utf-8'),
                                          encoding='utf-8')
    command(thesis, 'build', project)
    go, rust = (BUILD / f'{lang}_map_ops{EXE}' for lang in ('go', 'rust'))
    command('go', 'build', '-trimpath', '-o', go, HERE / 'main.go')
    command('rustc', '--edition=2021', '-O', '-o', rust, HERE / 'main.rs')
    return {'thesis': [project / 'build' / f'thesis{EXE}'], 'rust': [rust],
            'go': [go], 'python': [sys.executable, HERE / 'main.py']}


def measure(lang, args, attempts=4):
    # 一次"计时为 0"不是实现错了，是 Windows 计时器偶尔给出零跨度（新进程首个
    # 时间片、调度切换）。校验和不对才是真错误，而校验和每次都会重算，所以
    # 重新跑一遍整条命令既便宜又不会掩盖实现问题。
    for attempt in range(attempts):
        timings, retry = {}, False
        for row in command(*args).splitlines():
            case, ns, checksum = row.split()
            if case in timings or case not in CASES:
                raise ValueError(f'{lang}: repeated or unknown case {case}')
            elapsed = int(ns)
            if int(checksum) != CASES[case][1]:
                raise ValueError(f'{lang}: invalid {case} checksum: {row}; expected {CASES[case][1]}')
            if elapsed <= 0:
                retry = True
                break
            timings[case] = elapsed
        if not retry:
            break
    else:
        raise ValueError(f'{lang}: zero timing in {attempts} attempts')
    if missing := CASES.keys() - timings.keys():
        raise ValueError(f'{lang}: missing cases: {sorted(missing)}')
    return timings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--thesis', type=Path, default=ROOT / 'cpp/build/bin' / f'thesis{EXE}')
    parser.add_argument('--samples', type=int, default=21)
    parser.add_argument('--warmup', type=int, default=3)
    parser.add_argument('--output', type=Path, default=BUILD / 'last.json')
    args = parser.parse_args()
    if args.samples < 1 or args.warmup < 0:
        parser.error('positive sample count and nonnegative warmup required')
    thesis = args.thesis.resolve()
    commands = build(thesis)
    rng = random.Random(20261121)
    raw = {case: {lang: [] for lang in commands} for case in CASES}
    for sample in range(args.warmup + args.samples):
        order = list(commands)
        rng.shuffle(order)
        for lang in order:
            for case, elapsed in measure(lang, commands[lang]).items():
                if sample >= args.warmup:
                    raw[case][lang].append(elapsed)
    result = {
        'generated_at': datetime.datetime.now().astimezone().isoformat(timespec='seconds'),
        'commit': command('git', 'rev-parse', 'HEAD'),
        'dirty': bool(command('git', 'status', '--porcelain')),
        'compiler_sha256': hashlib.sha256(thesis.read_bytes()).hexdigest(),
        'machine': {'os': platform.platform(), 'cpu': platform.processor(), 'logical_cores': os.cpu_count(),
                    'rust': command('rustc', '--version'), 'go': command('go', 'version'),
                    'python': platform.python_version()},
        'keys': N, 'passes': R, 'samples': args.samples, 'warmup': args.warmup, 'cases': {},
    }
    print('Median ns per operation (iter: per entry; keys/values/equal: per map).')
    print('| case | Thesis | Rust | Go | Python | peer median | Thesis / median |')
    print('|:--|--:|--:|--:|--:|--:|--:|')
    for case, (operations, checksum) in CASES.items():
        data = raw[case]
        ns = {lang: statistics.median(samples) / operations for lang, samples in data.items()}
        peer_median = statistics.median(ns[lang] for lang in ('rust', 'go', 'python'))
        result['cases'][case] = {'operations': operations, 'checksum': checksum, 'samples_ns': data,
                                 'ns_per_operation': ns, 'peer_median_ns_per_operation': peer_median}
        cells = ' | '.join(f'{ns[lang]:,.2f}' for lang in commands)
        print(f'| {case} | {cells} | {peer_median:,.2f} | {ns["thesis"] / peer_median:.2f}x |')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
