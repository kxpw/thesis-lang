#!/usr/bin/env python3
"""Controlled ablations of the Thesis JSON parser on the fixed dense-escapes fixture."""

import argparse
import hashlib
import json
import platform
import random
import statistics
from pathlib import Path

from run import BUILD, EXE, ROOT, SOURCE, build_thesis, calibrate, cmd, fixtures, measure


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"expected one occurrence of {old!r}; profile may need updating")
    return source.replace(old, new)


def variants(source, close):
    # Fixture-specific controls, not substitute JSON implementations. Keep all
    # resulting text identical, and independently validate every timed variant.
    source = source.decode('utf-8').replace('\r\n', '\n')
    original_close = 'let close = string_end(src, first + 2)'
    no_close_scan = replace_once(source, original_close, f'let close = {close}')
    original_range = 'otherwise       → match text_range(src, from, at)'
    literal = 'otherwise       → match profile_prefix(from, at)'
    sliced = 'otherwise       → match profile_slice(src, from, at)'
    yield 'full', source
    yield 'known-close', no_close_scan
    yield 'known-prefix', replace_once(source, original_range, literal) + '''
fn profile_prefix(from: Int, at: Int) -> Result<Text, JsonError>
  intent "Reuse the known prefix for this fixture only."
  when at - from == 3 → Ok("中")
  otherwise → Err(JsonError.BadEscape(from))
'''
    yield 'slice-known-prefix', replace_once(source, original_range, sliced) + '''
fn profile_slice(src: Bytes, from: Int, at: Int) -> Result<Text, JsonError>
  intent "Keep slice allocation but skip UTF-8 conversion."
  let part = bytes_slice(src, from, at)
  when len(part) == 3 → Ok("中")
  otherwise → Err(JsonError.BadEscape(from))
'''
    original_join = 'Result.Ok(prefix) → Ok(prefix + piece)'
    yield 'known-chunk', replace_once(source,
        original_range + '\n    Result.Err(cause) → Err(cause)\n    ' + original_join,
        'otherwise       → profile_chunk(from, at, piece)') + r'''
fn profile_chunk(from: Int, at: Int, piece: Text) -> Result<Text, JsonError>
  intent "Use the known combined chunk for this fixture only."
  when at - from != 3 → Err(JsonError.BadEscape(from))
  when piece == "\t" → Ok("中\t")
  otherwise → Err(JsonError.BadEscape(at))
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--thesis', type=Path, default=ROOT / 'cpp/build/bin' / f'thesis{EXE}')
    parser.add_argument('--source', type=Path, default=SOURCE)
    parser.add_argument('--samples', type=int, default=9)
    parser.add_argument('--batch-ms', type=int, default=150)
    parser.add_argument('--output', type=Path, default=BUILD / 'escape-profile.json')
    args = parser.parse_args()
    if args.samples < 1 or args.batch_ms < 20:
        parser.error('require at least one sample and batch interval >= 20 ms')
    source = args.source.read_bytes()
    # Ensure adding helper definitions never deletes them with the demo main.
    library, marker, demo = source.decode('utf-8').rpartition('\nfn main(')
    if not marker:
        raise ValueError('missing demonstration main')
    text = fixtures()['dense-escapes']
    data = text.encode('utf-8')
    expected = json.loads(text)
    BUILD.mkdir(parents=True, exist_ok=True)
    path = BUILD / 'profile-dense.json'
    path.write_bytes(data)
    exe = args.thesis.resolve()
    commands = {}
    for i, (name, body) in enumerate(variants(library.encode('utf-8'), len(data) - 1)):
        commands[name] = build_thesis(exe, (body + marker + demo).encode('utf-8'), f'ths_escape_profile_{i}')
        _, payload = measure(commands[name], 'parse', path, 1, True)
        if json.loads(payload) != expected:
            raise ValueError(f'incorrect result for {name}')
    iterations = {name: calibrate(command, 'parse', path, args.batch_ms * 1_000_000)
                  for name, command in commands.items()}
    samples = {name: [] for name in commands}
    rng = random.Random(20261121)
    for _ in range(args.samples):
        order = list(commands)
        rng.shuffle(order)
        for name in order:
            elapsed, _ = measure(commands[name], 'parse', path, iterations[name])
            if elapsed <= 0:
                raise ValueError('nonpositive duration')
            samples[name].append(elapsed)
    result = {'git': cmd(['git', 'rev-parse', 'HEAD']), 'system': platform.platform(),
              'source_sha256': hashlib.sha256(source).hexdigest(),
              'compiler_sha256': hashlib.sha256(exe.read_bytes()).hexdigest(),
              'input_bytes': len(data), 'input_sha256': hashlib.sha256(data).hexdigest(),
              'samples': args.samples, 'batch_ms': args.batch_ms, 'variants': {}}
    for name, times in samples.items():
        n = iterations[name]
        median = statistics.median(times) / n
        result['variants'][name] = {'n': n, 'batch_ns': times, 'median_ns_per_op': median}
        print(f'{name:20s} {median / 1000:8.2f} us', flush=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
