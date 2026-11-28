#!/usr/bin/env python3
"""Per-function benchmark: Thesis vs Rust vs Go vs Python, target = peer median.

Each module is a directory of five files that implement *the same algorithm with
the same checksum*:

    <module>.ths   Thesis program; the runner prepends Foreign clock declarations
    <module>.rs    Rust, single crate, std only (extra crates need CARGO manifest)
    <module>.go    Go, std only
    <module>.py    Python (also the reference implementation for the checksums)
    cases.py       case names, operation counts and expected checksums

The Python module computes every expected checksum from its own definitions, so a
language that disagrees is *wrong*, not merely slow. Timing comes from a clock that
each language calls around the interval the case names, and the runner takes the
median over samples, alternating language order so drift hits every language.

Usage:
    python tools/bench/stdlib/run.py list
    python tools/bench/stdlib/run.py list --samples 5 --warmup 1 --output out.json
"""

import argparse
import datetime
import hashlib
import importlib.util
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
BUILD = ROOT / 'tools/bench/build/stdlib'
EXE = '.exe' if os.name == 'nt' else ''
LANGS = ('thesis', 'rust', 'go', 'python')
# Rust modules needing crates declare them here; the runner writes a Cargo manifest.
RUST_CRATES = {
    'numeric': ['num-bigint = "0.4"', 'num-traits = "0.2"'],
    'regex': ['regex = "1"'],
    'json': ['serde_json = "1"'],
    'compression': ['flate2 = "1"', 'zstd = "0.13"'],
    'crypto': ['sha2 = "0.10"'],
}


def command(*args, cwd=ROOT):
    result = subprocess.run([str(x) for x in args], cwd=cwd, capture_output=True,
                            encoding='utf-8', errors='replace', timeout=600)
    if result.returncode:
        raise RuntimeError(f'{args}: {result.returncode}\n{result.stdout}{result.stderr}')
    return result.stdout.strip()


def load_cases(module):
    path = HERE / module / 'cases.py'
    spec = importlib.util.spec_from_file_location(f'cases_{module}', path)
    loaded = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(loaded)
    return loaded.CASES


def reference_checksums(module):
    """Run the Python implementation to get the checksums every language must match."""
    script = HERE / module / f'{module}.py'
    out = command(sys.executable, script)
    checks = {}
    for row in out.splitlines():
        parts = row.split()
        if len(parts) != 3:
            raise ValueError(f'{module}: bad reference row {row!r}')
        checks[parts[0]] = int(parts[2])
    return checks


def build_thesis(module, thesis, build_dir):
    project = build_dir / 'thesis'
    (project / 'src').mkdir(parents=True, exist_ok=True)
    (project / 'thesis.toml').write_text(f'[package]\nname = "stdlib_{module}_bench"\n',
                                         encoding='utf-8')
    obj = build_dir / ('clock.obj' if EXE else 'clock.o')
    archive = build_dir / ('clock.lib' if EXE else 'libclock.a')
    command('clang', '-O2', '-c', HERE / 'clock.c', '-o', obj)
    command('llvm-ar', 'rcs', archive, obj)
    abi = {'tick': ('', 'Int'), 'finish': (', start: Int, stage: Int', 'Unit'),
           'reset': ('', 'Unit'), 'read': (', stage: Int', 'Int')}
    imports = ''.join(f'extern fn bench_{name}(ffi: Foreign{params}) -> {ret}\n'
                      f'  library {json.dumps(archive.as_posix(), ensure_ascii=False)}\n'
                      f'  symbol "sb_{name}"\n\n'
                      for name, (params, ret) in abi.items())
    source = (HERE / module / f'{module}.ths').read_text(encoding='utf-8')
    # The Thesis programs print through a helper so every module names its own cases.
    if 'fn bench_print(' not in source:
        source = ('fn bench_print(ffi: Foreign, out: Console, name: Text, stage: Int, checksum: Int) -> Unit\n'
                  '  intent "Emit one line with summed nanoseconds and a checksum."\n'
                  '  let ns = bench_read(ffi, stage)\n'
                  '  otherwise → println(out, name + " " + text_from_int(ns) + " " + text_from_int(checksum))\n\n'
                  + source)
    (project / 'src' / 'main.ths').write_text(imports + source, encoding='utf-8')
    command(thesis, 'build', project)
    return [project / 'build' / f'thesis{EXE}']


def build_rust(module, build_dir):
    crates = RUST_CRATES.get(module, [])
    if not crates:
        binary = build_dir / f'rust_{module}{EXE}'
        command('rustc', '--edition=2021', '-O', '-o', binary, HERE / module / f'{module}.rs')
        return [binary]
    project = build_dir / 'rust'
    (project / 'src').mkdir(parents=True, exist_ok=True)
    (project / 'Cargo.toml').write_text(
        '[package]\nname = "stdlib_bench"\nversion = "0.1.0"\nedition = "2021"\n\n'
        '[dependencies]\n' + '\n'.join(crates) + '\n\n[profile.release]\nopt-level = 3\n',
        encoding='utf-8')
    (project / 'src' / 'main.rs').write_text((HERE / module / f'{module}.rs').read_text(encoding='utf-8'),
                                             encoding='utf-8')
    command('cargo', 'build', '--release', '--offline', cwd=project)
    return [project / 'target' / 'release' / f'stdlib_bench{EXE}']


