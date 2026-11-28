"""Bytes built-ins: the same algorithm and checksum as bytes.ths, four languages.

The workload data and expected checksums live in cases.py; this file is the
reference implementation they are computed from.
"""

import sys
from time import perf_counter_ns

from cases import ASCII_BYTES, CODEPOINTS, DATA, N, R, TEXT

_stage = [0] * 16


def finish(start, stage):
    _stage[stage] += perf_counter_ns() - start


def report(name, stage, checksum):
    print(name, _stage[stage], checksum)


def run_bytes_at():
    nbytes = len(DATA)
    total = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N):
            total += DATA[i % nbytes]
    finish(start, 0)
    report('bytes_at', 0, total)


def run_bytes_slice():
    nbytes = len(DATA)
    begin = nbytes // 4
    end = nbytes // 2
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        part = DATA[begin:end]
        finish(start, 1)
        total += sum(part)
    report('bytes_slice', 1, total)


def run_bytes_len():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        nbytes = len(DATA)
        finish(start, 2)
        total += nbytes
    report('bytes_len', 2, total)


def run_text_bytes():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        encoded = TEXT.encode('utf-8')
        finish(start, 3)
        total += len(encoded)
    report('text_bytes', 3, total)


def run_text_from_bytes():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        decoded = DATA.decode('utf-8')
        finish(start, 4)
        total += len(decoded)
    report('text_from_bytes', 4, total)


def run_text_from_bytes_range():
    total = 0
    for _ in range(R):
        start = perf_counter_ns()
        decoded = ASCII_BYTES[N // 4:N // 2].decode('utf-8')
        finish(start, 5)
        total += len(decoded)
    report('text_from_bytes_range', 5, total)


def run_text_from_codepoint():
    total = 0
    start = perf_counter_ns()
    for cp in CODEPOINTS:
        # chr raises on a surrogate or an out-of-range codepoint.
        total += cp * len(chr(cp))
    finish(start, 6)
    report('text_from_codepoint', 6, total)


def main():
    run_bytes_at()
    run_bytes_slice()
    run_bytes_len()
    run_text_bytes()
    run_text_from_bytes()
    run_text_from_bytes_range()
    run_text_from_codepoint()


if __name__ == '__main__':
    # The runner reads stdout for timings; only the report goes there.
    main()
    sys.stdout.flush()
