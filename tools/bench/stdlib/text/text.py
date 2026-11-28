"""Text built-ins: the same workload and checksum as text.ths, four languages.

The fixtures and expected checksums live in cases.py; this file is the Python
reference implementation, and the runner times it with the same cadence as every
other language. Only one line per case goes to stdout.
"""

import sys
from time import perf_counter_ns

from cases import (
    ABSENT_NEEDLE, ASCII, BLOB, FIELDS, LINES, LOOKUPS, MIXED, N, NEEDLE_BLOB,
    NUMS, PREFIX_HIT, PREFIX_MISS, PRESENT_NEEDLE, R, REPLACE_FROM, REPLACE_TO,
    SUFFIX_HIT, SUFFIX_MISS, TRIMMED, codepoint_sum, digit_sum, text_lines,
)

_stage = [0] * 16


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_len():
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        total += len(BLOB)
    finish(start, 0)
    report('text_len', 0, total)


def run_slice():
    part = ''
    start = perf_counter_ns()
    for _ in range(R):
        part = BLOB[N // 4:(3 * N) // 4]
    finish(start, 1)
    report('text_slice', 1, codepoint_sum(part) * R)


def run_contains():
    total = 0
    start = perf_counter_ns()
    for i in range(LOOKUPS):
        needle = PRESENT_NEEDLE if i % 2 == 0 else ABSENT_NEEDLE
        total += 1 if needle in NEEDLE_BLOB else 0
    finish(start, 2)
    report('text_contains', 2, total)


def run_from_int():
    outs = []
    start = perf_counter_ns()
    for value in NUMS:
        outs.append(str(value))
    finish(start, 3)
    report('text_from_int', 3, sum(digit_sum(text) for text in outs))


def run_to_int():
    sources = [str(value) for value in NUMS]
    total = 0
    start = perf_counter_ns()
    for text in sources:
        total += int(text)
    finish(start, 4)
    report('text_to_int', 4, total)


def run_lines():
    lines = []
    start = perf_counter_ns()
    for _ in range(R):
        lines = text_lines(LINES)
    finish(start, 5)
    report('text_lines', 5, sum(len(line) for line in lines) * R)


def run_split():
    parts = []
    start = perf_counter_ns()
    for _ in range(R):
        parts = FIELDS.split(',')
    finish(start, 6)
    report('text_split', 6, len(parts) * R)


def run_join():
    parts = FIELDS.split(',')
    joined = ''
    start = perf_counter_ns()
    for _ in range(R):
        joined = ','.join(parts)
    finish(start, 7)
    report('text_join', 7, len(joined) * R)


def run_trim():
    last = ''
    start = perf_counter_ns()
    for _ in range(N):
        last = TRIMMED.strip()
    finish(start, 8)
    report('text_trim', 8, len(last) * N)


def run_starts_with():
    total = 0
    start = perf_counter_ns()
    for i in range(LOOKUPS):
        prefix = PREFIX_HIT if i % 2 == 0 else PREFIX_MISS
        total += 1 if ASCII.startswith(prefix) else 0
    finish(start, 9)
    report('text_starts_with', 9, total)


def run_ends_with():
    total = 0
    start = perf_counter_ns()
    for i in range(LOOKUPS):
        suffix = SUFFIX_HIT if i % 2 == 0 else SUFFIX_MISS
        total += 1 if ASCII.endswith(suffix) else 0
    finish(start, 10)
    report('text_ends_with', 10, total)


def run_find():
    total = 0
    start = perf_counter_ns()
    for i in range(LOOKUPS):
        needle = PRESENT_NEEDLE if i % 2 == 0 else ABSENT_NEEDLE
        at = NEEDLE_BLOB.find(needle)
        total += at if at >= 0 else 0
    finish(start, 11)
    report('text_find', 11, total)


def run_replace():
    last = ''
    start = perf_counter_ns()
    for _ in range(R):
        last = ASCII.replace(REPLACE_FROM, REPLACE_TO)
    finish(start, 12)
    report('text_replace', 12, len(last) * R)


def run_upper():
    last = ''
    start = perf_counter_ns()
    for _ in range(R):
        last = MIXED.upper()
    finish(start, 13)
    report('text_upper', 13, codepoint_sum(last) * R)


def run_lower():
    last = ''
    start = perf_counter_ns()
    for _ in range(R):
        last = MIXED.lower()
    finish(start, 14)
    report('text_lower', 14, codepoint_sum(last) * R)


def run_chars():
    chars = []
    start = perf_counter_ns()
    for _ in range(R):
        chars = list(BLOB)
    finish(start, 15)
    report('text_chars', 15, len(chars) * R)


def main():
    run_len()
    run_slice()
    run_contains()
    run_from_int()
    run_to_int()
    run_lines()
    run_split()
    run_join()
    run_trim()
    run_starts_with()
    run_ends_with()
    run_find()
    run_replace()
    run_upper()
    run_lower()
    run_chars()


if __name__ == '__main__':
    main()
    sys.stdout.flush()