def build(module, thesis):
    build_dir = BUILD / module
    build_dir.mkdir(parents=True, exist_ok=True)
    binary = build_dir / f'go_{module}{EXE}'
    # go build with named files requires one directory; the shared clock lives here.
    shared = build_dir / 'bench_windows.go'
    shared.write_text((HERE / 'bench_windows.go').read_text(encoding='utf-8'), encoding='utf-8')
    program = build_dir / 'main.go'
    program.write_text((HERE / module / f'{module}.go').read_text(encoding='utf-8'),
                       encoding='utf-8')
    command('go', 'build', '-trimpath', '-o', binary, program, shared)
    return {'thesis': build_thesis(module, thesis, build_dir), 'rust': build_rust(module, build_dir),
            'go': [binary], 'python': [sys.executable, HERE / module / f'{module}.py']}


def measure(lang, args, cases):
    timings = {}
    for row in command(*args).splitlines():
        parts = row.split()
        if len(parts) != 3:
            raise ValueError(f'{lang}: bad row {row!r}')
        name, ns, checksum = parts[0], int(parts[1]), int(parts[2])
        if name in timings or name not in cases:
            raise ValueError(f'{lang}: repeated or unknown case {name}')
        if ns <= 0:
            raise ValueError(f'{lang}: non-positive timing for {name}: {row}')
        timings[name] = (ns, checksum)
    if missing := cases.keys() - timings.keys():
        raise ValueError(f'{lang}: missing cases: {sorted(missing)}')
    return timings


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('module', help='module directory name, e.g. list')
    parser.add_argument('--thesis', type=Path, default=ROOT / 'cpp/build/bin' / f'thesis{EXE}')
    parser.add_argument('--samples', type=int, default=11)
    parser.add_argument('--warmup', type=int, default=2)
    parser.add_argument('--langs', default=','.join(LANGS))
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    if args.samples < 1 or args.warmup < 0:
        parser.error('positive sample count and nonnegative warmup required')
    langs = [lang.strip() for lang in args.langs.split(',') if lang.strip()]
    unknown = set(langs) - set(LANGS)
    if unknown:
        parser.error(f'unknown languages: {sorted(unknown)}')

    cases = load_cases(args.module)
    expected = reference_checksums(args.module)
    if expected.keys() != cases.keys():
        raise ValueError(f'case table and Python reference disagree: '
                         f'{sorted(expected.keys() ^ cases.keys())}')
    for name, case in cases.items():
        if expected[name] != case.checksum:
            raise ValueError(f'{name}: cases.py expects {case.checksum}, '
                             f'Python computes {expected[name]}')

    thesis = args.thesis.resolve()
    commands = build(args.module, thesis)
    commands = {lang: commands[lang] for lang in langs}
    rng = random.Random(20261121)
    raw = {name: {lang: [] for lang in commands} for name in cases}
    for sample in range(args.warmup + args.samples):
        order = list(commands)
        rng.shuffle(order)
        for lang in order:
            for name, (elapsed, checksum) in measure(lang, commands[lang], cases).items():
                if checksum != cases[name].checksum:
                    raise ValueError(f'{args.module}/{lang}/{name}: checksum {checksum}, '
                                     f'expected {cases[name].checksum}')
                if sample >= args.warmup:
                    raw[name][lang].append(elapsed)

    result = {
        'module': args.module,
        'generated_at': datetime.datetime.now().astimezone().isoformat(timespec='seconds'),
        'commit': command('git', 'rev-parse', 'HEAD'),
        'dirty': bool(command('git', 'status', '--porcelain')),
        'compiler_sha256': hashlib.sha256(thesis.read_bytes()).hexdigest(),
        'machine': {'os': platform.platform(), 'cpu': platform.processor(),
                    'logical_cores': os.cpu_count(),
                    'rust': command('rustc', '--version'), 'go': command('go', 'version'),
                    'python': platform.python_version()},
        'samples': args.samples, 'warmup': args.warmup, 'langs': langs, 'cases': {},
    }
    peers = [lang for lang in langs if lang != 'thesis'] or langs
    print(f'stdlb/{args.module}: median ns per operation '
          f'(peer median over {", ".join(peers)})')
    header = ' | '.join(['case'] + [lang.capitalize() for lang in langs] + ['peer median', 'Thesis / median'])
    print(f'| {header} |')
    print('|:' + '--:|' * (len(langs) + 2))
    regressions = []
    for name, case in cases.items():
        data = raw[name]
        ns = {lang: statistics.median(samples) / case.operations for lang, samples in data.items()}
        peer_median = statistics.median(ns[lang] for lang in peers)
        ratio = ns['thesis'] / peer_median if 'thesis' in ns else None
        if ratio is not None and ratio > 1.0:
            regressions.append((name, ratio))
        result['cases'][name] = {'operations': case.operations, 'ops_kind': case.ops_kind,
                                 'checksum': case.checksum, 'samples_ns': data,
                                 'ns_per_operation': ns,
                                 'peer_median_ns_per_operation': peer_median}
        cells = ' | '.join(f'{ns[lang]:,.2f}' for lang in langs)
        ratio_cell = f'{ratio:.2f}x' if ratio is not None else '-'
        print(f'| {name} | {cells} | {peer_median:,.2f} | {ratio_cell} |')
    if 'thesis' in langs:
        worst = max((ratio for _, ratio in regressions), default=0.0)
        print(f'\n{len(regressions)}/{len(cases)} cases above the peer median'
              + (f'; worst {worst:.2f}x' if regressions else ''))
        for name, ratio in sorted(regressions, key=lambda item: -item[1]):
            print(f'  {name}: {ratio:.2f}x')
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
