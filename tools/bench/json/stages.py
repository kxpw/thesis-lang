#!/usr/bin/env python3
"""Print real parser stage timings from a bench-only instrumented Thesis build."""

import argparse
import hashlib
import json
import os
import random
import re
import statistics
from pathlib import Path

from run import BUILD, EXE, HERE, ROOT, SOURCE, cmd, fixtures

STAGES = (
    'parse total', 'input Text -> Bytes', 'find first quote/backslash',
    'find closing quote', 'find next backslash', 'escape decoding',
    'Bytes slice (alloc + copy)', 'UTF-8 validation + Text alloc/copy',
    'prefix + escape temporary', 'append chunk to output',
    'append final tail', 'scan number digits', 'convert number',
    'scan whitespace', 'read escape marker', 'parse literal',
    'append array item', 'insert object member', 'empty timer interval',
)


def insert(block, old, new):
    if block.count(old) != 1:
        raise ValueError(f'stage anchor missing or ambiguous: {old!r}')
    return block.replace(old, new)


def timed(line, stage):
    indent = line[:len(line) - len(line.lstrip())]
    return f'{indent}let stage_t{stage} = stage_tick()\n{line}\n{indent}stage_stop(stage_t{stage}, {stage})'


def instrument(library, detailed):
    blocks = re.split(r'(?m)(?=^fn \w+\()', library)
    edits = {
        'json_parse': [('  otherwise → parse_top(text_bytes(source))',
                        timed('  let bytes = text_bytes(source)', 1) + '\n  otherwise → parse_top(bytes)')],
        'parse_string': [('  let first = string_special(src, start)', timed('  let first = string_special(src, start)', 2))],
        'string_after_escape': [('  let close = string_end(src, first + 2)', timed('  let close = string_end(src, first + 2)', 3))],
        'decode_string': [('    slash = next_backslash(src, start, close)', timed('    slash = next_backslash(src, start, close)', 4)),
                          ('    out = out + chunk', timed('    out = out + chunk', 9)),
                          ('    let kind = byte_at(src, slash + 1)', timed('    let kind = byte_at(src, slash + 1)', 14))],
        'escaped_chunk': [('  otherwise → match escaped_piece(src, at, kind, close)',
                           timed('  let decoded_piece = escaped_piece(src, at, kind, close)', 5) + '\n  otherwise → match decoded_piece')],
        'array_separator': [('  let kept: List<Json> = list_append(acc, value)',
                             timed('  let kept: List<Json> = list_append(acc, value)', 16))],
        'object_separator': [('  let kept: Map<Text, Json> = map_put(fields, key, value)',
                              timed('  let kept: Map<Text, Json> = map_put(fields, key, value)', 17))],
        'text_range': [('  otherwise → match text_from_bytes(bytes_slice(src, from, to))',
                        timed('  let part_bytes = bytes_slice(src, from, to)', 6) + '\n' +
                        timed('  let decoded = text_from_bytes(part_bytes)', 7) + '\n  otherwise → match decoded')],
    }
    stage_names = list(STAGES)
    if 'text_from_bytes_range(src, from, to)' in library:
        edits['text_range'] = [('  otherwise → match text_from_bytes_range(src, from, to)',
                                timed('  let decoded = text_from_bytes_range(src, from, to)', 7) +
                                '\n  otherwise → match decoded')]
        stage_names[6] = 'Bytes slice (no separate call)'
        stage_names[7] = 'Bytes range -> validated Text'
    fused_number = 'fn number_build(' not in library
    if fused_number:
        edits['parse_number'] = [
            ('  let initial = byte_at(src, at)', '  let stage_t11 = stage_tick()\n  let initial = byte_at(src, at)'),
            ('  when leadingZero or', '  stage_stop(stage_t11, 11)\n  when leadingZero or'),
        ]
        stage_names[11] = 'scan + accumulate mantissa'
        stage_names[12] = 'convert number (short/fallback)'
    # Small wrappers time whole calls. Their bodies contain no other timed stages.
    wrappers = [
        ('profile_prefix_join', 'prefix: Text, piece: Text', 'Text', 'prefix + piece', 8),
        ('profile_tail_join', 'out: Text, tail: Text', 'Text', 'out + tail', 10),
    ]
    literal_args = 'src, at, first' if 'fn literal_end(' not in library else 'src, at, word, value'
    renames = {'skip_space': (13, 'src, at'), 'parse_literal': (15, literal_args)}
    if fused_number:
        renames.update(short_number=(12, 'digits, divisor, negative, end'),
                       number_fallback=(12, 'src, start, end'))
    else:
        renames.update(digits_end=(11, 'src, at'), number_build=(12, 'src, start, end'))
    names = set()
    output = [blocks[0]]
    for block in blocks[1:]:
        name = re.match(r'fn (\w+)\(', block)[1]
        # Example evaluations are not part of the worker and cannot call a real Foreign capability.
        block = re.sub(r'(?m)^  example .*\n', '', block)
        if detailed:
            for old, new in edits.get(name, ()):
                block = insert(block, old, new)
            if name == 'prepend_escape_prefix':
                block = insert(block, 'Ok(prefix + piece)', 'Ok(profile_prefix_join(prefix, piece))')
            if name == 'finish_decoded_string':
                block = insert(block, 'Ok(out + tail)', 'Ok(profile_tail_join(out, tail))')
            if name in renames:
                stage, args = renames[name]
                header = re.match(r'fn \w+\((.*)\) -> ([^\n]+)', block)
                inner = 'stage_impl_' + name
                block = block.replace(f'fn {name}(', f'fn {inner}(', 1)
                wrappers.append((name, header[1], header[2], f'{inner}({args})', stage))
        output.append(block)
        if 'stage_tick()' in block:
            names.add(name)
    if detailed:
        for name, params, ret, expr, stage in wrappers:
            output.append(f'\nfn {name}({params}) -> {ret}\n  intent "Benchmark interval."\n' +
                          timed(f'  let value = {expr}', stage) + '\n  otherwise → value\n')
            names.add(name)
    code = ''.join(output)
    # Only propagate the FFI capability to functions that can reach a timer.
    functions = re.split(r'(?m)(?=^fn \w+\()', code)[1:]
    changed = True
    while changed:
        previous = len(names)
        for block in functions:
            header, _, body = block.partition('\n')
            if any(re.search(rf'\b{target}\(', body) for target in names):
                names.add(re.match(r'fn (\w+)\(', header)[1])
        changed = len(names) != previous
    for name in sorted(names | {'stage_tick', 'stage_stop'}):
        if name not in ('stage_tick', 'stage_stop'):
            code = re.sub(rf'(?m)^fn {name}\(', f'fn {name}(ffi: Foreign, ', code)
        code = re.sub(rf'(?<!\bfn )\b{name}\((?=\))', f'{name}(ffi', code)
        code = re.sub(rf'(?<!\bfn )\b{name}\((?!ffi\b|\))', f'{name}(ffi, ', code)
    call = 'json_parse(ffi, source)' if 'json_parse' in names else 'json_parse(source)'
    return code, call, stage_names


def build_worker(thesis, source, archive, detailed):
    name = 'ths_json_stage_detail' if detailed else 'ths_json_stage_control'
    root = BUILD / name
    (root / 'src').mkdir(parents=True, exist_ok=True)
    (root / 'thesis.toml').write_text(f'[package]\nname = "{name}"\n', encoding='utf-8')
    library, sep, _ = source.decode('utf-8').replace('\r\n', '\n').rpartition('\nfn main(')
    if not sep:
        raise ValueError('missing demo main')
    code, call, stage_names = instrument(library, detailed)
    abi = {'tick': ('', 'Int'), 'stop': (', start: Int, stage: Int', 'Unit'),
           'reset': (', calibration: Int', 'Unit'), 'read': (', stage: Int, counts: Int', 'Int')}
    imports = ''.join(f'\nextern fn stage_{key}(ffi: Foreign{params}) -> {ret}\n'
                      f'  library {json.dumps(archive.as_posix())}\n  symbol "json_stage_{key}"\n'
                      for key, (params, ret) in abi.items())
    driver = (HERE / 'stage_driver.ths').read_text(encoding='utf-8').replace('PROFILE_PARSE', call)
    (root / 'src/main.ths').write_text(code + imports + '\n' + driver, encoding='utf-8')
    cmd([thesis, 'build', root])
    return root / 'build' / (name + EXE), stage_names


def run_worker(exe, path, n, verify=False):
    output = cmd([exe, path, n, 'verify' if verify else 'time'])
    rows = output.splitlines()
    values = [tuple(map(int, row.split())) for row in rows[:len(STAGES)]]
    if len(values) != len(STAGES) or any(len(t) != 2 or min(t) < 0 for t in values):
        raise ValueError('invalid timer rows')
    if values[0][1] != n or values[-1][1] != 10000:
        raise ValueError('invalid total or calibration counter')
    return values, '\n'.join(rows[len(STAGES):])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--thesis', type=Path, default=ROOT / 'cpp/build/bin' / f'thesis{EXE}')
    parser.add_argument('--only', nargs='+', choices=[k for k in fixtures() if k != 'invalid'],
                        default=['dense-escapes', 'escaped', 'mixed', 'numbers'])
    parser.add_argument('--samples', type=int, default=7)
    parser.add_argument('--iterations', type=int, default=120)
    parser.add_argument('--output', type=Path, default=BUILD / 'stages.json')
    args = parser.parse_args()
    if min(args.samples, args.iterations) < 1:
        parser.error('positive sample and iteration counts required')
    BUILD.mkdir(parents=True, exist_ok=True)
    obj = BUILD / ('stage_clock.obj' if os.name == 'nt' else 'stage_clock.o')
    archive = BUILD / ('stage_clock.lib' if os.name == 'nt' else 'libstage_clock.a')
    cmd(['clang', '-O2', '-c', HERE / 'stage_clock.c', '-o', obj])
    cmd(['llvm-ar', 'rcs', archive, obj])
    source = SOURCE.read_bytes()
    thesis = args.thesis.resolve()
    control, _ = build_worker(thesis, source, archive, False)
    detail, stage_names = build_worker(thesis, source, archive, True)
    commands = {'control': control, 'detail': detail}
    result = {'git': cmd(['git', 'rev-parse', 'HEAD']), 'source_sha256': hashlib.sha256(source).hexdigest(),
              'compiler_sha256': hashlib.sha256(thesis.read_bytes()).hexdigest(),
              'iterations': args.iterations, 'samples': args.samples, 'stage_names': stage_names, 'cases': {}}
    rng = random.Random(20261120)
    for case in args.only:
        text = fixtures()[case]
        data = text.encode('utf-8')
        path = BUILD / f'stages-{case}.json'
        path.write_bytes(data)
        raw = {name: [] for name in commands}
        for name, exe in commands.items():
            _, payload = run_worker(exe, path, 1, True)
            if json.loads(payload) != json.loads(text):
                raise ValueError(f'{case}/{name}: wrong parsed value')
        for _ in range(args.samples):
            order = list(commands)
            rng.shuffle(order)
            for name in order:
                rows, _ = run_worker(commands[name], path, args.iterations)
                raw[name].append(rows)
        n = args.iterations
        controls = [r[0][0] / n for r in raw['control']]
        totals = [r[0][0] / n for r in raw['detail']]
        paired_ratio = statistics.median(a / b for a, b in zip(totals, controls))
        print(f'\n{case} ({len(data)} B): control {statistics.median(controls)/1000:.2f} us, '
              f'instrumented {statistics.median(totals)/1000:.2f} us, '
              f'paired ratio {paired_ratio:.2f}x')
        summary = []
        for i, stage in enumerate(stage_names):
            net = []
            for r in raw['detail']:
                elapsed, calls = r[i]
                blank = r[-1][0] / r[-1][1]
                net.append(elapsed - calls * blank)
            elapsed = statistics.median(r[i][0] for r in raw['detail']) / n
            calls = statistics.median(r[i][1] for r in raw['detail']) / n
            calibration = i == len(stage_names) - 1
            per_call = statistics.median(r[i][0] / r[i][1] for r in raw['detail'] if r[i][1]) if calls else None
            corrected = statistics.median(net) / n if i and not calibration else None
            summary.append({'stage': stage, 'calls_per_parse': calls if not calibration else None,
                            'raw_ns_per_parse': elapsed if not calibration else None,
                            'raw_ns_per_call': per_call, 'estimated_net_ns_per_parse': corrected})
            if calibration:
                print(f'  {stage:37s} {per_call:8.1f} ns/call')
            else:
                net_text = f'{corrected/1000:8.2f} us adjusted' if corrected is not None else ''
                print(f'  {stage:37s} {elapsed/1000:8.2f} us raw  {calls:6g} calls/parse  {net_text}')
        raw_remainder = statistics.median((r[0][0] - sum(t[0] for t in r[1:-1])) / n for r in raw['detail'])
        print(f'  {"unattributed (includes probe overhead)":37s} {raw_remainder/1000:8.2f} us raw')
        result['cases'][case] = {'bytes': len(data), 'input_sha256': hashlib.sha256(data).hexdigest(),
                                 'unattributed_raw_median_ns': raw_remainder,
                                 'control_median_ns': statistics.median(controls),
                                 'instrumented_median_ns': statistics.median(totals), 'paired_overhead_ratio': paired_ratio,
                                 'summary': summary, 'raw_elapsed_ns_and_counts': raw}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
